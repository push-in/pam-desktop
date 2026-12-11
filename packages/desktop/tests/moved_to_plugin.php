<?php

declare(strict_types=1);

use Pam\Desktop\Plugin\MovedToPlugin;
use Pam\Desktop\Plugin\PluginException;

// Phone-only capabilities are not part of the desktop core. No package
// provides them on Packagist, so the message names none (card #591): it says
// the capability is not in PAM Desktop and which class would provide it.
$movedMessage = static function (string $legacy): string {
    try {
        class_exists($legacy);
    } catch (PluginException $error) {
        return $error->getMessage();
    }

    return '';
};
foreach ([
    'Pam\\Desktop\\System\\Location' => 'Pam\\Desktop\\Location\\Location',
    'Pam\\Desktop\\LocationPosition' => 'Pam\\Desktop\\Location\\LocationPosition',
    'Pam\\Desktop\\System\\Contacts' => 'Pam\\Desktop\\Contacts\\Contacts',
    'Pam\\Desktop\\System\\Sms' => 'Pam\\Desktop\\Contacts\\Sms',
    'Pam\\Desktop\\System\\Sensors' => 'Pam\\Desktop\\Sensors\\Sensors',
    'Pam\\Desktop\\SensorType' => 'Pam\\Desktop\\Sensors\\SensorType',
    'Pam\\Desktop\\System\\AudioRecorder' => 'Pam\\Desktop\\Audio\\AudioRecorder',
    'Pam\\Desktop\\System\\ImageEditor' => 'Pam\\Desktop\\MediaEditor\\ImageEditor',
    'Pam\\Desktop\\ImageCropRatio' => 'Pam\\Desktop\\MediaEditor\\ImageCropRatio',
] as $legacy => $target) {
    $assert(
        $movedMessage($legacy) === $legacy.' is not part of PAM Desktop: it is a mobile capability that PAM Desktop does not provide, and nothing defines '.$target.'.',
        "{$legacy} must say that PAM Desktop does not provide it, without a package name: ".$movedMessage($legacy),
    );
}

foreach ([
    'Pam\\Desktop\\UI\\DrawerLayoutAndroid',
    'Pam\\Desktop\\Navigation\\DrawerNavigator',
    'Pam\\Desktop\\Navigation\\DrawerRouter',
    'Pam\\Desktop\\Navigation\\NavigationDrawerItem',
    'Pam\\Desktop\\Navigation\\DrawerType',
    'Pam\\Desktop\\Navigation\\DrawerPosition',
    'Pam\\Desktop\\Navigation\\DrawerBackBehavior',
    'Pam\\Desktop\\Navigation\\DrawerKeyboardDismissMode',
    'Pam\\Desktop\\Navigation\\DrawerStatusBarAnimation',
    'Pam\\Desktop\\Routing\\DrawerRegistrar',
    'Pam\\Desktop\\System\\Notifications',
    'Pam\\Desktop\\System\\MediaLibrary',
    'Pam\\Desktop\\System\\IncomingShares',
    'Pam\\Desktop\\System\\Biometrics',
    'Pam\\Desktop\\BiometricError',
    'Pam\\Desktop\\BiometricKind',
] as $legacy) {
    if ($testPluginRoots !== []) continue;
    $message = $movedMessage($legacy);
    $assert(
        str_contains($message, $legacy.' is not part of PAM Desktop: it is a mobile capability') && !str_contains($message, 'pushinbr/'),
        "{$legacy} must fail without naming a package: {$message}",
    );
}

// Pam\Desktop\Auth\ is packages/auth (OAuth, PKCE, tokens), which ships inside
// pushinbr/pam-desktop. Its classes load through the root autoload and never
// go through MovedToPlugin; the biometric names that point into that namespace
// target classes it does not have, so they fail like the other phone names.
$repository = dirname(__DIR__, 3);
$rootAutoload = json_decode((string) file_get_contents($repository.'/composer.json'), true, flags: JSON_THROW_ON_ERROR)['autoload']['psr-4'];
$authDirectory = $repository.'/'.rtrim($rootAutoload['Pam\\Desktop\\Auth\\'], '/');
$authAutoloader = static function (string $class) use ($authDirectory): void {
    $prefix = 'Pam\\Desktop\\Auth\\';
    if (str_starts_with($class, $prefix) && is_file($path = $authDirectory.'/'.str_replace('\\', '/', substr($class, strlen($prefix))).'.php')) {
        require $path;
    }
};
spl_autoload_register($authAutoloader, prepend: true);
$authClasses = array_map(
    static fn (string $file): string => 'Pam\\Desktop\\Auth\\'.basename($file, '.php'),
    glob($authDirectory.'/*.php') ?: [],
);
$assert(in_array('Pam\\Desktop\\Auth\\OAuthClient', $authClasses, true), 'packages/auth/src must hold the Pam\\Desktop\\Auth classes.');
foreach ($authClasses as $class) {
    $loaded = false;
    try {
        $loaded = class_exists($class) || interface_exists($class) || enum_exists($class);
    } catch (PluginException $error) {
        $assert(false, "{$class} ships in packages/auth and must not go through MovedToPlugin: ".$error->getMessage());
    }
    $assert($loaded && !isset(MovedToPlugin::aliased()[$class]), "{$class} must load from packages/auth through the root autoload.");
}
$assert(
    str_contains($movedMessage('Pam\\Desktop\\BiometricKind'), 'nothing defines Pam\\Desktop\\Auth\\BiometricKind.'),
    'Biometrics are not in packages/auth: their old names must still fail.',
);
spl_autoload_unregister($authAutoloader);

// With the plugin installed the old name is the plugin class itself.
eval('namespace Pam\\Desktop\\MovedFixture; enum Ratio: int { case Square = 1; }');
MovedToPlugin::alias('Pam\\Desktop\\LegacyRatio', 'Pam\\Desktop\\MovedFixture\\Ratio', 'pushinbr/pam-desktop-fixture');
$assert(
    \Pam\Desktop\LegacyRatio::Square === \Pam\Desktop\MovedFixture\Ratio::Square
        && MovedToPlugin::aliased()['Pam\\Desktop\\LegacyRatio'] === 'pushinbr/pam-desktop-fixture',
    'A moved class must alias the plugin class so instanceof and enum cases keep working.',
);

// An alias that names a package (only for one published on Packagist) says
// to install it.
$missing = '';
try {
    MovedToPlugin::alias('Pam\\Desktop\\LegacyMissing', 'Pam\\Desktop\\MovedFixture\\Missing', 'pushinbr/pam-desktop-fixture');
} catch (PluginException $error) {
    $missing = $error->getMessage();
}
$assert(
    $missing === 'Pam\\Desktop\\LegacyMissing is not part of PAM Desktop: it belongs to the optional package pushinbr/pam-desktop-fixture (Pam\\Desktop\\MovedFixture\\Missing), which is not installed.',
    'An alias with a package must name it when its class is missing: '.$missing,
);

echo "MOVED_TO_PLUGIN_OK aliases=".count(MovedToPlugin::aliased())."\n";
