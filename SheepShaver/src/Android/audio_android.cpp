/*
 *  audio_android.cpp - Audio support, Android implementation (OpenSL ES)
 *
 *  SheepShaver (C) 1997-2008 Marc Hellwig and Christian Bauer
 *  Android port (C) 2025 the macemu Android port contributors
 *
 *  Modeled after audio_sdl.cpp: the OpenSL ES buffer queue callback
 *  triggers the MacOS audio interrupt and hands the produced samples
 *  (converted from the Mac big-endian format) to the audio device.
 *
 *  All OpenSL ES objects are guarded by audio_lock: the buffer queue
 *  callback runs on an audio thread while the emulator thread closes and
 *  re-creates the player on format changes (audio_set_sample_rate /
 *  audio_set_channels) and on shutdown. Without the lock the callback
 *  raced the destroy and used freed objects - a sporadic crash exactly
 *  when the Mac started playing a sound (that is when Mac OS negotiates
 *  a new sample rate/channel count and the player gets rebuilt).
 *
 *  This program is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU General Public License as
 *  published by the Free Software Foundation; either version 2 of the
 *  License, or (at your option) any later version.
 */

#include "sysdeps.h"

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>
#include <pthread.h>
#include <string.h>
#include <time.h>

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "user_strings.h"
#include "audio.h"
#include "audio_defs.h"

#define DEBUG 0
#include "debug.h"

#define MAC_MAX_VOLUME 0x0100
#define AUDIO_BUFFER_FRAMES 2048

// The currently selected audio parameters (indices in audio_sample_rates[] etc. vectors)
static int audio_sample_rate_index = 0;
static int audio_sample_size_index = 0;
static int audio_channel_count_index = 0;

// OpenSL ES objects
static SLObjectItf engine_object = NULL;
static SLEngineItf engine_engine = NULL;
static SLObjectItf output_mix_object = NULL;
static SLObjectItf bq_player_object = NULL;
static SLPlayItf bq_player_play = NULL;
static SLAndroidSimpleBufferQueueItf bq_player_queue = NULL;

// Serializes every access to the OpenSL player objects and the mix
// buffer. The callback (audio thread) takes it for the whole
// fill+enqueue; format changes (emulator thread) take it around
// close+reopen, so a callback can never run against a half-destroyed or
// already-freed player.
static pthread_mutex_t audio_lock = PTHREAD_MUTEX_INITIALIZER;

// Condition variable signalling that AudioInterrupt() fetched a new data
// block (pthread-based: SheepShaver's Unix/semaphore.h compatibility header
// must not be picked up here). Guarded by its own mutex; audio_seq is the
// predicate (incremented once per completed interrupt).
static pthread_mutex_t audio_irq_done_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t audio_irq_done_cond;
static bool audio_irq_done_cond_valid = false;
static uint32 audio_seq = 0;                         // incremented after every AudioInterrupt

// Mixing buffer (device format: 16-bit little-endian stereo)
static int16 *audio_mix_buf = NULL;
static int audio_mix_buf_frames = 0;
static int audio_volume = MAC_MAX_VOLUME;       // combined main*speaker volume, 0..MAC_MAX_VOLUME

static int main_volume = MAC_MAX_VOLUME;
static int speaker_volume = MAC_MAX_VOLUME;
static bool main_mute = false;
static bool speaker_mute = false;

static volatile bool audio_suspended = false;   // paused (activity in background)

// Current device format
static int device_sample_rate = 44100;
static int device_channels = 2;
static int device_sample_size = 16;

// Prototypes
static void bq_player_callback(SLAndroidSimpleBufferQueueItf bq, void *context);
static bool open_audio_device_locked(void);
static void close_audio_device_locked(void);

/*
 *  Initialization
 */

// Set AudioStatus to reflect current audio stream format
static void set_audio_status_format(void)
{
        AudioStatus.sample_rate = audio_sample_rates[audio_sample_rate_index];
        AudioStatus.sample_size = audio_sample_sizes[audio_sample_size_index];
        AudioStatus.channels = audio_channel_counts[audio_channel_count_index];
}

static int combined_volume(void)
{
        if (main_mute || speaker_mute)
                return 0;
        int v = (int)(((int64)main_volume * speaker_volume) / MAC_MAX_VOLUME);
        if (v > MAC_MAX_VOLUME)
                v = MAC_MAX_VOLUME;
        return v;
}

