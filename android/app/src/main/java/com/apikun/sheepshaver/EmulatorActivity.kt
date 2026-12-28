/*
 * SheepShaver for Android - emulator screen
 *
 * Hosts the Mac display in a SurfaceView (kept at the aspect ratio of the
 * requested video mode), feeds touch/pen/mouse/keyboard input to the
 * emulator and offers a translucent Material app bar plus a row of
 * on-screen Mac modifier keys.
 *
 * Touch input works in two modes (Settings → Touch input):
 *  - Virtual touchpad (default): the whole surface acts like a laptop
 *    trackpad - the Mac pointer moves by relative deltas. This is also the
 *    mode programs that grab the mouse (games, 3D renderers like Bryce)
 *    need: they read relative motion and re-center the cursor themselves.
 *  - Direct touch: the Mac pointer follows the finger 1:1 (absolute).
 *
 * Full screen hides the app bar and the modifier bar edge to edge; a small
 * chevron at the top-right (or the BACK key) brings them back.
 */
package com.apikun.sheepshaver

import android.annotation.SuppressLint
import android.content.Context
import android.content.Intent
import android.os.Bundle
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ImageButton
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.appcompat.widget.Toolbar
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import kotlin.math.abs

class EmulatorActivity : AppCompatActivity(), NativeBridge.Listener {

    private lateinit var surfaceContainer: FrameLayout
    private lateinit var macView: MacSurfaceView
    private lateinit var toolbar: Toolbar
    private lateinit var modifiers: View
    private lateinit var fullscreenHandle: ImageButton
    private lateinit var statusOverlay: View
    private lateinit var statusText: TextView
    private lateinit var hiddenInput: EditText

    private var macWidth = 800
    private var macHeight = 600

    private val stickyKeys = HashMap<Int, Boolean>()   // keycode -> engaged
    private var bootedHere = false

    /** Relative touchpad over the whole Mac surface (input mode: touchpad). */
    private var touchpad: VirtualTouchpad? = null

    // Last hover position for relative motion of a physical mouse/pen
    // (touchpad mode); NaN = not hovering (re-anchor on the next event).
    private var hoverX = Float.NaN
    private var hoverY = Float.NaN

