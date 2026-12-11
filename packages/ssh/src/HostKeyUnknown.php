<?php

declare(strict_types=1);

namespace Pam\DesktopSsh;

use Throwable;

/**
 * With `requireKnownHostKey` and no `expectedFingerprint`, the host stopped
 * after the key exchange: no credential was sent. Show `$fingerprint` to the
 * user, who compares it with the server's own (`ssh-keygen -lf` on the
 * server's public host key of that type, such as
 * `/etc/ssh/ssh_host_ed25519_key.pub`); once confirmed, connect again with it
 * as `expectedFingerprint` and store it.
 */
final class HostKeyUnknown extends SshException
{
    /** @param string $fingerprint SHA-256 of the presented key, base64 without padding or prefix. */
    public function __construct(public readonly string $fingerprint, ?Throwable $previous = null)
    {
        parent::__construct('host-key-unknown:'.$fingerprint, $previous);
    }
}
