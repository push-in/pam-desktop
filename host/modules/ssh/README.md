# ssh module (C, libssh2 + mbedTLS + Monocypher)

The `ssh` module of the host in C: the port of the Rust host's ssh module
(removed with the Rust sources) with the same requests, replies, events,
limits and failure messages to PHP. It is always linked into
`pam-desktop`; `make test` at the repository root runs its unit tests.

- `src/`: the module. `ssh_platform.[ch]` holds what differs between POSIX and
  Windows (sockets, poll, the wake channel, local files).
- `vendor/`: libssh2 1.11.1, mbedTLS 3.6.8, Monocypher 4.0.2. The local patches
  are listed in `vendor/PATCHES`.
- `mbedtls-config/`: the module's Mbed TLS settings over the vendored
  default configuration (`MBEDTLS_USER_CONFIG_FILE`): thread safety, since
  every session runs on a thread of its own and libssh2 shares one random
  generator between them. Every unit that includes an Mbed TLS header is
  built with it (this Makefile and `SSH_CFLAGS` in `host/Makefile`), and has
  it as a prerequisite. The module checks the linked library at the first
  connection and refuses to connect without `MBEDTLS_THREADING_C`.
- `assumed/`: the interfaces taken from other stages (WireMap, module reply,
  terminal hub). `standin/` implements them for the tests.
- `tests/`:
  - `test_ssh.c`: the Rust unit tests and `tests.rs`, ported.
  - `sshd_container.sh`, `make_test_keys.py`: a throwaway OpenSSH server and
    user keys in every supported format.
  - `sshd_local.sh`: OpenSSH run as the current user (no root, no container,
    key authentication only), with its log, for the host key test.
  - `parity.py`, `ssh_parity_driver.c`: the same scenario run through C and
    the pinned Rust reference driver ([Parity](../../../docs/parity.md)).
  - `wine.sh`: the Windows build and its unit tests under Wine.

## Build and test

```
make BUILD=/tmp/b test                      # unit tests
make SAN=1 BUILD=/tmp/bs /tmp/bs/test_ssh   # ASan + UBSan + LSan
sh tests/sshd_container.sh start /tmp/sshd 22922 /tmp/b/argon2_helper
PAM_SSH_TEST_PORT=22922 PAM_SSH_TEST_PASSWORD=pam-test-pass \
  PAM_SSH_TEST_KEY=/tmp/sshd/keys/id_ed25519 PAM_SSH_TEST_KEYS=/tmp/sshd/keys /tmp/b/test_ssh
sh tests/sshd_container.sh stop /tmp/sshd
sh tests/wine.sh /tmp/bw                    # MinGW-w64 build + Wine, in Docker
```

The host key test (`requireKnownHostKey`) also runs without a container:

```
sh tests/sshd_local.sh start /tmp/sshd-local 22923 > /tmp/sshd-local.env
(set -a; . /tmp/sshd-local.env; /tmp/b/test_ssh require_known_host_key)
sh tests/sshd_local.sh stop /tmp/sshd-local
```

## Where it differs from the Rust module

These follow from libssh2 or mbedTLS. Each item gives what a user can notice.

| Difference | Effect for the user |
|---|---|
| libssh2 keeps one channel-open state and one SFTP-init state per session, so opens (shells, exec, SFTP, forwarded connections) run one at a time, in order. Rust opens them concurrently. | On one session, an open the server is slow to answer (a forwarded connection to a host that does not reply, for instance) delays a `shellOpen`, `exec` or the first SFTP call queued after it, until the server answers. Separate sessions are not affected. |
| libssh2 SFTP reads and writes carry at most 30000 bytes per request (russh-sftp sends larger ones). Requests are pipelined. | Throughput only: uploads and downloads may be somewhat slower on high-latency links. Results and events are the same. |
| mbedTLS has no scrypt, so PKCS#8 keys encrypted with scrypt are not supported. Rust's `pkcs8` crate supports them. | Such keys (`openssl pkcs8 -scrypt`, rare) fail with `invalid-key: wrong passphrase or unsupported format`. PBES2 with PBKDF2 (OpenSSL's default) works. |
| mbedTLS accepts some loose PKCS#8 encodings that `ssh-key` rejects. | A few malformed keys that Rust refuses are accepted. Valid keys behave the same. |
| The Argon2 memory of PuTTY v3 keys is capped at 1 GiB. | A `.ppk` that asks for more fails with `invalid-key: wrong passphrase or unsupported format` instead of allocating it. |
| One libssh2 SFTP call may be in progress per subsystem. A cancelled transfer finishes the call it has in flight before it ends. | The `TransferFailed "cancelled"` event can come one SFTP round trip later (at most the 30 s call timeout). |
| An SFTP call that hits the 30 s timeout (`sftp: timeout`) leaves libssh2's subsystem state unusable, so the subsystem is retired. | The next SFTP call opens a new subsystem. Transfers still running on the old one end with `sftp: timeout` or `sftp: connection lost`. |
| SFTP subsystem start: callers waiting for the same start share it and its 15 s timeout. A start that times out and later completes is kept for the next call. | Callers waiting at the same moment all get `sftp: subsystem timed out` together, where Rust would let the next one start afresh. Afterwards the module behaves the same. |
| When a session ends with work still running, the events of that work and `SessionClosed` / `SessionFailed` can come in a slightly different order. | Only the order of events in that last batch, never their content. |
| Windows: local paths longer than `MAX_PATH` are not given the `\\?\` prefix that Rust's std adds. | Transfers to or from a path of more than 260 characters fail with `local: not found` or `local: io error`. |

Matched, after this port was first written: name resolution counts against
`timeoutMs`; the keepalive cadence (`keepalive_max: 3`); at most 4
keyboard-interactive rounds; and the SFTP subsystem timeout starts after the
channel open.

## Integration notes

- Monocypher is vendored here for libssh2's Ed25519 and Curve25519 and for
  Argon2. If another stage also vendors it, keep a single copy at link time.
- Windows: the module calls `WSAStartup` when it is created and `WSACleanup`
  once its last session thread has ended. Each module instance does this, as
  does each DNS helper thread, and Winsock counts the calls.
