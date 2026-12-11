<?php

declare(strict_types=1);

namespace Pam\Desktop\Plugin;

use function class_alias;
use function class_exists;
use function enum_exists;
use function interface_exists;
use function sprintf;

/**
 * Forwards a class name of the shared SDK to the class that implements it
 * outside the desktop core.
 *
 * Capabilities that only exist on phones (location, contacts, sensors,
 * biometrics…) are not part of the desktop core. Their class names stay
 * known so shared code fails with a clear message: when something defines
 * the target class the name is an alias of it (same class, so `instanceof`,
 * enum cases and type hints keep working); otherwise autoloading the name
 * throws a `PluginException`. That message names a package only when the
 * alias names one, which it must do only for a package published on
 * Packagist.
 */
final class MovedToPlugin
{
    /** @var array<string, string|null> legacy class => package named by the alias */
    private static array $aliased = [];

    private function __construct()
    {
    }

    public static function alias(string $legacy, string $target, ?string $package = null): void
    {
        if (!class_exists($target) && !interface_exists($target) && !enum_exists($target)) {
            throw new PluginException($package === null
                ? sprintf(
                    '%s is not part of PAM Desktop: it is a mobile capability that PAM Desktop does not provide, and nothing defines %s.',
                    $legacy,
                    $target,
                )
                : sprintf(
                    '%s is not part of PAM Desktop: it belongs to the optional package %s (%s), which is not installed.',
                    $legacy,
                    $package,
                    $target,
                ));
        }
        if (!isset(self::$aliased[$legacy])) {
            class_alias($target, $legacy);
            self::$aliased[$legacy] = $package;
        }
    }

    /** @return array<string, string|null> legacy class => package named by the alias (null when none), for doctor/audit output. */
    public static function aliased(): array
    {
        return self::$aliased;
    }
}