// Caller must hold audio_lock
static bool open_audio_device_locked(void)
{
        if (audio_sample_sizes.empty()) {
                audio_sample_rates.push_back(11025 << 16);
                audio_sample_rates.push_back(22050 << 16);
                audio_sample_rates.push_back(44100 << 16);
                audio_sample_sizes.push_back(8);
                audio_sample_sizes.push_back(16);
                audio_channel_counts.push_back(1);
                audio_channel_counts.push_back(2);

                // Default to highest supported values
                audio_sample_rate_index = audio_sample_rates.size() - 1;
                audio_sample_size_index = audio_sample_sizes.size() - 1;
                audio_channel_count_index = audio_channel_counts.size() - 1;
        }

        device_sample_rate = audio_sample_rates[audio_sample_rate_index] >> 16;
        device_sample_size = audio_sample_sizes[audio_sample_size_index];
        device_channels = audio_channel_counts[audio_channel_count_index];

        // Create OpenSL engine if not done yet
        if (engine_object == NULL) {
                if (slCreateEngine(&engine_object, 0, NULL, 0, NULL, NULL) != SL_RESULT_SUCCESS)
                        return false;
                if ((*engine_object)->Realize(engine_object, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) {
                        (*engine_object)->Destroy(engine_object);
                        engine_object = NULL;
                        return false;
                }
                (*engine_object)->GetInterface(engine_object, SL_IID_ENGINE, &engine_engine);
                if (engine_engine == NULL) {
                        (*engine_object)->Destroy(engine_object);
                        engine_object = NULL;
                        return false;
                }
                if ((*engine_engine)->CreateOutputMix(engine_engine, &output_mix_object, 0, NULL, NULL) != SL_RESULT_SUCCESS)
                        return false;
                if ((*output_mix_object)->Realize(output_mix_object, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) {
                        (*output_mix_object)->Destroy(output_mix_object);
                        output_mix_object = NULL;
                        return false;
                }
        }

        // Create buffer queue audio player
        SLDataLocator_AndroidSimpleBufferQueue loc_bufq = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 2};
        SLDataFormat_PCM format_pcm;
        format_pcm.formatType = SL_DATAFORMAT_PCM;
        format_pcm.numChannels = device_channels;
        format_pcm.samplesPerSec = device_sample_rate * 1000;
        format_pcm.bitsPerSample = SL_PCMSAMPLEFORMAT_FIXED_16;
        format_pcm.containerSize = SL_PCMSAMPLEFORMAT_FIXED_16;
        format_pcm.channelMask = (device_channels == 2) ? SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT : SL_SPEAKER_FRONT_CENTER;
        format_pcm.endianness = SL_BYTEORDER_LITTLEENDIAN;
        SLDataSource audio_src = {&loc_bufq, &format_pcm};

        SLDataLocator_OutputMix loc_outmix = {SL_DATALOCATOR_OUTPUTMIX, output_mix_object};
        SLDataSink audio_sink = {&loc_outmix, NULL};

        const SLInterfaceID ids[1] = {SL_IID_BUFFERQUEUE};
        const SLboolean req[1] = {SL_BOOLEAN_TRUE};
        if ((*engine_engine)->CreateAudioPlayer(engine_engine, &bq_player_object, &audio_src, &audio_sink, 1, ids, req) != SL_RESULT_SUCCESS) {
                bq_player_object = NULL;
                return false;
        }
        if ((*bq_player_object)->Realize(bq_player_object, SL_BOOLEAN_FALSE) != SL_RESULT_SUCCESS) {
                (*bq_player_object)->Destroy(bq_player_object);
                bq_player_object = NULL;
                return false;
        }
        (*bq_player_object)->GetInterface(bq_player_object, SL_IID_PLAY, &bq_player_play);
        (*bq_player_object)->GetInterface(bq_player_object, SL_IID_BUFFERQUEUE, &bq_player_queue);
        if (bq_player_play == NULL || bq_player_queue == NULL) {
                (*bq_player_object)->Destroy(bq_player_object);
                bq_player_object = NULL;
                bq_player_play = NULL;
                bq_player_queue = NULL;
                return false;
        }
        (*bq_player_queue)->RegisterCallback(bq_player_queue, bq_player_callback, NULL);

        // Allocate mix buffer
        audio_mix_buf_frames = AUDIO_BUFFER_FRAMES;
        audio_mix_buf = (int16 *)malloc(audio_mix_buf_frames * device_channels * sizeof(int16));
        if (audio_mix_buf == NULL) {
                (*bq_player_object)->Destroy(bq_player_object);
                bq_player_object = NULL;
                bq_player_play = NULL;
                bq_player_queue = NULL;
                return false;
        }

        // Enqueue two silent buffers to get things rolling
        const int buf_bytes = audio_mix_buf_frames * device_channels * sizeof(int16);
        memset(audio_mix_buf, 0, buf_bytes);
        for (int i = 0; i < 2; i++)
                (*bq_player_queue)->Enqueue(bq_player_queue, audio_mix_buf, buf_bytes);

        (*bq_player_play)->SetPlayState(bq_player_play, SL_PLAYSTATE_PLAYING);
        printf("Using OpenSL ES audio output (%d Hz, %d channels)\n", device_sample_rate, device_channels);
        return true;
}

// Caller must hold audio_lock
static void close_audio_device_locked(void)
{
        if (bq_player_object) {
                // Stop first; after Destroy() returns, OpenSL guarantees the
                // callback is no longer running and will not run again.
                (*bq_player_play)->SetPlayState(bq_player_play, SL_PLAYSTATE_STOPPED);
                (*bq_player_object)->Destroy(bq_player_object);
                bq_player_object = NULL;
                bq_player_play = NULL;
                bq_player_queue = NULL;
        }
        if (audio_mix_buf) {
                free(audio_mix_buf);
                audio_mix_buf = NULL;
        }
}

void AudioInit(void)
{
        // Init audio status and feature flags
        AudioStatus.sample_rate = 44100 << 16;
        AudioStatus.sample_size = 16;
        AudioStatus.channels = 2;
        AudioStatus.mixer = 0;
        AudioStatus.num_sources = 0;
        audio_component_flags = cmpWantsRegisterMessage | kStereoOut | k16BitOut;

        // Sound disabled in prefs? Then do nothing
        if (PrefsFindBool("nosound"))
                return;

        // Init condition variable (CLOCK_MONOTONIC so pauses in wall-clock
        // time do not break the timeout)
        pthread_condattr_t attr;
        pthread_condattr_init(&attr);
        pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        if (pthread_cond_init(&audio_irq_done_cond, &attr) != 0) {
                pthread_condattr_destroy(&attr);
                return;
        }
        pthread_condattr_destroy(&attr);
        audio_irq_done_cond_valid = true;

        // Open and initialize audio device
        pthread_mutex_lock(&audio_lock);
        bool ok = open_audio_device_locked();
        if (!ok)
                close_audio_device_locked();
        pthread_mutex_unlock(&audio_lock);
        if (!ok) {
                WarningAlert(GetString(STR_NO_AUDIO_WARN));
                return;
        }

        // Device opened, set AudioStatus
        set_audio_status_format();
        audio_frames_per_block = audio_mix_buf_frames;
        audio_open = true;
}

/*
 *  Deinitialization
 */

void AudioExit(void)
{
        pthread_mutex_lock(&audio_lock);
        close_audio_device_locked();
        pthread_mutex_unlock(&audio_lock);

        if (audio_irq_done_cond_valid) {
                pthread_cond_destroy(&audio_irq_done_cond);
                audio_irq_done_cond_valid = false;
        }
        audio_open = false;
}

/*
 *  First source added, start audio stream
 */

void audio_enter_stream()
{
}

/*
 *  Last source removed, stop audio stream
 */

void audio_exit_stream()
{
}

/*
 *  Streaming function (OpenSL ES buffer queue callback)
 */

static void fill_silence(int16 *stream, int frames)
{
        memset(stream, 0, frames * device_channels * sizeof(int16));
}

static void bq_player_callback(SLAndroidSimpleBufferQueueItf bq, void *context)
{
        // Serialize against close/reopen from the emulator thread
        pthread_mutex_lock(&audio_lock);

        // Player may have been closed (format change) between the queue
        // deciding to call us and getting the lock
        if (bq_player_queue == NULL || audio_mix_buf == NULL) {
                pthread_mutex_unlock(&audio_lock);
                return;
        }

        const int frames = audio_mix_buf_frames;
        const int samples = frames * device_channels;

        if (AudioStatus.num_sources && !audio_suspended && !main_mute && !speaker_mute) {

                // Trigger audio interrupt to get new buffer
                D(bug("audio: triggering irq\n"));
                SetInterruptFlag(INTFLAG_AUDIO);
                TriggerInterrupt();

                // Wait for AudioInterrupt() to fetch the data (with a safety
                // timeout). Loop on the sequence number: it is the real
                // predicate, so spurious wakeups and a stale signal from a
                // previous (abandoned) wait are both ignored.
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                ts.tv_nsec += 100 * 1000 * 1000;
                if (ts.tv_nsec >= 1000000000) {
                        ts.tv_sec += 1;
                        ts.tv_nsec -= 1000000000;
                }
                bool got_data = false;
                if (audio_irq_done_cond_valid) {
                        pthread_mutex_lock(&audio_irq_done_lock);
                        uint32 want = audio_seq + 1;
                        while (!got_data) {
                                int rc = pthread_cond_timedwait(&audio_irq_done_cond, &audio_irq_done_lock, &ts);
                                if (audio_seq >= want) {
                                        got_data = true;
                                        break;
                                }
                                if (rc == ETIMEDOUT)
                                        break;
                        }
                        pthread_mutex_unlock(&audio_irq_done_lock);
                }
                if (!got_data) {
                        fill_silence(audio_mix_buf, frames);
                        (*bq_player_queue)->Enqueue(bq_player_queue, audio_mix_buf, samples * sizeof(int16));
                        pthread_mutex_unlock(&audio_lock);
                        return;
                }
                D(bug("audio: ack received\n"));

                // Get size of audio data
                uint32 apple_stream_info = ReadMacInt32(audio_data + adatStreamInfo);
                if (apple_stream_info) {
                        int work_frames = ReadMacInt32(apple_stream_info + scd_sampleCount);
                        const int src_channels = ReadMacInt16(apple_stream_info + scd_numChannels);
                        const int src_bits = ReadMacInt16(apple_stream_info + scd_sampleSize);
                        if (work_frames > frames)
                                work_frames = frames;
                        if (work_frames > 0) {
                                uint8 *src = Mac2HostAddr(ReadMacInt32(apple_stream_info + scd_buffer));
                                const int vol = audio_volume;   // 0..256

                                if (src_bits == 16) {
                                        // Mac sends signed 16-bit big-endian samples
                                        const uint16 *s = (const uint16 *)src;
                                        if (src_channels == device_channels) {
                                                for (int i = 0; i < work_frames * device_channels; i++) {
                                                        int v = (int16)bswap_16(s[i]);
                                                        audio_mix_buf[i] = (int16)((v * vol) >> 8);
                                                }
                                        } else if (src_channels == 1 && device_channels == 2) {
                                                for (int i = 0; i < work_frames; i++) {
                                                        const int v = ((int16)bswap_16(s[i]) * vol) >> 8;
                                                        audio_mix_buf[i*2] = audio_mix_buf[i*2+1] = (int16)v;
                                                }
                                        }
                                        // Zero the rest
                                        memset(audio_mix_buf + work_frames * device_channels, 0,
                                                   (samples - work_frames * device_channels) * sizeof(int16));
                                } else if (src_bits == 8) {
                                        // Mac sends unsigned 8-bit samples
                                        const uint8 *s = src;
                                        if (src_channels == device_channels) {
                                                for (int i = 0; i < work_frames * device_channels; i++) {
                                                        const int v = (((int)s[i] - 128) * vol) >> 8;
                                                        audio_mix_buf[i] = (int16)v;
                                                }
                                        } else if (src_channels == 1 && device_channels == 2) {
                                                for (int i = 0; i < work_frames; i++) {
                                                        const int v = (((int)s[i] - 128) * vol) >> 8;
                                                        audio_mix_buf[i*2] = audio_mix_buf[i*2+1] = (int16)v;
                                                }
                                        }
                                        memset(audio_mix_buf + work_frames * device_channels, 0,
                                                   (samples - work_frames * device_channels) * sizeof(int16));
                                } else {
                                        fill_silence(audio_mix_buf, frames);
                                }
                        } else
                                fill_silence(audio_mix_buf, frames);
                } else
                        fill_silence(audio_mix_buf, frames);
        } else {
                // Audio not active, play silence
                fill_silence(audio_mix_buf, frames);
        }

        (*bq_player_queue)->Enqueue(bq_player_queue, audio_mix_buf, samples * sizeof(int16));
        pthread_mutex_unlock(&audio_lock);
}

/*
 *  MacOS audio interrupt, read next data block
 */

void AudioInterrupt(void)
{
        D(bug("AudioInterrupt\n"));

        // Get data from apple mixer
        if (AudioStatus.mixer) {
                M68kRegisters r;
                r.a[0] = audio_data + adatStreamInfo;
                r.a[1] = AudioStatus.mixer;
                Execute68k(audio_data + adatGetSourceData, &r);
                D(bug(" GetSourceData() returns %08lx\n", r.d[0]));
        } else
                WriteMacInt32(audio_data + adatStreamInfo, 0);

        // Signal stream function (bump the sequence number so the waiting
        // callback can tell this interrupt from a stale one)
        if (audio_irq_done_cond_valid) {
                pthread_mutex_lock(&audio_irq_done_lock);
                audio_seq++;
                pthread_cond_signal(&audio_irq_done_cond);
                pthread_mutex_unlock(&audio_irq_done_lock);
        }
        D(bug("AudioInterrupt done\n"));
}

/*
 *  Set sampling parameters
 *  "index" is an index into the audio_sample_rates[] etc. vectors
 *  It is guaranteed that AudioStatus.num_sources == 0
 */

bool audio_set_sample_rate(int index)
{
        pthread_mutex_lock(&audio_lock);
        close_audio_device_locked();
        audio_sample_rate_index = index;
        if (!open_audio_device_locked()) {
                close_audio_device_locked();
                pthread_mutex_unlock(&audio_lock);
                return false;
        }
        pthread_mutex_unlock(&audio_lock);
        set_audio_status_format();
        audio_frames_per_block = audio_mix_buf_frames;
        return true;
}

bool audio_set_sample_size(int index)
{
        // The device always runs 16-bit; the conversion happens in the callback
        audio_sample_size_index = index;
        set_audio_status_format();
        return true;
}

bool audio_set_channels(int index)
{
        pthread_mutex_lock(&audio_lock);
        close_audio_device_locked();
        audio_channel_count_index = index;
        if (!open_audio_device_locked()) {
                close_audio_device_locked();
                pthread_mutex_unlock(&audio_lock);
                return false;
        }
        pthread_mutex_unlock(&audio_lock);
        set_audio_status_format();
        audio_frames_per_block = audio_mix_buf_frames;
        return true;
}

/*
 *  Get/set volume controls (volume values received/returned have the left channel
 *  volume in the upper 16 bits and the right channel volume in the lower 16 bits;
 *  both volumes are 8.8 fixed point values with 0x0100 meaning "maximum volume")
 */

bool audio_get_main_mute(void)
{
        return main_mute;
}

uint32 audio_get_main_volume(void)
{
        uint32 chan = main_volume;
        return (chan << 16) + chan;
}

bool audio_get_speaker_mute(void)
{
        return speaker_mute;
}

uint32 audio_get_speaker_volume(void)
{
        uint32 chan = speaker_volume;
        return (chan << 16) + chan;
}

void audio_set_main_mute(bool mute)
{
        main_mute = mute;
        audio_volume = combined_volume();
}

void audio_set_main_volume(uint32 vol)
{
        // We only have one-channel volume right now.
        main_volume = ((vol >> 16) + (vol & 0xffff)) / 2;
        if (main_volume > MAC_MAX_VOLUME)
                main_volume = MAC_MAX_VOLUME;
        audio_volume = combined_volume();
}

void audio_set_speaker_mute(bool mute)
{
        speaker_mute = mute;
        audio_volume = combined_volume();
}

void audio_set_speaker_volume(uint32 vol)
{
        // We only have one-channel volume right now.
        speaker_volume = ((vol >> 16) + (vol & 0xffff)) / 2;
        if (speaker_volume > MAC_MAX_VOLUME)
                speaker_volume = MAC_MAX_VOLUME;
        audio_volume = combined_volume();
}

/*
 *  Startup sound (played through Java on Android, not implemented here)
 */

void PlayStartupSound()
{
}

/*
 *  JNI helpers for pause/resume
 */

extern "C" void android_audio_set_paused(int paused)
{
        audio_suspended = paused != 0;
        pthread_mutex_lock(&audio_lock);
        if (bq_player_play)
                (*bq_player_play)->SetPlayState(bq_player_play, paused ? SL_PLAYSTATE_PAUSED : SL_PLAYSTATE_PLAYING);
        pthread_mutex_unlock(&audio_lock);
}
