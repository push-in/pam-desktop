/* See ssh_platform.h. */
#include "ssh_platform.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

/* ---- Winsock ---------------------------------------------------------------- */

#ifdef _WIN32

bool ssh_net_start(void)
{
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
}

void ssh_net_stop(void) { WSACleanup(); }

static int from_wsa(int error)
{
    switch (error) {
    case WSAEWOULDBLOCK:
        return EAGAIN;
    case WSAEINPROGRESS:
    case WSAEALREADY:
        return EINPROGRESS;
    case WSAEINTR:
        return EINTR;
    case WSAECONNREFUSED:
        return ECONNREFUSED;
    case WSAETIMEDOUT:
        return ETIMEDOUT;
    case WSAEADDRINUSE:
        return EADDRINUSE;
    case WSAEACCES:
        return EACCES;
    case WSAECONNRESET:
        return ECONNRESET;
    case WSAENETUNREACH:
    case WSAEHOSTUNREACH:
        return EHOSTUNREACH;
    default:
        return EIO;
    }
}

int ssh_net_error(void) { return from_wsa(WSAGetLastError()); }

ssh_socket ssh_socket_open(int family, int type, int protocol)
{
    /* WSA_FLAG_NO_HANDLE_INHERIT: the close-on-exec of Windows */
    SOCKET sock = WSASocketW(family, type, protocol, NULL, 0,
                             WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (sock != INVALID_SOCKET)
        ssh_socket_nonblocking(sock);
    return sock;
}

void ssh_socket_nonblocking(ssh_socket sock)
{
    u_long on = 1;
    ioctlsocket(sock, FIONBIO, &on);
}

void ssh_socket_close(ssh_socket sock)
{
    if (sock != INVALID_SOCKET)
        closesocket(sock);
}

ssh_socket ssh_socket_accept(ssh_socket listener, struct sockaddr *peer, socklen_t *length)
{
    SOCKET sock = accept(listener, peer, length);
    if (sock != INVALID_SOCKET) {
        SetHandleInformation((HANDLE)sock, HANDLE_FLAG_INHERIT, 0);
        ssh_socket_nonblocking(sock);
    }
    return sock;
}

void ssh_socket_listener_options(ssh_socket sock) { (void)sock; }

ptrdiff_t ssh_socket_recv(ssh_socket sock, void *buffer, size_t length)
{
    int n = recv(sock, buffer, length > INT32_MAX ? INT32_MAX : (int)length, 0);
    return n == SOCKET_ERROR ? -1 : n;
}

ptrdiff_t ssh_socket_send(ssh_socket sock, const void *buffer, size_t length)
{
    int n = send(sock, buffer, length > INT32_MAX ? INT32_MAX : (int)length, 0);
    return n == SOCKET_ERROR ? -1 : n;
}

int ssh_poll(struct pollfd *fds, size_t count, int timeout_ms)
{
    int ready = WSAPoll(fds, (ULONG)count, timeout_ms);
    return ready == SOCKET_ERROR ? -1 : ready;
}

/* select() rather than WSAPoll: WSAPoll does not report a refused connect
 * before Windows 10 2004. */
int ssh_connect_wait(ssh_socket sock, int timeout_ms, int *error)
{
    fd_set writable, failed;
    FD_ZERO(&writable);
    FD_ZERO(&failed);
    FD_SET(sock, &writable);
    FD_SET(sock, &failed);
    struct timeval wait = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    int ready = select(0, NULL, &writable, &failed, &wait);
    if (ready == 0)
        return -1;
    if (ready == SOCKET_ERROR) {
        *error = ssh_net_error();
        return 0;
    }
    int value = 0, size = sizeof(value);
    if (getsockopt(sock, SOL_SOCKET, SO_ERROR, (char *)&value, &size) != 0)
        value = WSAGetLastError();
    *error = value ? from_wsa(value) : 0;
    return 0;
}

bool ssh_wake_open(ssh_socket ends[2])
{
    ends[0] = ends[1] = INVALID_SOCKET;
    SOCKET listener = ssh_socket_open(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET)
        return false;
    u_long off = 0;
    ioctlsocket(listener, FIONBIO, &off);
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof(address);
    BOOL exclusive = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&exclusive,
               sizeof(exclusive));
    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) != 0 ||
        listen(listener, 1) != 0 ||
        getsockname(listener, (struct sockaddr *)&address, &size) != 0)
        goto fail;
    ends[1] = ssh_socket_open(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ends[1] == INVALID_SOCKET)
        goto fail;
    ioctlsocket(ends[1], FIONBIO, &off);
    if (connect(ends[1], (struct sockaddr *)&address, sizeof(address)) != 0)
        goto fail;
    /* the accepted end must be the one just connected: compare addresses */
    struct sockaddr_in local = {0}, peer = {0};
    int local_size = sizeof(local), peer_size = sizeof(peer);
    getsockname(ends[1], (struct sockaddr *)&local, &local_size);
    ends[0] = accept(listener, (struct sockaddr *)&peer, &peer_size);
    if (ends[0] == INVALID_SOCKET || peer.sin_port != local.sin_port ||
        peer.sin_addr.s_addr != local.sin_addr.s_addr)
        goto fail;
    SetHandleInformation((HANDLE)ends[0], HANDLE_FLAG_INHERIT, 0);
    closesocket(listener);
    BOOL one = TRUE;
    setsockopt(ends[1], IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
    ssh_socket_nonblocking(ends[0]);
    ssh_socket_nonblocking(ends[1]);
    return true;
fail:
    closesocket(listener);
    ssh_wake_close(ends);
    return false;
}

