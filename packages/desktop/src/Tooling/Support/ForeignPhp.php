<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Support;

/**
 * `pam` starts this launcher through `pam-run`, which exports PHPRC and
 * PHP_INI_SCAN_DIR for PAM's own PHP, and every child inherits them. A PHP
 * from outside that installation (`PAM_DESKTOP_PHP=/usr/bin/php8.5`) would
 * then read PAM's php.ini and conf.d instead of its own and come up without
 * its shared extensions (tokenizer, intl, ...): the build probes 22 built-in
 * extensions and ships an application that fails at boot. Those variables
 * are dropped for it, and only when they point into the PAM installation, so
 * a PHPRC the user set for that PHP stays.
 */
final class ForeignPhp
{
    /** What `pam-run` exports for PAM's PHP configuration. */
    private const INI_VARIABLES = ['PHPRC', 'PHP_INI_SCAN_DIR'];

    /**
     * The variables to remove from the environment children inherit:
     * PAM's ini variables, when `PAM_DESKTOP_PHP` names a PHP outside the
     * installation `PAM_HOME` (`<root>/share/pam`) belongs to.
     *
     * @param array<string, string> $environment
     * @param string|null $realPhp `PAM_DESKTOP_PHP` with its links resolved, when it exists
     * @return list<string>
     */
    public static function pamIniVariables(array $environment, ?string $realPhp): array
    {
        $php = $environment['PAM_DESKTOP_PHP'] ?? '';
        $home = $environment['PAM_HOME'] ?? '';
        if ($php === '' || $home === '') {
            return [];
        }
        $root = rtrim(dirname($home, 2), '/\\').DIRECTORY_SEPARATOR;
        if (self::inside($realPhp ?? $php, $root) || self::inside($php, $root)) {
            return [];
        }
        $drop = [];
        foreach (self::INI_VARIABLES as $name) {
            if (self::inside($environment[$name] ?? '', $root)) {
                $drop[] = $name;
            }
        }
        return $drop;
    }

    /** Drops them from this process, before it starts the tooling's PHP or the host. */
    public static function isolate(): void
    {
        $environment = getenv();
        $php = $environment['PAM_DESKTOP_PHP'] ?? '';
        $real = $php === '' ? false : realpath($php);
        foreach (self::pamIniVariables($environment, $real === false ? null : $real) as $name) {
            putenv($name);
        }
    }

    private static function inside(string $path, string $root): bool
    {
        return $path !== '' && str_starts_with($path, $root);
    }
}
