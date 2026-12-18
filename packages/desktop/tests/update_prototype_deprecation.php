<?php

declare(strict_types=1);

/*
 * Pam\Desktop\Update\ is a PHP bundle-update prototype that nothing in PAM
 * Desktop calls; application updates belong to the host's native updater,
 * driven by Pam\Desktop\Updates (docs/updates.md). The prototype has no
 * rollback protection and no channel binding, so its three entry points are
 * marked @internal and @deprecated, pointing at the native updater, and the
 * gaps are recorded below as they are today.
 *
 * Standalone: `pam packages/desktop/tests/update_prototype_deprecation.php`.
 */

use Pam\Desktop\Protocol;
use Pam\Desktop\Update\SignedUpdateManifest;
use Pam\Desktop\Update\UpdateChannel;
use Pam\Desktop\Update\UpdateDecisionStatus;
use Pam\Desktop\Update\UpdateSlotManager;
use Pam\Desktop\Update\UpdateVerifier;

if (!isset($assert)) {
    spl_autoload_register(static function (string $class): void {
        $prefix = 'Pam\\Desktop\\';
        if (str_starts_with($class, $prefix)) {
            $path = __DIR__.'/../src/'.str_replace('\\', '/', substr($class, strlen($prefix))).'.php';
            if (is_file($path)) {
                require $path;
            }
        }
    });
    $assert = static function (bool $condition, string $message): void {
        if (!$condition) {
            throw new RuntimeException($message);
        }
    };
}

foreach ([SignedUpdateManifest::class, UpdateVerifier::class, UpdateSlotManager::class] as $prototypeClass) {
    $prototypeDoc = (string) (new ReflectionClass($prototypeClass))->getDocComment();
    $assert(
        preg_match('/^\s*\*\s*@internal\s*$/m', $prototypeDoc) === 1
            && preg_match('/^\s*\*\s*@deprecated\b.*\{@see \\\\Pam\\\\Desktop\\\\Updates\}/m', $prototypeDoc) === 1,
        $prototypeClass.' must be marked @internal and @deprecated in favour of Pam\Desktop\Updates.',
    );
}
$assert(
    class_exists(\Pam\Desktop\Updates::class),
    'The deprecation notices must point at a class that exists.',
);

/*
 * Today's behaviour, from the security report (push-in/pam-team#624). When the
 * anti-rollback of push-in/pam-team#225 is ported (sequence, expiry, expected
 * channel), these two expectations flip to a refusal.
 */
$prototypeKeyPair = sodium_crypto_sign_keypair();
$prototypeSecretKey = sodium_crypto_sign_secretkey($prototypeKeyPair);
$prototypePublicKey = base64_encode(sodium_crypto_sign_publickey($prototypeKeyPair));
$prototypeSigned = static function (string $build, UpdateChannel $channel) use ($prototypeSecretKey): array {
    $manifest = new SignedUpdateManifest(
        buildIdentifier: $build,
        bundleSha256: hash('sha256', 'bundle '.$build),
        abiVersion: Protocol::ABI_VERSION,
        protocolVersion: Protocol::VERSION,
        channel: $channel,
        rolloutBasisPoints: 10_000,
        capabilities: [],
    );
    $json = $manifest->canonicalJson();

    return [$json, base64_encode(sodium_crypto_sign_detached($json, $prototypeSecretKey))];
};
$olderBuild = str_repeat('1', 64);
$newerBuild = str_repeat('2', 64);

[$olderJson, $olderSignature] = $prototypeSigned($olderBuild, UpdateChannel::Stable);
$assert(
    UpdateVerifier::evaluate($olderJson, $olderSignature, $prototypePublicKey, $newerBuild, 0)->status
        === UpdateDecisionStatus::Approved,
    'Known gap (#624): the prototype approves replaying an older signed manifest on a newer build.',
);

[$nightlyJson, $nightlySignature] = $prototypeSigned($newerBuild, UpdateChannel::Nightly);
$assert(
    UpdateVerifier::evaluate($nightlyJson, $nightlySignature, $prototypePublicKey, $olderBuild, 0)->status
        === UpdateDecisionStatus::Approved,
    'Known gap (#624): the prototype cannot be told the expected channel and approves any channel.',
);
sodium_memzero($prototypeSecretKey);