void ssh_wake_signal(ssh_socket write_end)
{
    char byte = 1;
    send(write_end, &byte, 1, 0); /* a full buffer already wakes the thread */
}

void ssh_wake_drain(ssh_socket read_end)
{
    char buffer[64];
    while (recv(read_end, buffer, sizeof(buffer), 0) > 0) {
    }
}

void ssh_wake_close(ssh_socket ends[2])
{
    for (int i = 0; i < 2; i++) {
        if (ends[i] != INVALID_SOCKET)
            closesocket(ends[i]);
        ends[i] = INVALID_SOCKET;
    }
}

#else /* POSIX */

bool ssh_net_start(void) { return true; }
void ssh_net_stop(void) {}

int ssh_net_error(void) { return errno == EWOULDBLOCK ? EAGAIN : errno; }

static void cloexec(int fd)
{
    int flags = fcntl(fd, F_GETFD, 0);
    if (flags >= 0)
        fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
}

void ssh_socket_nonblocking(ssh_socket sock)
{
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags >= 0)
        fcntl(sock, F_SETFL, flags | O_NONBLOCK);
}

static void no_sigpipe(int sock)
{
#ifdef SO_NOSIGPIPE
    int one = 1;
    setsockopt(sock, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
    (void)sock;
#endif
}

ssh_socket ssh_socket_open(int family, int type, int protocol)
{
#ifdef SOCK_CLOEXEC
    int sock = socket(family, type | SOCK_CLOEXEC, protocol);
#else
    int sock = socket(family, type, protocol);
#endif
    if (sock < 0)
        return -1;
    cloexec(sock);
    no_sigpipe(sock);
    ssh_socket_nonblocking(sock);
    return sock;
}

void ssh_socket_close(ssh_socket sock)
{
    if (sock >= 0)
        close(sock);
}

ssh_socket ssh_socket_accept(ssh_socket listener, struct sockaddr *peer, socklen_t *length)
{
    int sock = accept(listener, peer, length);
    if (sock >= 0) {
        cloexec(sock);
        no_sigpipe(sock);
        ssh_socket_nonblocking(sock);
    }
    return sock;
}

void ssh_socket_listener_options(ssh_socket sock)
{
    int one = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
}

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

ptrdiff_t ssh_socket_recv(ssh_socket sock, void *buffer, size_t length)
{
    return recv(sock, buffer, length, 0);
}

ptrdiff_t ssh_socket_send(ssh_socket sock, const void *buffer, size_t length)
{
    return send(sock, buffer, length, MSG_NOSIGNAL);
}

int ssh_poll(struct pollfd *fds, size_t count, int timeout_ms)
{
    return poll(fds, (nfds_t)count, timeout_ms);
}

int ssh_connect_wait(ssh_socket sock, int timeout_ms, int *error)
{
    struct pollfd p = {sock, POLLOUT, 0};
    int ready = poll(&p, 1, timeout_ms);
    if (ready == 0)
        return -1;
    if (ready < 0) {
        *error = errno;
        return 0;
    }
    int value = 0;
    socklen_t size = sizeof(value);
    if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &value, &size) < 0)
        value = errno;
    *error = value;
    return 0;
}

