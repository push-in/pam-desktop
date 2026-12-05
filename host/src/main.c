/* pam-desktop: the native host. Until a platform backend is linked in,
 * backend_standin.c (an archive member, so a real backend object replaces
 * it) answers `pam_backend_run` so every other command works and links. */
#include <signal.h>
#include <stdio.h>

#include "console.h"
#include "host.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <fcntl.h>
#include <io.h>
#include <stdlib.h>

/* The arguments as UTF-8 (std::env::args on Windows reads the UTF-16
 * command line, not the ANSI code page's argv). */
static char **utf8_arguments(int *argc, char **fallback) {
    int count = 0;
    LPWSTR *wide = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!wide) return fallback;
    char **result = calloc((size_t)count + 1, sizeof *result);
    for (int index = 0; result && index < count; index++) {
        int size = WideCharToMultiByte(CP_UTF8, 0, wide[index], -1, NULL, 0, NULL, NULL);
        result[index] = malloc(size > 0 ? (size_t)size : 1);
        if (!result[index]) return fallback;
        if (size > 0) WideCharToMultiByte(CP_UTF8, 0, wide[index], -1, result[index], size, NULL, NULL);
        else result[index][0] = 0;
    }
    LocalFree(wide);
    if (!result) return fallback;
    *argc = count;
    return result;
}
#endif


int main(int argc, char **argv) {
    pam_console_attach();
#ifdef SIGPIPE
    signal(SIGPIPE, SIG_IGN); /* as the Rust runtime does before main */
#endif
#ifdef _WIN32
    argv = utf8_arguments(&argc, argv);
    /* Rust writes "\n" as is: no text-mode CRLF translation. */
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    return pam_host_main(argc, argv);
}