    // ------------------------------------------------------------------
    // Lifecycle
    // ------------------------------------------------------------------

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_emulator)

        val cfg = SettingsStore.bootConfig(this)
        macWidth = cfg.screenWidth
        macHeight = cfg.screenHeight

        surfaceContainer = findViewById(R.id.surface_container)
        macView = findViewById(R.id.mac_surface)
        toolbar = findViewById(R.id.emulator_toolbar)
        modifiers = findViewById(R.id.modifier_bar)
        fullscreenHandle = findViewById(R.id.fullscreen_handle)
        statusOverlay = findViewById(R.id.status_overlay)
        statusText = findViewById(R.id.status_text)
        hiddenInput = findViewById(R.id.hidden_input)

        setSupportActionBar(toolbar)
        supportActionBar?.setTitle(R.string.app_name)
        supportActionBar?.setDisplayHomeAsUpEnabled(false)

        macView.setAspectRatio(macWidth, macHeight)
        macView.setStretch(SettingsStore.stretchFullscreen(this))
        macView.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {
                NativeBridge.nativeSetSurface(holder.surface)
            }

            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
                NativeBridge.nativeSetDisplaySize(
                    resources.displayMetrics.widthPixels,
                    resources.displayMetrics.heightPixels
                )
            }

            override fun surfaceDestroyed(holder: SurfaceHolder) {
                NativeBridge.nativeSetSurface(null)
            }
        })

        setupInput()
        setupModifiers()
        setupSoftKeyboardCapture()

        toolbar.setOnMenuItemClickListener { item ->
            when (item.itemId) {
                R.id.action_pause_resume -> togglePause()
                R.id.action_keyboard -> {
                    toggleSoftKeyboard()
                    true
                }
                R.id.action_fullscreen -> {
                    setFullscreen(!isFullscreen)
                    true
                }
                R.id.action_shared_files -> {
                    startActivity(Intent(this, SharedFilesActivity::class.java))
                    true
                }
                R.id.action_about -> {
                    AboutDialog.show(this)
                    true
                }
                R.id.action_quit -> {
                    confirmQuit()
                    true
                }
                else -> false
            }
        }
        fullscreenHandle.setOnClickListener { setFullscreen(false) }
        // Long-press the chevron to toggle the soft keyboard without
        // leaving full screen (the toolbar with the keyboard button is
        // hidden while full screen).
        fullscreenHandle.setOnLongClickListener {
            toggleSoftKeyboard()
            true
        }

        findViewById<View>(R.id.status_boot_again).setOnClickListener { restartApp() }
        findViewById<View>(R.id.status_close).setOnClickListener { finish() }
        findViewById<View>(R.id.status_share_log).setOnClickListener { shareBootLog() }

        NativeBridge.listener = this
        hideSystemUi()
        if (SettingsStore.fullscreenOnStart(this)) {
            setFullscreen(true)
        }
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
    }

    override fun onResume() {
        super.onResume()
        hideSystemUi()

        if (!NativeBridge.nativeIsRunning() && !VmManager.hasRom(this)) {
            finish()
            return
        }

        // The input mode may have changed in Settings while the emulator
        // kept running in the background: rebind the touch listener and
        // the pointer semantics for the new mode.
        setupInput()

        if (!NativeBridge.nativeIsRunning()) {
            // Boot only from a clean start (not after a configuration change)
            if (bootedHere) {
                showStatus(getString(R.string.mac_stopped))
            } else {
                bootedHere = true
                if (NativeBridge.nativeHadCrash()) {
                    // The previous session died from a native crash (not a
                    // clean quit): tell the user, details are in the boot log
                    android.widget.Toast.makeText(
                        this, R.string.crash_last_session, android.widget.Toast.LENGTH_LONG
                    ).show()
                }
                VmManager.writePrefs(this, SettingsStore.bootConfig(this))
                deviceDnsServer()?.let { NativeBridge.nativeSetDns(it) }
                NativeBridge.nativeSetDisplaySize(
                    resources.displayMetrics.widthPixels,
                    resources.displayMetrics.heightPixels
                )
                statusOverlay.visibility = View.GONE
                if (!NativeBridge.nativeStart(VmManager.vmdir(this).absolutePath)) {
                    showStatus(getString(R.string.mac_start_failed))
                }
            }
        } else {
            statusOverlay.visibility = View.GONE
            NativeBridge.nativePause(false)
        }
    }

    /**
     * First DNS server of the device's active network, for the slirp NAT
     * (the emulator reads it before booting). Null when unavailable; the
     * native side then falls back to a public resolver.
     */
    private fun deviceDnsServer(): String? = try {
        val cm = getSystemService(Context.CONNECTIVITY_SERVICE) as android.net.ConnectivityManager
        @Suppress("DEPRECATION")
        val linkProps = cm.activeNetwork?.let { cm.getLinkProperties(it) }
        linkProps?.dnsServers?.firstOrNull()?.hostAddress
    } catch (e: Exception) {
        null
    }

    override fun onPause() {
        super.onPause()
        NativeBridge.nativePause(true)
    }

    override fun onDestroy() {
        super.onDestroy()
        if (isFinishing) {
            NativeBridge.listener = null
        }
    }

    // ------------------------------------------------------------------
    // NativeBridge.Listener (emulator thread -> main thread)
    // ------------------------------------------------------------------

    override fun onStarted() {
        runOnUiThread { statusOverlay.visibility = View.GONE }
    }

    override fun onQuit() {
        runOnUiThread {
            if (NativeBridge.nativeWasReboot()) {
                // The Mac asked to Restart (e.g. after a disk check or the
                // installer finishing): boot again right away, like real
                // hardware. The fresh app process regenerates the prefs, so
                // a system that was just installed to the hard disk now
                // boots from there instead of the install CD.
                val now = System.currentTimeMillis()
                if (now - SettingsStore.lastAutoRebootAt(this) > REBOOT_GUARD_MS) {
                    SettingsStore.setLastAutoRebootAt(this, now)
                    // The installer just made the hard disk bootable: stop
                    // forcing the CD, or the Mac would boot the installer
                    // (and its disk check) forever.
                    if (SettingsStore.bootFromCd(this) && VmManager.hasBootableHardDisk(this)) {
                        SettingsStore.setBootFromCd(this, false)
                    }
                    showStatus(getString(R.string.mac_rebooting))
                    restartApp(autoBoot = true)
                    return@runOnUiThread
                }
                // Restart requested suspiciously fast after the previous
                // one: stop cycling and let the user look at the boot log.
            }
            showStatus(getString(R.string.mac_stopped))
        }
    }

    companion object {
        /** Guard against reboot loops: min distance between auto reboots.
         *  A Mac that restarts again within 15 s of the last auto reboot
         *  never got far enough to be usable - treat it as stuck. */
        private const val REBOOT_GUARD_MS = 15_000L

        /** Extra on the launch intent: go straight into the emulator. */
        const val EXTRA_AUTO_BOOT = "auto_boot"
    }

    override fun onError(message: String) {
        runOnUiThread { showStatus(message) }
    }

    override fun onWarning(message: String) {
        runOnUiThread {
            android.widget.Toast.makeText(this, message, android.widget.Toast.LENGTH_LONG).show()
        }
    }

    private fun showStatus(text: String) {
        statusText.text = text
        statusOverlay.visibility = View.VISIBLE
        // Offer the boot log whenever the Mac is not running anymore -
        // it contains the last native milestones before the stop/failure
        findViewById<View>(R.id.status_share_log).visibility =
            if (VmManager.bootLogFile(this) != null) View.VISIBLE else View.GONE
    }

    private fun shareBootLog() {
        val log = VmManager.bootLogFile(this) ?: return
        val uri = androidx.core.content.FileProvider.getUriForFile(
            this, "$packageName.fileprovider", log
        )
        val intent = Intent(Intent.ACTION_SEND).apply {
            type = "text/plain"
            putExtra(Intent.EXTRA_STREAM, uri)
            addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        startActivity(Intent.createChooser(intent, getString(R.string.share_bootlog)))
    }

    // ------------------------------------------------------------------
    // Immersive full screen
    // ------------------------------------------------------------------

    private fun hideSystemUi() {
        window.decorView.systemUiVisibility = (
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        or View.SYSTEM_UI_FLAG_FULLSCREEN
                        or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        or View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        or View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                        or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                )
    }

    var isFullscreen = false
        private set

    /** Hide the app bar and the modifier bar, edge to edge. */
    private fun setFullscreen(on: Boolean) {
        isFullscreen = on
        hideSystemUi()
        if (on) {
            toolbar.visibility = View.GONE
            modifiers.visibility = View.GONE
            fullscreenHandle.visibility = View.VISIBLE
            surfaceContainer.updateLayoutParams(
                top = 0, bottom = 0
            )
            // The bar (and the latched-modifier state it shows) disappears:
            // release sticky modifiers so nothing stays held invisibly.
            releaseStickyKeys()
        } else {
            toolbar.visibility = View.VISIBLE
            modifiers.visibility = View.VISIBLE
            fullscreenHandle.visibility = View.GONE
            surfaceContainer.updateLayoutParams(
                top = resources.getDimensionPixelSize(R.dimen.toolbar_height),
                bottom = resources.getDimensionPixelSize(R.dimen.modifier_bar_height)
            )
        }
    }

    private fun releaseStickyKeys() {
        for ((keycode, engaged) in stickyKeys) {
            if (engaged) NativeBridge.nativeKey(keycode, false)
        }
        stickyKeys.clear()
        for (id in intArrayOf(R.id.mod_ctrl, R.id.mod_alt, R.id.mod_cmd, R.id.mod_shift)) {
            findViewById<View>(id)?.isActivated = false
        }
        // Blind key-ups for all four Mac modifiers: heals any modifier
        // left held on the Mac by a desynced source (sticky toggle that
        // lost its state, a keyboard that disconnected mid-shortcut, ...).
        NativeBridge.nativeKey(KeyEvent.KEYCODE_CTRL_LEFT, false)
        NativeBridge.nativeKey(KeyEvent.KEYCODE_ALT_LEFT, false)
        NativeBridge.nativeKey(KeyEvent.KEYCODE_META_LEFT, false)
        NativeBridge.nativeKey(KeyEvent.KEYCODE_SHIFT_LEFT, false)
    }

    // ------------------------------------------------------------------
    // Input: touch / pen / mouse
    // ------------------------------------------------------------------

    @SuppressLint("ClickableViewAccessibility")
    private fun setupInput() {
        val touchpadMode = SettingsStore.touchpadEnabled(this)
        // Pointer semantics follow the input mode: direct touch = absolute
        // (the Mac pointer jumps to the finger), touchpad = relative deltas.
        // Relative is what mouse-grabbing programs (games, Bryce) need.
        NativeBridge.nativeSetMouseMode(touchpadMode)
        if (touchpadMode) {
            val pad = VirtualTouchpad(macView, object : VirtualTouchpad.Sink {
                override fun pointerMove(dx: Int, dy: Int) {
                    NativeBridge.nativeMouseRel(
                        scaleDeltaX(dx), scaleDeltaY(dy)
                    )
                }

                override fun button(button: Int, down: Boolean) {
                    NativeBridge.nativeMouseButton(button, down)
                }

                override fun wheel(dy: Int) {
                    NativeBridge.nativeWheel(dy)
                }
            })
            touchpad = pad
            macView.setOnTouchListener { _, event -> pad.onTouchEvent(event) }
        } else {
            touchpad = null
            macView.setOnTouchListener { _, event -> handleDirectTouch(event) }
        }
    }

    /** View-pixel delta -> Mac-pixel delta (the surface is scaled, and the
     *  pointer should follow the finger 1:1 on screen). */
    private fun scaleDeltaX(dx: Int): Int =
        (dx * macWidth / macView.width.coerceAtLeast(1))

    private fun scaleDeltaY(dy: Int): Int =
        (dy * macHeight / macView.height.coerceAtLeast(1))

    /** Legacy behaviour: the Mac pointer jumps to wherever the finger is. */
    private fun handleDirectTouch(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                if (event.actionMasked == MotionEvent.ACTION_POINTER_DOWN && event.pointerCount == 2) {
                    // Second finger = right click
                    NativeBridge.nativeMouseButton(1, true)
                    NativeBridge.nativeMouseButton(1, false)
                } else if (event.actionIndex == 0) {
                    sendMousePosition(event.x, event.y)
                    NativeBridge.nativeMouseButton(0, true)
                }
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                // Track the primary pointer
                sendMousePosition(event.getX(0), event.getY(0))
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                if (event.actionMasked == MotionEvent.ACTION_UP) {
                    sendMousePosition(event.x, event.y)
                    NativeBridge.nativeMouseButton(0, false)
                }
                return true
            }
            MotionEvent.ACTION_HOVER_MOVE -> {
                sendMousePosition(event.x, event.y)
                return true
            }
        }
        return false
    }

    private fun sendMousePosition(x: Float, y: Float) {
        val w = macView.width.coerceAtLeast(1)
        val h = macView.height.coerceAtLeast(1)
        val nx = ((x / w) * 10000f).toInt().coerceIn(0, 10000)
        val ny = ((y / h) * 10000f).toInt().coerceIn(0, 10000)
        NativeBridge.nativeMouseMotion(nx, ny)
    }

    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        if (event.action == MotionEvent.ACTION_SCROLL) {
            val vscroll = event.getAxisValue(MotionEvent.AXIS_VSCROLL)
            if (vscroll != 0f) {
                NativeBridge.nativeWheel(if (vscroll > 0) 1 else -1)
                return true
            }
        } else if (event.action == MotionEvent.ACTION_HOVER_MOVE) {
            if (SettingsStore.touchpadEnabled(this)) {
                // Physical mouse / pen hovering in touchpad mode: motion is
                // relative, so convert to deltas. Re-anchor on enter (no
                // last position yet) and on huge jumps (re-entering the
                // surface from outside produces one leap that must not
                // become a flick).
                if (hoverX.isNaN() ||
                    abs(event.x - hoverX) > macView.width / 3f ||
                    abs(event.y - hoverY) > macView.height / 3f
                ) {
                    hoverX = event.x
                    hoverY = event.y
                }
                val dx = (event.x - hoverX).toInt()
                val dy = (event.y - hoverY).toInt()
                hoverX = event.x
                hoverY = event.y
                if (dx != 0 || dy != 0)
                    NativeBridge.nativeMouseRel(scaleDeltaX(dx), scaleDeltaY(dy))
            } else {
                sendMousePosition(event.x, event.y)
            }
            return true
        }
        return super.dispatchGenericMotionEvent(event)
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.keyCode == KeyEvent.KEYCODE_BACK) {
            if (event.action == KeyEvent.ACTION_UP) {
                // With the soft keyboard open, BACK closes the keyboard
                // first instead of leaving full screen or quitting.
                if (softKeyboardVisible) {
                    toggleSoftKeyboard()
                } else if (isFullscreen) {
                    setFullscreen(false)
                } else {
                    confirmQuit()
                }
            }
            return true
        }
        // Hardware / Bluetooth keyboards: pass the keycode only. The Mac
        // derives the character from keycode + modifier state itself;
        // also injecting event.unicodeChar would type every character
        // twice. Soft-keyboard text arrives separately through the hidden
        // EditText (afterTextChanged -> nativeText).
        if (event.action == KeyEvent.ACTION_DOWN) {
            if (event.repeatCount == 0)
                NativeBridge.nativeKey(event.keyCode, true)
            return true
        }
        if (event.action == KeyEvent.ACTION_UP) {
            NativeBridge.nativeKey(event.keyCode, false)
            // A physical modifier release also clears the matching sticky
            // on-screen toggle, so the bar reflects the real state.
            when (event.keyCode) {
                KeyEvent.KEYCODE_SHIFT_LEFT, KeyEvent.KEYCODE_SHIFT_RIGHT ->
                    clearStickyModifier(R.id.mod_shift, KeyEvent.KEYCODE_SHIFT_LEFT)
                KeyEvent.KEYCODE_CTRL_LEFT, KeyEvent.KEYCODE_CTRL_RIGHT ->
                    clearStickyModifier(R.id.mod_ctrl, KeyEvent.KEYCODE_CTRL_LEFT)
                KeyEvent.KEYCODE_ALT_LEFT, KeyEvent.KEYCODE_ALT_RIGHT ->
                    clearStickyModifier(R.id.mod_alt, KeyEvent.KEYCODE_ALT_LEFT)
                KeyEvent.KEYCODE_META_LEFT, KeyEvent.KEYCODE_META_RIGHT ->
                    clearStickyModifier(R.id.mod_cmd, KeyEvent.KEYCODE_META_LEFT)
            }
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    /** Clear a sticky on-screen modifier (used when the physical key is released). */
    private fun clearStickyModifier(viewId: Int, keycode: Int) {
        if (stickyKeys[keycode] == true) {
            stickyKeys[keycode] = false
            findViewById<View>(viewId)?.isActivated = false
        }
    }

    // ------------------------------------------------------------------
    // On-screen modifier keys
    // ------------------------------------------------------------------

    private fun setupModifiers() {
        bindToggle(R.id.mod_ctrl, KeyEvent.KEYCODE_CTRL_LEFT)
        bindToggle(R.id.mod_alt, KeyEvent.KEYCODE_ALT_LEFT)
        bindToggle(R.id.mod_cmd, KeyEvent.KEYCODE_META_LEFT)
        bindToggle(R.id.mod_shift, KeyEvent.KEYCODE_SHIFT_LEFT)

        bindTap(R.id.mod_esc, KeyEvent.KEYCODE_ESCAPE)
        bindTap(R.id.mod_enter, KeyEvent.KEYCODE_ENTER)
        bindTap(R.id.mod_del, KeyEvent.KEYCODE_DEL)
        bindTap(R.id.mod_up, KeyEvent.KEYCODE_DPAD_UP)
        bindTap(R.id.mod_down, KeyEvent.KEYCODE_DPAD_DOWN)
        bindTap(R.id.mod_left, KeyEvent.KEYCODE_DPAD_LEFT)
        bindTap(R.id.mod_right, KeyEvent.KEYCODE_DPAD_RIGHT)
    }

    private fun bindToggle(resId: Int, keycode: Int) {
        val view = findViewById<View>(resId)
        view.isActivated = false
        view.setOnClickListener {
            val engaged = !(stickyKeys[keycode] ?: false)
            stickyKeys[keycode] = engaged
            view.isActivated = engaged
            NativeBridge.nativeKey(keycode, engaged)
        }
    }

    private fun bindTap(resId: Int, keycode: Int) {
        findViewById<View>(resId).setOnClickListener {
            NativeBridge.nativeKey(keycode, true)
            NativeBridge.nativeKey(keycode, false)
        }
    }

    // ------------------------------------------------------------------
    // Soft keyboard (through a hidden EditText)
    // ------------------------------------------------------------------

    private fun setupSoftKeyboardCapture() {
        hiddenInput.addTextChangedListener(object : android.text.TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: android.text.Editable?) {
                val text = s?.toString() ?: return
                for (c in text) {
                    NativeBridge.nativeText(c.code)
                }
                s.clear()
            }
        })
    }

    // Whether the soft keyboard is currently believed to be showing.
    // InputMethodManager.isActive() stays true after the IME is hidden,
    // so it cannot be used to track visibility.
    private var softKeyboardVisible = false

    private fun toggleSoftKeyboard(): Boolean {
        val imm = getSystemService(INPUT_METHOD_SERVICE) as InputMethodManager
        if (softKeyboardVisible) {
            imm.hideSoftInputFromWindow(hiddenInput.windowToken, 0)
            softKeyboardVisible = false
            // Text entry is over: a modifier latched for a shortcut would
            // otherwise stay held invisibly. Hide the bar again if we are
            // full screen (it was raised above the keyboard).
            releaseStickyKeys()
            if (isFullscreen) modifiers.visibility = View.GONE
        } else {
            // Never start text entry with a modifier latched on the Mac -
            // it would corrupt everything typed (control codes, shortcuts).
            releaseStickyKeys()
            hiddenInput.requestFocus()
            // SHOW_FORCED is the only variant that reliably opens the IME
            // while the activity keeps SYSTEM_UI_FLAG_FULLSCREEN set;
            // SHOW_IMPLICIT is routinely ignored by Gboard in that state.
            imm.showSoftInput(hiddenInput, InputMethodManager.SHOW_FORCED)
            softKeyboardVisible = true
            if (isFullscreen) {
                // Keep the modifier bar reachable above the keyboard:
                // its state (a latched CTRL is pink) must stay visible,
                // and arrows/esc/del remain useful while typing.
                modifiers.visibility = View.VISIBLE
            }
        }
        return true
    }

    // ------------------------------------------------------------------
    // Pause / quit
    // ------------------------------------------------------------------

    private var paused = false

    private fun togglePause(): Boolean {
        paused = !paused
        NativeBridge.nativePause(paused)
        toolbar.menu.findItem(R.id.action_pause_resume)?.setTitle(
            if (paused) R.string.action_resume else R.string.action_pause
        )
        showStatus(getString(if (paused) R.string.mac_paused else R.string.mac_running))
        if (!paused) statusOverlay.visibility = View.GONE
        return true
    }

    private fun confirmQuit() {
        MaterialAlertDialogBuilder(this)
            .setTitle(R.string.quit_title)
            .setMessage(R.string.quit_message)
            .setPositiveButton(R.string.action_quit) { _, _ ->
                if (NativeBridge.nativeIsRunning()) {
                    showStatus(getString(R.string.mac_shutting_down))
                    NativeBridge.nativeStop()
                } else {
                    finish()
                }
            }
            .setNeutralButton(R.string.force_quit) { _, _ ->
                finishAffinity()
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    /** Only one emulator boot per process: restart the app to boot again.
     *  With [autoBoot] the launcher drops straight back into the emulator
     *  (used when the Mac itself asked to restart). */
    private fun restartApp(autoBoot: Boolean = false) {
        val intent = packageManager.getLaunchIntentForPackage(packageName)
        intent?.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
        if (autoBoot) intent?.putExtra(EXTRA_AUTO_BOOT, true)
        startActivity(intent)
        Runtime.getRuntime().exit(0)
    }

}

/** Update the top/bottom margins of a FrameLayout child without touching left/right. */
private fun View.updateLayoutParams(top: Int, bottom: Int) {
    val lp = layoutParams as? FrameLayout.LayoutParams ?: return
    lp.topMargin = top
    lp.bottomMargin = bottom
    layoutParams = lp
}

/**
 * SurfaceView that keeps the aspect ratio of the Mac video mode,
 * letter-boxed inside the available space.
 */
class MacSurfaceView @JvmOverloads constructor(
    context: android.content.Context,
    attrs: android.util.AttributeSet? = null
) : SurfaceView(context, attrs) {

    private var aspectW = 4
    private var aspectH = 3
    private var stretch = false

    fun setAspectRatio(w: Int, h: Int) {
        if (w > 0 && h > 0) {
            aspectW = w
            aspectH = h
            requestLayout()
        }
    }

    /** true = fill the available space, ignoring the video mode aspect ratio. */
    fun setStretch(on: Boolean) {
        if (stretch != on) {
            stretch = on
            requestLayout()
        }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val availableW = MeasureSpec.getSize(widthMeasureSpec)
        val availableH = MeasureSpec.getSize(heightMeasureSpec)
        var w = availableW
        var h = if (stretch) availableH else (w * aspectH / aspectW)
        if (h > availableH) {
            h = availableH
            w = h * aspectW / aspectH
        }
        if (w < 1) w = 1
        if (h < 1) h = 1
        setMeasuredDimension(w, h)
    }
}