bool ssh_wake_open(ssh_socket ends[2])
{
    if (pipe(ends) < 0) {
        ends[0] = ends[1] = -1;
        return false;
    }
    for (int i = 0; i < 2; i++) {
        ssh_socket_nonblocking(ends[i]);
        cloexec(ends[i]);
    }
    return true;
}

void ssh_wake_signal(ssh_socket write_end)
{
    char byte = 1;
    ssize_t written = write(write_end, &byte, 1);
    (void)written; /* a full pipe already wakes the thread */
}

void ssh_wake_drain(ssh_socket read_end)
{
    char buffer[64];
    while (read(read_end, buffer, sizeof(buffer)) > 0) {
    }
}

void ssh_wake_close(ssh_socket ends[2])
{
    for (int i = 0; i < 2; i++) {
        if (ends[i] >= 0)
            close(ends[i]);
        ends[i] = -1;
    }
}

#endif

bool ssh_net_would_block(int error) { return error == EAGAIN || error == EINTR; }

/* ---- local files ------------------------------------------------------------- */

#ifdef _WIN32

/* std::path::Path::is_absolute on Windows: a drive with a root (C:\, C:/) or
 * a UNC / verbatim prefix (\\server\share, \\?\). */
bool ssh_path_absolute(const char *path)
{
    if (((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
        path[1] == ':' && (path[2] == '\\' || path[2] == '/'))
        return true;
    return path[0] == '\\' && path[1] == '\\';
}

bool ssh_path_separator(char c) { return c == '/' || c == '\\'; }

static wchar_t *wide(const char *path)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (n <= 0)
        return NULL;
    wchar_t *out = malloc((size_t)n * sizeof(wchar_t));
    if (out && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, out, n) != n) {
        free(out);
        return NULL;
    }
    return out;
}

/* Rust's io::ErrorKind from a Win32 error (library/std/src/sys/pal/windows). */
static int from_win32(DWORD error)
{
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
    case ERROR_BAD_NETPATH:
    case ERROR_BAD_NET_NAME:
        return ENOENT;
    case ERROR_ACCESS_DENIED:
        return EACCES;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return ENOSPC;
    default:
        return EIO;
    }
}

static ssh_file open_wide(const char *path, DWORD access, DWORD disposition, int *error)
{
    wchar_t *name = wide(path);
    if (!name) {
        *error = ENOENT;
        return SSH_NO_FILE;
    }
    HANDLE file = CreateFileW(name, access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, disposition, FILE_ATTRIBUTE_NORMAL, NULL);
    free(name);
    if (file == INVALID_HANDLE_VALUE) {
        *error = from_win32(GetLastError());
        return SSH_NO_FILE;
    }
    return (ssh_file)file;
}

