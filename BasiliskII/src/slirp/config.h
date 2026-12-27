/*
 *  config.h - slirp build configuration (Android port)
 *
 *  Supplied by the Android CMake build when compiling the vendored
 *  slirp library; the defines match bionic libc. The desktop (Unix)
 *  builds generate their own config.h and this file is not used there
 *  (it is only found through slirp's own include path).
 */
#ifndef SLIRP_ANDROID_CONFIG_H
#define SLIRP_ANDROID_CONFIG_H

#define HAVE_STDINT_H 1
/* bionic has no sys/bitypes.h; stdint.h provides the fixed-width types */
#undef HAVE_SYS_BITYPES_H
#define HAVE_UNISTD_H 1
#define HAVE_SYS_TIME_H 1
#define TIME_WITH_SYS_TIME 1
#define HAVE_MEMMOVE 1
#define HAVE_STRDUP 1
#define HAVE_STRING_H 1
/* bionic has strerror() (misc.c would otherwise use glibc's sys_errlist) */
#define HAVE_STRERROR 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_ARPA_INET_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_SOCKET_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_INET_ATON 1
#define HAVE_RANDOM 1
#define HAVE_SRANDOM 1
#define HAVE_READV 1
#define HAVE_SYS_STROPTS_H 0

#endif
