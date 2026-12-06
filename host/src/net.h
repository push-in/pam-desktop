/* The few socket calls the WebSocket stream needs, on POSIX sockets and on
 * Winsock: a non-blocking, non-inherited TCP socket, a connect awaited for
 * a while, a wait for readiness and a close. */
#ifndef PAM_HOST_NET_H
#define PAM_HOST_NET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET pam_socket;
#define PAM_NO_SOCKET INVALID_SOCKET
#define PAM_SHUT_BOTH SD_BOTH
#else
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
typedef int pam_socket;
#define PAM_NO_SOCKET (-1)
#define PAM_SHUT_BOTH SHUT_RDWR
#endif

/* Winsock started once (WSAStartup); true where there is nothing to start. */
bool pam_net_start(void);
/* A non-blocking TCP socket no child inherits (and, on macOS, that raises
 * no SIGPIPE), or PAM_NO_SOCKET with the OS error in errno / WSAGetLastError. */
pam_socket pam_net_socket(int family);
/* A connected, non-blocking socket to `address` within `timeout_ms`, or
 * PAM_NO_SOCKET. */
pam_socket pam_net_connect(const struct addrinfo *address, uint64_t timeout_ms);
/* Waits until the socket can be read (`write` false) or written: 1 ready,
 * 0 timeout, -1 error. */
int pam_net_wait(pam_socket socket, bool write, int timeout_ms);
/* send/recv: bytes moved, -2 when it would block, -1 on an error; recv
 * returns 0 at the end of the stream. */
long pam_net_send(pam_socket socket, const void *bytes, size_t length);
long pam_net_recv(pam_socket socket, void *buffer, size_t capacity);
void pam_net_close(pam_socket socket);

#endif
