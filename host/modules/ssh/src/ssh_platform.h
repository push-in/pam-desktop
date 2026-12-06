/* What differs between POSIX (Linux, macOS) and Windows: sockets and their
 * errors, poll, the wake channel of a session thread, and local files (the
 * SFTP transfers). Everything else in the module is portable C11 + pthreads
 * (winpthreads under MinGW). */
#ifndef PAM_SSH_PLATFORM_H
#define PAM_SSH_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
typedef SOCKET ssh_socket;
#define SSH_NO_SOCKET INVALID_SOCKET
typedef intptr_t ssh_file; /* a HANDLE */
#define SSH_NO_FILE ((intptr_t)-1)
#ifndef SHUT_RDWR
#define SHUT_RDWR SD_BOTH
#endif
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
typedef int ssh_socket;
#define SSH_NO_SOCKET (-1)
typedef int ssh_file;
#define SSH_NO_FILE (-1)
#endif

/* Winsock is started by each module instance (pam_ssh_module_new) and
 * stopped by its destroy; WSAStartup/WSACleanup count, so instances and the
 * host's own use of Winsock do not disturb one another. No-ops on POSIX. */
bool ssh_net_start(void);
void ssh_net_stop(void);

/* The last socket error as an errno value (EAGAIN for "would block",
 * EINPROGRESS for a connect under way, ECONNREFUSED, ETIMEDOUT, EADDRINUSE,
 * EACCES, EINTR...). */
int ssh_net_error(void);
bool ssh_net_would_block(int error);

/* A socket that is close-on-exec, raises no SIGPIPE and does not block. */
ssh_socket ssh_socket_open(int family, int type, int protocol);
void ssh_socket_nonblocking(ssh_socket sock);
void ssh_socket_close(ssh_socket sock);
/* A socket accepted from a listener, prepared as by ssh_socket_open. */
ssh_socket ssh_socket_accept(ssh_socket listener, struct sockaddr *peer, socklen_t *length);
/* The listener options of Rust's TcpListener::bind: SO_REUSEADDR on POSIX,
 * nothing on Windows (where it would let another process take the port). */
void ssh_socket_listener_options(ssh_socket sock);
ptrdiff_t ssh_socket_recv(ssh_socket sock, void *buffer, size_t length);
ptrdiff_t ssh_socket_send(ssh_socket sock, const void *buffer, size_t length);

/* poll(2), WSAPoll on Windows. */
int ssh_poll(struct pollfd *fds, size_t count, int timeout_ms);
/* Waits for a non-blocking connect; 0 when done (*error the result, 0 for
 * connected), -1 at the timeout. */
int ssh_connect_wait(ssh_socket sock, int timeout_ms, int *error);

/* The wake channel of a session thread: a pipe on POSIX, a connected
 * loopback socket pair on Windows (WSAPoll takes sockets only). Both ends
 * are non-blocking. */
bool ssh_wake_open(ssh_socket ends[2]);
void ssh_wake_signal(ssh_socket write_end);
void ssh_wake_drain(ssh_socket read_end);
void ssh_wake_close(ssh_socket ends[2]);

/* Local files of the transfers; errors as errno values (ENOENT, EACCES,
 * ENOSPC, EIO), mapped from the system's like Rust's io::ErrorKind. Paths are
 * UTF-8 (wide paths on Windows). */
bool ssh_path_absolute(const char *path);
bool ssh_path_separator(char c);
ssh_file ssh_file_open_read(const char *path, uint64_t *size, int *error);
ssh_file ssh_file_create(const char *path, int *error);
ptrdiff_t ssh_file_read(ssh_file file, void *buffer, size_t length, int *error);
ptrdiff_t ssh_file_write(ssh_file file, const void *buffer, size_t length, int *error);
int ssh_file_sync(ssh_file file, int *error);
int ssh_file_close(ssh_file file, int *error);
int ssh_file_replace(const char *from, const char *to, int *error);
void ssh_file_remove(const char *path);

#endif