ssh_file ssh_file_open_read(const char *path, uint64_t *size, int *error)
{
    ssh_file file = open_wide(path, GENERIC_READ, OPEN_EXISTING, error);
    if (file == SSH_NO_FILE)
        return file;
    LARGE_INTEGER length;
    if (!GetFileSizeEx((HANDLE)file, &length)) {
        *error = from_win32(GetLastError());
        CloseHandle((HANDLE)file);
        return SSH_NO_FILE;
    }
    *size = (uint64_t)length.QuadPart;
    return file;
}

ssh_file ssh_file_create(const char *path, int *error)
{
    return open_wide(path, GENERIC_WRITE, CREATE_ALWAYS, error);
}

ptrdiff_t ssh_file_read(ssh_file file, void *buffer, size_t length, int *error)
{
    DWORD got = 0;
    if (!ReadFile((HANDLE)file, buffer, length > 0x40000000 ? 0x40000000 : (DWORD)length, &got,
                  NULL)) {
        DWORD code = GetLastError();
        if (code == ERROR_BROKEN_PIPE || code == ERROR_HANDLE_EOF)
            return 0;
        *error = from_win32(code);
        return -1;
    }
    return (ptrdiff_t)got;
}

ptrdiff_t ssh_file_write(ssh_file file, const void *buffer, size_t length, int *error)
{
    DWORD put = 0;
    if (!WriteFile((HANDLE)file, buffer, length > 0x40000000 ? 0x40000000 : (DWORD)length, &put,
                   NULL)) {
        *error = from_win32(GetLastError());
        return -1;
    }
    return (ptrdiff_t)put;
}

int ssh_file_sync(ssh_file file, int *error)
{
    if (!FlushFileBuffers((HANDLE)file)) {
        *error = from_win32(GetLastError());
        return -1;
    }
    return 0;
}

int ssh_file_close(ssh_file file, int *error)
{
    if (!CloseHandle((HANDLE)file)) {
        *error = from_win32(GetLastError());
        return -1;
    }
    return 0;
}

int ssh_file_replace(const char *from, const char *to, int *error)
{
    wchar_t *a = wide(from), *b = wide(to);
    BOOL ok = a && b && MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING);
    DWORD code = ok ? 0 : (a && b ? GetLastError() : ERROR_FILE_NOT_FOUND);
    free(a);
    free(b);
    if (!ok) {
        *error = from_win32(code);
        return -1;
    }
    return 0;
}

void ssh_file_remove(const char *path)
{
    wchar_t *name = wide(path);
    if (name)
        DeleteFileW(name);
    free(name);
}

#else /* POSIX */

bool ssh_path_absolute(const char *path) { return path[0] == '/'; }

bool ssh_path_separator(char c) { return c == '/'; }

ssh_file ssh_file_open_read(const char *path, uint64_t *size, int *error)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        *error = errno;
        return -1;
    }
    struct stat info;
    if (fstat(fd, &info) < 0) {
        *error = errno;
        close(fd);
        return -1;
    }
    *size = (uint64_t)info.st_size;
    return fd;
}

ssh_file ssh_file_create(const char *path, int *error)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    if (fd < 0)
        *error = errno;
    return fd;
}

ptrdiff_t ssh_file_read(ssh_file file, void *buffer, size_t length, int *error)
{
    for (;;) {
        ssize_t n = read(file, buffer, length);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            *error = errno;
        return n;
    }
}

ptrdiff_t ssh_file_write(ssh_file file, const void *buffer, size_t length, int *error)
{
    for (;;) {
        ssize_t n = write(file, buffer, length);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            *error = errno;
        return n;
    }
}

int ssh_file_sync(ssh_file file, int *error)
{
    if (fsync(file) < 0) {
        *error = errno;
        return -1;
    }
    return 0;
}

int ssh_file_close(ssh_file file, int *error)
{
    if (close(file) < 0) {
        *error = errno;
        return -1;
    }
    return 0;
}

int ssh_file_replace(const char *from, const char *to, int *error)
{
    if (rename(from, to) < 0) {
        *error = errno;
        return -1;
    }
    return 0;
}

void ssh_file_remove(const char *path) { unlink(path); }

#endif
