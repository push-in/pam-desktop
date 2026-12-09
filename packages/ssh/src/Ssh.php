<?php

declare(strict_types=1);

namespace Pam\DesktopSsh;

use Closure;
use Pam\Desktop\Component;

/**
 * SSH sessions in the host. Connecting, encryption and transfers run on the
 * host's `pam-ssh` threads; PHP only hears results and events.
 *
 * ```php
 * $session = Ssh::connect(
 *     SshOptions::password('server.example', 'deploy', $password, expectedFingerprint: $saved, requireKnownHostKey: true),
 *     function (SshSession $session): void { $this->fingerprint = $session->fingerprint(); },
 *     function (SshException $error): void {
 *         // HostKeyUnknown: nothing saved yet, nothing sent; ask the user to confirm $error->fingerprint
 *         $this->error = $error->getMessage();
 *     },
 *     owner: $this,
 * );
 * ```
 */
final class Ssh
{
    private function __construct()
    {
    }

    /**
     * @param Closure(SshSession): void $connected
     * @param Closure(SshException): void $failed HostKeyUnknown, HostKeyMismatch, AuthFailed or SshException.
     * @param Component|null $owner The session is disconnected when the component unmounts.
     */
    public static function connect(SshOptions $options, Closure $connected, Closure $failed, ?Component $owner = null): SshSession
    {
        $session = SshSession::pending();
        $owner?->__pamOwn($session);
        $unconfirmed = $options->requireKnownHostKey && ($options->expectedFingerprint ?? '') === '';
        if (!$unconfirmed) {
            self::open($session, $options, $connected, $failed, false);

            return $session;
        }
        // A host older than requireKnownHostKey would ignore it and send the
        // credential to an unconfirmed server. Ask first, with no network I/O:
        // such a host has no `features` method either.
        Native::call('features', [], static function (array $values) use ($session, $options, $connected, $failed): void {
            if ($session->disposed()) {
                return;
            }
            if (!Native::bool($values, 'requireKnownHostKey')) {
                $session->dispose();
                $failed(self::unsupported());

                return;
            }
            self::open($session, $options, $connected, $failed, true);
        }, static function (SshException $error) use ($session, $failed): void {
            if ($session->disposed()) {
                return;
            }
            $session->dispose();
            $failed(str_contains($error->getMessage(), 'unknown method') ? self::unsupported() : $error);
        });

        return $session;
    }

    private static function unsupported(): SshException
    {
        return new SshException('ssh: this PAM Desktop host does not support requireKnownHostKey; update PAM Desktop (nothing was sent to the server)');
    }

    /**
     * @param Closure(SshSession): void $connected
     * @param Closure(SshException): void $failed
     */
    private static function open(SshSession $session, SshOptions $options, Closure $connected, Closure $failed, bool $unconfirmed): void
    {
        Native::call('connect', $options->payload(), static function (array $values) use ($session, $connected, $failed, $unconfirmed): void {
            $id = Native::string($values, 'id');
            if ($id === '') {
                $failed(new SshException('ssh: invalid session handle'));

                return;
            }
            if ($unconfirmed && !$session->disposed()) {
                // The host reported requireKnownHostKey and logged in anyway
                // without a confirmed key, so it did not honour the option: the
                // credential has gone. End the session instead of using it.
                $session->dispose();
                $session->opened($id, '', '');
                $failed(new SshException('ssh: the PAM Desktop host logged in without a confirmed host key despite requireKnownHostKey; the credential was sent'));

                return;
            }
            if (!$session->opened($id, Native::string($values, 'fingerprint'), Native::string($values, 'algorithm'))) {
                return;
            }
            $connected($session);
        }, static function (SshException $error) use ($session, $failed): void {
            if ($session->disposed()) {
                return;
            }
            $session->dispose();
            $failed($error);
        });
    }
}
