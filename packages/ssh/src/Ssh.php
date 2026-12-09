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
        Native::call('connect', $options->payload(), static function (array $values) use ($session, $connected, $failed, $unconfirmed): void {
            $id = Native::string($values, 'id');
            if ($id === '') {
                $failed(new SshException('ssh: invalid session handle'));

                return;
            }
            if ($unconfirmed && !$session->disposed()) {
                // A host older than requireKnownHostKey ignores it and logs in:
                // end that session and say so instead of using it.
                $session->dispose();
                $session->opened($id, '', '');
                $failed(new SshException('ssh: this PAM Desktop host does not support requireKnownHostKey; update PAM Desktop'));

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

        return $session;
    }
}
