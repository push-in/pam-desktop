# SSH

The `ssh` module keeps SSH sessions in the host: commands, SFTP, local port forwarding and interactive shells. The PHP API (namespace `Pam\DesktopSsh`, [README](../packages/ssh/README.md)) ships inside `pushinbr/pam-desktop`: nothing else to require. This page describes the module itself, for people who call it directly or build a native terminal on top of it.

It is built on [libssh2](https://libssh2.org/) and [Mbed TLS](https://www.trustedfirmware.org/projects/mbed-tls/), with Monocypher for Ed25519, Curve25519 and Argon2, all vendored in `host/modules/ssh/vendor`, so no OpenSSL is needed on any system. It is always built into the host (`host/modules/ssh`).

It is a C port of the module the Rust host had, with the same requests, replies, events, limits and failure messages. The few differences a user can notice (opens on one session run one at a time, smaller SFTP requests, no scrypt-encrypted PKCS#8 keys, and a few more) are listed in [the module's README](../host/modules/ssh/README.md#where-it-differs-from-the-rust-module).

## Threads and idle

Each session runs on its own `pam-ssh` thread, which `connect` starts (name resolution runs on a short-lived helper thread) and which ends with the session, so an application with no session open has no SSH thread. A module call is validated on the UI thread and answered from the session's thread.

## Methods

Every payload is a WireMap. Byte values (`bytes`, `stdout`, `stderr`) use the opaque bytes tag (5); PHP sends them with `Pam\Desktop\Modules\WireBytes` and receives them as plain strings. A failure is a short message, never a host, user, secret, command, path or the server's own text.

| Method | Payload | Reply |
| --- | --- | --- |
| `connect` | `host`, `port` (22), `username`, `password`?, `privateKey`? (OpenSSH, PEM or PuTTY text), `passphrase`?, `expectedFingerprint`?, `requireKnownHostKey` (false), `timeoutMs` (15000; 1000–120000), `keepaliveSeconds` (30; 0 off, max 3600) | `id`, `fingerprint`, `algorithm` |
| `features` | empty | `requireKnownHostKey` (true). No network I/O; a host older than the option fails it with `ssh: unknown method` |
| `disconnect` | `id` | empty |
| `next` | `id` | one event (below) |
| `exec` | `id`, `command` (≤ 64 KiB), `timeoutMs` (30000; 100–600000), `maxBytes` (983040; stdout and stderr together) | `exitCode` (-1 when the server sent none), `stdout`, `stderr`, `truncated` |
| `sftpList` | `id`, `path` | `entries` (JSON list), `count`, `truncated` |
| `sftpStat` | `id`, `path`, `noFollow`? | `name`, `kind`, `size`?, `mtime`?, `permissions`?, `uid`?, `gid`? |
| `sftpMkdir` | `id`, `path`, `mode`? | empty |
| `sftpRename` | `id`, `from`, `to` | empty |
| `sftpRemove` | `id`, `path`, `recursive`? | empty |
| `sftpRead` | `id`, `path`, `maxBytes` (983040 at most) | `bytes`, `size`, `truncated` |
| `sftpWrite` | `id`, `path`, `bytes` (≤ 983040), `mode`? | `bytes` (count written) |
| `sftpRealpath` | `id`, `path` | `path` |
| `sftpUpload` | `id`, `localPath` (absolute), `remotePath`, `mode`? | `transfer` |
| `sftpDownload` | `id`, `remotePath`, `localPath` (absolute) | `transfer` |
| `sftpCancel` | `transfer` | empty |
| `forwardLocal` | `id`, `bindHost` (`127.0.0.1`), `bindPort` (0 picks one), `remoteHost`, `remotePort`, `allowNonLoopback`? | `forward`, `port` |
| `forwardStop` | `forward` | empty |
| `shellOpen` | `id`, `cols` (80), `rows` (24), `term` (`xterm-256color`) | `channel` |
| `shellWrite` | `channel`, `bytes` (≤ 64 KiB) | empty |
| `shellResize` | `channel`, `cols`, `rows` (1–1000) | empty |
| `shellClose` | `channel` | empty |

- **Host keys.** `fingerprint` is the SHA-256 of the server's key in unpadded base64, without `SHA256:` (what `ssh-keygen -lf` prints after it). The key is checked after the key exchange and before any authentication request:
  - With `expectedFingerprint` (the prefix and padding are accepted), another key fails with `host-key-mismatch:<new fingerprint>`.
  - With `requireKnownHostKey` and no `expectedFingerprint`, the connection fails with `host-key-unknown:<fingerprint>` and the server gets no credential. The application shows the fingerprint, the user compares it with the server's (`ssh-keygen -lf` on its public host key of that type, such as `/etc/ssh/ssh_host_ed25519_key.pub`), and once confirmed the application stores it and connects with it as `expectedFingerprint`.
  - A host older than `requireKnownHostKey` ignores it and authenticates. Callers that use the option ask `features` first, as `Ssh::connect` does; a direct `connect` to such a host sends the credential.
  - `expectedFingerprint` must be text: any other type fails with `ssh: expectedFingerprint is invalid`. Empty text counts as absent.
  - With neither, any key is accepted and returned. That was the only way before `requireKnownHostKey` and is still the default in 2.x, but the password or the key goes to a server nobody has confirmed: whoever is on the network path at that moment receives it.
  - `requireKnownHostKey` must be a boolean (an integer counts as `!= 0`); any other value fails with `ssh: requireKnownHostKey must be true or false`.
- **Authentication.** A key is tried first, then the password, then keyboard-interactive answered with the password. Failures start with `auth-failed`; a key that cannot be read is `invalid-key: …`. Connection failures are `connect-failed: refused|timeout|host not found|unreachable`, `handshake-failed`, `timeout`.
- **Paths.** A remote path starting with `~` is relative to the login directory. `sftpList` skips `.` and `..` and stops at 5000 entries or 900 KiB of JSON; each entry has `name`, `kind` (`file`, `dir`, `link`, `other`), `size`, `mtime`, `permissions` (octal text such as `0644`), `owner`, `group`, `uid`, `gid` (null when the server sent none; owner and group come from the long name on SFTP version 3 servers). `sftpRemove` with `recursive` deletes a tree without following links (at most 100,000 entries, 64 levels). SFTP failures are `sftp: no-such-file`, `sftp: permission-denied`, `sftp: failure`, `sftp: timeout`, `sftp: connection lost`….
- **Transfers.** Up to 16 requests of 32 KiB are in flight. A download is written to `<localPath>.part` and renamed when complete; a failed or cancelled one removes it.
- **Forwards** listen only on a loopback address (`127.0.0.1`, `::1`, `localhost`) unless `allowNonLoopback` is set.

Limits: 16 sessions open or connecting (a session frees its place when `disconnect` returns, while it still says goodbye to the server for at most two seconds; up to 16 closing sessions are kept on top of that, a connect past them is refused like the 17th), and per session 8 commands running, 8 shells, 16 forwards, 4 transfers; 64 connections per forward. The SFTP subsystem is opened at the first SFTP call and reused by every later one.

## Events

`next` answers one event per call. Only one `next` may wait per session; it is parked in the host until an event arrives.

| `kind` | Event | Keys |
| --- | --- | --- |
| 1 | Shell data | `channel`, `bytes` |
| 2 | Shell exit | `channel`, `exitCode` (-1 when unknown) |
| 3 | Transfer progress | `transfer`, `bytes`, `total` |
| 4 | Transfer done | `transfer`, `bytes` |
| 5 | Transfer failed | `transfer`, `message` (`cancelled` after `sftpCancel`) |
| 6 | Forward opened | `forward`, `port` |
| 7 | Forward failed | `forward`, `message` |
| 8 | Forward connections | `forward`, `connections`, `failures` |
| 9 | Session closed | |
| 10 | Session failed | `message` |

The queue holds at most 256 events and 512 KiB of shell output. Shell output is coalesced per channel into events of at most 64 KiB, and when PHP falls behind the shell's reader waits instead of growing the queue (the server then waits too). Progress (at most ten a second) and connection counts replace their previous queued value. Any other event that does not fit ends the session with `Session failed`: events are never dropped silently. After `Session closed` or `Session failed` the next `next` fails.

## Terminals without PHP

A shell's output does not have to pass through PHP. `core/include/pam_terminal_hub.h` (implemented in `core/src/terminal_hub.c`) holds the process-wide hub (`pam_terminal_hub_shared()`), a registry of terminal channels by id; the `channel` that `shellOpen` returns is that id. The render core can reach it, so a native terminal element can be built there:

```c
#include "pam_terminal_hub.h"

/* Called on a pam-ssh thread: post the bytes or the exit to the UI thread's inbox. */
static void on_event(void *context, const pam_terminal_event *event) { /* … */ }

pam_terminal_hub *hub = pam_terminal_hub_shared();
pam_terminal_subscription *subscription;
if (pam_terminal_hub_subscribe(hub, channel, on_event, context, &subscription) == PAM_TERMINAL_SUBSCRIBED) {
    size_t length;
    const uint8_t *backlog = pam_terminal_subscription_backlog(subscription, &length); /* at most 128 KiB */
    pam_terminal_hub_write(hub, channel, (const uint8_t *)"ls\r", 3);              /* keystrokes */
    pam_terminal_hub_resize(hub, channel, 120, 40);                                /* cells */
    pam_terminal_subscription_free(subscription); /* detaches; output goes to PHP again */
}
```

- One subscriber per channel; while it is attached, shell output is not sent to PHP's `next`.
- The callback runs on the producer's thread and never under a lock of the hub; it must not block.
- `write` and `resize` queue the request (256 waiting at most) and answer `false` when the channel is gone or the queue is full.
- The hub keeps the last 128 KiB of each channel, so a terminal that attaches late, or again after a hot reload of its screen, can repaint.

## The terminal element

`<Terminal>` (`Pam\Desktop\UI\Terminal`) shows a hub channel, normally the `channel()` of a shell, as an xterm-256color terminal drawn by the host. Output, keystrokes and resizes never pass through PHP.

```php
<Terminal :channel="$channel" fontSize="13" padding="6"
          :palette="['#282c34', '#e06c75', '#98c379', '#e5c07b', '#61afef', '#c678dd', '#56b6c2', '#abb2bf',
                     '#5c6370', '#f0828b', '#b5e08f', '#f2d08f', '#82c1f5', '#d99be8', '#7ccfd9', '#ffffff']"
          on:title="title = $event['title']" on:exit="closed($event['exitCode'])" on:resize="size = $event" on:bell="ring" />
```

```php
Terminal::make($shell->channel())
    ->font("'JetBrains Mono', monospace", 13)
    ->theme(background: '#1b1d23', foreground: '#d0d4dc', cursor: '#e8e8e8', selection: '#3e4a5e')
    ->scrollback(5000)
    ->onTitle(fn (string $title) => $this->title = $title)
    ->onResize(fn (int $cols, int $rows) => ...)
    ->onExit(fn (int $exitCode) => ...)
    ->onBell(fn () => ...)
    ->style(new Style(flexGrow: 1, padding: 6));
```

| Attribute | Default | Meaning |
| --- | --- | --- |
| `channel` | required | The hub channel (`Shell::channel()`). |
| `fontFamily`, `fontSize`, `lineHeight` | a monospace stack, 13, the font's | The cell is the advance of `M` × the line height (`lineHeight` ≤ 4 is a multiple, above it logical units). |
| `background`, `foreground`, `cursorColor`, `selectionColor` | a dark theme | `#rrggbb`, `#aarrggbb` or `0xAARRGGBB`. `backgroundColor` and `textColor` work too. |
| `palette` | One Dark-like | The 16 ANSI colours, a list (or a comma-separated string). |
| `scrollback` | 5000 | Lines kept above the screen, at most 100000. |
| `padding` | 0 | Space around the grid, in the terminal's background. |
| `on:resize` | | `$event` (and the argument of a bare `on:resize="method"`) is `['cols' => …, 'rows' => …]`. The remote end hears the size first. |
| `on:title` | | `['title' => …]`: OSC 0/2 from the remote end. |
| `on:exit` | | `['exitCode' => …]` (-1 without a status) when the channel ends. |
| `on:bell` | | BEL. |

- **Emulation** is the C terminal of the core: libvterm's parser with a port of [alacritty_terminal](https://crates.io/crates/alacritty_terminal)'s grid, scrollback and selection ([Terminal in the C core](terminal.md)): xterm escape sequences, the alternate screen, 256 colours and truecolor, bold, dim, italic, underline, inverse, strike, wide characters, bracketed paste, application cursor keys, OSC titles and colour queries. Mouse reporting is not forwarded yet (the pointer always selects), and OSC 52 clipboard access is refused.
- **Size.** The terminal fills its frame with whole cells and sends the grid size to the remote end (and `on:resize`) 80 ms after it last changed.
- **Keys** of the focused terminal are encoded like xterm: text, Enter, Backspace (Ctrl: `^H`), Tab and Shift+Tab, Escape, arrows, Home, End, Insert, Delete, PageUp, PageDown, F1–F12 (with xterm modifier parameters), Ctrl+letter and Ctrl+`[\]^_ @`, Alt as an Escape prefix. Shift+PageUp/PageDown scroll the scrollback. Typing returns to the bottom and drops the selection. Tab, arrows and Escape do not move focus while the terminal has it.
- **Accents and IME.** The focused terminal takes text from the system input method: dead keys and compose sequences (`ç`, `á`, `ã`, `ê` on a Brazilian layout) and IME text arrive composed, as UTF-8. Done on GTK (verified with `setxkbmap br`); AppKit and Win32 do not have the input method path yet and send plain keys only.
- **Page styles.** A terminal does not inherit the text colour or font of the elements around it; set `foreground`, `fontFamily` and so on on the tag.
- **Clipboard.** Ctrl+Shift+C and Ctrl+Shift+V (Command+C and Command+V on macOS) copy the selection and paste (bracketed when the remote end asked, and then without ESC and ^C characters, so the text cannot end the paste early; at most 1 MiB).
- **Pointer.** A click focuses; dragging selects cells, a double click a word, a triple click a line. The wheel scrolls the scrollback, or sends arrow keys to programs in the alternate screen (less, vim, htop).
- **Cost.** Output is parsed on the `pam-ssh` thread that receives it; the UI thread repaints at most once per 16 ms and only after a change (no blinking cursor), and nothing while the terminal is hidden. Painting is one rectangle per run of equal background, one text command per run of equal style on a row (each non-ASCII character alone at its cell), the selection and the cursor.

The example `examples/terminal` connects with `PAM_SSH_HOST`, `PAM_SSH_PORT`, `PAM_SSH_USER` and `PAM_SSH_PASSWORD` (or `PAM_SSH_KEY`), only to the server whose key `PAM_SSH_FINGERPRINT` gives, and shows the shell. Without that variable, or with another key, it sends nothing and shows the fingerprint the server presented.

## Testing

The unit tests need no network:

```bash
make -C host/modules/ssh test
```

`make test` at the root runs them too, with the module's adapter test in `host/`. The end-to-end test runs the same binary against a throwaway OpenSSH server in a container, with user keys in every supported format; the commands are in [the module's README](../host/modules/ssh/README.md#build-and-test).

The host key test needs only a key: `tests/sshd_local.sh` runs OpenSSH as the current user, without root or a container, and logs at `LogLevel DEBUG`. With `requireKnownHostKey` and no `expectedFingerprint`, or with another expected key, the test requires the failure with the fingerprint and no authentication request in the server's log (not even the `none` request); without the option, the log must show the authentication, so the check cannot pass on an empty log. CI runs it in the Linux job, also under ASan and UBSan.

It covers password and key authentication, a wrong password, a pinned and a mismatched host key, `exec` (exit code, both streams, the output cap, the timeout), every SFTP call, an upload and a download of 3 MiB with progress, a failed download, a local forward to the server's own sshd, and a shell read through `next` and then through the hub, with a resize checked by `stty size`.
