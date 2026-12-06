/* PAM Desktop host: the console on Windows (port of console.rs). */
#ifndef PAM_HOST_CONSOLE_H
#define PAM_HOST_CONSOLE_H

/* Connects the standard streams to the console of the parent process, when
 * there is one and they are not already redirected. Windows only. */
void pam_console_attach(void);

#endif
