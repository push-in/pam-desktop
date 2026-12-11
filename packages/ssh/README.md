# PAM Desktop SSH

SSH sessions for PAM Desktop applications: remote commands, SFTP with uploads and downloads, local port forwarding and interactive shells. Connections, encryption and transfers run in the host (libssh2 and Mbed TLS, vendored, no OpenSSL) on threads that exist only while a session is open; PHP hears results and events and never polls.

It ships inside `pushinbr/pam-desktop` (namespace `Pam\DesktopSsh`): nothing else to require.

```php
use Pam\DesktopSsh\{ExecResult, HostKeyMismatch, HostKeyUnknown, Shell, SftpListing, Ssh, SshException, SshOptions, SshSession};

$this->session = Ssh::connect(
    SshOptions::password('server.example', 'deploy', $password, expectedFingerprint: $this->savedFingerprint, requireKnownHostKey: true),
    function (SshSession $session): void {
        $session->exec('uptime', function (ExecResult $result): void {
            $this->uptime = trim($result->stdout);
        });

        $session->sftp()->list('~', function (SftpListing $listing): void {
            $this->files = $listing->entries;
        });

        $session->shell(function (Shell $shell): void {
            $shell->onData(fn (string $bytes) => $this->terminal .= $bytes)
                ->onExit(fn (?int $status) => $this->shellOpen = false);
            $shell->write("ls -la\n");
        }, cols: 120, rows: 40);
    },
    function (SshException $error): void {
        $this->error = match (true) {
            // Nothing was sent: ask the user to confirm the key (see Host keys).
            $error instanceof HostKeyUnknown => 'Is this the server\'s key? '.$error->fingerprint,
            $error instanceof HostKeyMismatch => 'The server key changed to '.$error->fingerprint,
            default => $error->getMessage(),
        };
    },
    owner: $this,
);
```

## Host keys

`connect` checks the server's host key before it sends the password or the key:

1. Connect with `requireKnownHostKey: true` and the fingerprint the user confirmed earlier, if any.
2. The first time there is none, and `$failed` receives `HostKeyUnknown` with the server's fingerprint (SHA-256, unpadded base64, without `SHA256:`). The connection stopped after the key exchange: the server got no credential.
3. Show it to the user, who compares it with the server's own: `ssh-keygen -lf` on the server's public host key of the same type (`/etc/ssh/ssh_host_ed25519_key.pub` for `ssh-ed25519`, `ssh_host_ecdsa_key.pub`, `ssh_host_rsa_key.pub`) prints `SHA256:` and the same text.
4. Once the user has confirmed it, store it and connect again with it as `expectedFingerprint`. From then on, another key fails with `HostKeyMismatch` (the key was rotated, or someone is in the middle), again before anything is sent.

`requireKnownHostKey` needs a PAM Desktop host that has it (2.4.3 and later). `Ssh::connect` asks the host first, without touching the network: an older host fails with `SshException` ("does not support requireKnownHostKey; update PAM Desktop (nothing was sent to the server)") instead of logging in.

Without `requireKnownHostKey` and without `expectedFingerprint`, any key is accepted and the session reports it (`$session->fingerprint()`). That was the only way before `requireKnownHostKey`, and it is still the default in 2.x. It sends the password or the key to a server nobody has confirmed, so whoever is on the network path at that moment receives it. Use it only on a network you trust.

## API

| Call | Meaning |
| --- | --- |
| `Ssh::connect($options, $connected, $failed, $owner)` | Connects and authenticates. With an `$owner` component the session is disconnected when it unmounts. `$failed` receives `HostKeyUnknown` or `HostKeyMismatch` (both with `->fingerprint`, and nothing was sent), `AuthFailed` or `SshException`. |
| `SshOptions` | `host`, `username`, `port`, `password`, `privateKey` (OpenSSH or PEM text), `passphrase`, `expectedFingerprint`, `timeoutMs`, `keepaliveSeconds`, `requireKnownHostKey` (`false`; see [Host keys](#host-keys)). `SshOptions::password()` and `SshOptions::key()` for the usual cases. Secrets are hidden from `var_dump()`. |
| `$session->fingerprint()`, `algorithm()` | The server's host key: SHA-256 in unpadded base64 without `SHA256:`, and its algorithm. |
| `$session->exec($command, $done, $failed, $timeoutMs, $maxBytes)` | `ExecResult`: `exitCode`, `stdout`, `stderr` (raw bytes), `truncated`. |
| `$session->sftp()` | `SftpClient`: `list`, `stat`, `mkdir`, `rename`, `remove` (optionally recursive), `read` (the start of a file, up to 960 KiB), `write`, `realpath` (`~` is the login directory), `upload` and `download` returning a `Transfer` (progress at most ten times a second, `cancel()`). |
| `$session->forward($bindPort, $remoteHost, $remotePort, $opened)` | `ssh -L`: a `PortForward` with `port()` (0 picks a free one), connection counts and `stop()`. Loopback only unless `allowNonLoopback: true`. |
| `$session->shell($opened, $failed, $cols, $rows, $term)` | `Shell`: `onData`, `onExit`, `write`, `resize`, `close`, and `channel()`, the id a native terminal element binds to. |
| `$session->onEvent($listener)`, `onClose($listener)` | Every raw `SshEvent`; the end of a session that the server closed or that failed (a failure without `onClose` is thrown). |
| `$session->disconnect()`, `dispose()` | Ends the session, its shells, transfers and forwards. |

Every method with a `$failed` closure throws the `SshException` from its callback when the closure is omitted. Failure messages are short codes (`auth-failed`, `connect-failed: refused`, `exec-timeout`, `sftp: no-such-file`, `cancelled`…) and never contain the host, the user, a secret or a path.

## Terminal output

When a native terminal element is attached to `Shell::channel()` (through the host's terminal hub), the output goes straight to it and `onData()` is no longer called; keystrokes can be sent by the element as well. Without one, output arrives in `onData()` as raw bytes, in order, coalesced into chunks of at most 64 KiB. A UTF-8 character or an escape sequence may be split between two chunks.

## Limits

16 sessions; per session 8 commands at once, 8 shells, 16 forwards and 4 transfers. Commands, writes and reads are bounded by the 1 MiB module message (960 KiB of bytes); listings by 5000 entries. Methods, events and limits in full: [SSH](../../docs/ssh.md).

Validation: `php packages/ssh/tests/run.php` from the framework repository, and the host's SSH module tests (`make -C host/modules/ssh test`), including tests against OpenSSH (see the docs).
