/* The console on Windows (console.rs `attach`): a release host is a
 * windowed program, so starting an application opens no console; its
 * commands still print, on the console of the terminal it was started
 * from. Nothing elsewhere. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "console.h"

#ifdef _WIN32
/* Points a standard stream at the console unless it is redirected. */
static void connect_stream(DWORD stream, const wchar_t *device) {
    HANDLE current = GetStdHandle(stream);
    if (current && current != INVALID_HANDLE_VALUE) return;
    HANDLE handle = CreateFileW(device, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                OPEN_EXISTING, 0, NULL);
    if (handle != INVALID_HANDLE_VALUE) SetStdHandle(stream, handle);
}
#endif

void pam_console_attach(void) {
#ifdef _WIN32
    /* No terminal behind the process, or it already has a console. */
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
    connect_stream(STD_OUTPUT_HANDLE, L"CONOUT$");
    connect_stream(STD_ERROR_HANDLE, L"CONOUT$");
    connect_stream(STD_INPUT_HANDLE, L"CONIN$");
#endif
}
