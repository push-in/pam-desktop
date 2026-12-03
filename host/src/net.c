/* See net.h. */
#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "net.h"

#include <errno.h>

#include "util.h"

#ifdef _WIN32
static INIT_ONCE started_once = INIT_ONCE_STATIC_INIT;
static bool started;

static BOOL CALLBACK start(PINIT_ONCE once, PVOID parameter, PVOID *context) {
    (void)once, (void)parameter, (void)context;
    WSADATA data;
    started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    return TRUE;
}

bool pam_net_start(void) {
    InitOnceExecuteOnce(&started_once, start, NULL, NULL);
    return started;
}

pam_socket pam_net_socket(int family) {
    pam_socket s = WSASocketW(family, SOCK_STREAM, IPPROTO_TCP, NULL, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) return s;
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
    return s;
}

static bool in_progress(void) { return WSAGetLastError() == WSAEWOULDBLOCK; }

static int poll_one(pam_socket socket, short events, int timeout_ms, short *revents) {
    WSAPOLLFD entry = {.fd = socket, .events = events};
    int ready = WSAPoll(&entry, 1, timeout_ms);
    *revents = entry.revents;
    return ready;
}

#define WOULD_BLOCK() (WSAGetLastError() == WSAEWOULDBLOCK || WSAGetLastError() == WSAEINTR)
#define POLL_IN POLLRDNORM
#define POLL_OUT POLLWRNORM

void pam_net_close(pam_socket socket) {
    if (socket != INVALID_SOCKET) closesocket(socket);
}
#else
#include <fcntl.h>
#include <unistd.h>

bool pam_net_start(void) { return true; }

#ifdef __APPLE__
pam_socket pam_net_socket(int family) {
    pam_socket s = socket(family, SOCK_STREAM, 0);
    if (s < 0) return s;
    fcntl(s, F_SETFD, FD_CLOEXEC);
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    return s;
}
#define MSG_NOSIGNAL 0
#else
pam_socket pam_net_socket(int family) { return socket(family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0); }
#endif

static bool in_progress(void) { return errno == EINPROGRESS; }

static int poll_one(pam_socket socket, short events, int timeout_ms, short *revents) {
    struct pollfd entry = {.fd = socket, .events = events};
    int ready;
    do ready = poll(&entry, 1, timeout_ms);
    while (ready < 0 && errno == EINTR);
    *revents = entry.revents;
    return ready;
}

#define WOULD_BLOCK() (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
#define POLL_IN POLLIN
#define POLL_OUT POLLOUT

void pam_net_close(pam_socket socket) {
    if (socket >= 0) close(socket);
}
#endif

pam_socket pam_net_connect(const struct addrinfo *address, uint64_t timeout_ms) {
    pam_socket s = pam_net_socket(address->ai_family);
    if (s == PAM_NO_SOCKET) return s;
    if (connect(s, address->ai_addr, (int)address->ai_addrlen) == 0) return s;
    if (!in_progress()) {
        pam_net_close(s);
        return PAM_NO_SOCKET;
    }
    uint64_t deadline = pam_monotonic_ms() + timeout_ms;
    for (;;) {
        uint64_t now = pam_monotonic_ms();
        if (now >= deadline) break;
        short revents = 0;
        int ready = poll_one(s, POLL_OUT, (int)(deadline - now), &revents);
        if (ready <= 0) break;
        int error = 0;
        socklen_t size = sizeof error;
        if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&error, &size) == 0 && error == 0 &&
            !(revents & (POLLERR | POLLHUP)))
            return s;
        break;
    }
    pam_net_close(s);
    return PAM_NO_SOCKET;
}

int pam_net_wait(pam_socket socket, bool write, int timeout_ms) {
    short revents = 0;
    int ready = poll_one(socket, write ? POLL_OUT : POLL_IN, timeout_ms, &revents);
    if (ready < 0) return -1;
    return ready > 0;
}

long pam_net_send(pam_socket socket, const void *bytes, size_t length) {
#ifdef _WIN32
    int count = send(socket, bytes, length > INT32_MAX ? INT32_MAX : (int)length, 0);
#else
    ssize_t count = send(socket, bytes, length, MSG_NOSIGNAL);
#endif
    if (count < 0 && WOULD_BLOCK()) return -2;
    return count < 0 ? -1 : (long)count;
}

long pam_net_recv(pam_socket socket, void *buffer, size_t capacity) {
#ifdef _WIN32
    int count = recv(socket, buffer, capacity > INT32_MAX ? INT32_MAX : (int)capacity, 0);
#else
    ssize_t count = recv(socket, buffer, capacity, 0);
#endif
    if (count < 0 && WOULD_BLOCK()) return -2;
    return count < 0 ? -1 : (long)count;
}
