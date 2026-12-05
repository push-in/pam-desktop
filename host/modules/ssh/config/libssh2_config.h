/* libssh2 configuration of the pam-desktop ssh module (POSIX: Linux, macOS).
 * Windows uses the hand-crafted block of libssh2_setup.h instead. */
#ifndef PAM_SSH_LIBSSH2_CONFIG_H
#define PAM_SSH_LIBSSH2_CONFIG_H

#define HAVE_UNISTD_H 1
#define HAVE_INTTYPES_H 1
#define HAVE_SYS_SELECT_H 1
#define HAVE_SYS_UIO_H 1
#define HAVE_SYS_SOCKET_H 1
#define HAVE_SYS_IOCTL_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_UN_H 1
#define HAVE_ARPA_INET_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_GETTIMEOFDAY 1
#define HAVE_STRTOLL 1
#define HAVE_SNPRINTF 1
#define HAVE_POLL 1
#define HAVE_O_NONBLOCK 1

#endif
