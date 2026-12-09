<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Build;

use Pam\Desktop\Tooling\Json\Json;
use Pam\Desktop\Tooling\Json\JsonObject;
use Pam\Desktop\Tooling\Support\Fs;
use Pam\Desktop\Tooling\Support\Path;
use Pam\Desktop\Tooling\Support\ToolingError;
use Pam\Desktop\Tooling\Updates\UpdateFeed;

/**
 * The layout of a packaged application and its integrity manifest:
 *
 *     <bundle>/
 *       manifest.json            identity, target and SHA-256 of every file
 *       bin/pam-desktop[.exe]    the host
 *       bin/<name>[.exe]         launcher (a script; on Windows a copy of the host)
 *       bin/pam-desktop-php      starts the bundled PHP (Unix)
 *       runtime/php/bin|lib|ext  the PHP runtime, its libraries and extensions
 *       runtime/php/libexec|share  what a PAM runtime reads besides bin/pam
 *                                (PamInstallation)
 *       lib/                     libraries of the host the system does not provide
 *       etc/php.ini
 *       app/                     the application
 *
 * The host verifies this layout before and after an update, and the
 * launcher of a Windows bundle reads it to start the application.
 */
final class BundleManifest
{
    /** Bundles of PAM Desktop 1.x are schema 1 and are neither produced nor accepted. */
    public const SCHEMA_VERSION = 2;
    public const MANIFEST = 'manifest.json';
    /** The PHP runtime, laid out as its installation (`bin`, `lib`, `libexec`, `share`). */
    public const PHP_ROOT = 'runtime/php';
    public const PHP_BIN = 'runtime/php/bin';
    public const PHP_LIB = 'runtime/php/lib';
    public const PHP_EXTENSIONS = 'runtime/php/ext';
    public const PHP_INI = 'etc/php.ini';
    /** The script in `bin` that starts the bundled PHP (Unix). */
    public const PHP_WRAPPER = 'pam-desktop-php';
    /** Read by the bundled `php.ini`: a bundle does not know where it is installed. */
    public const PHP_EXTENSION_DIR_VARIABLE = 'PAM_DESKTOP_PHP_EXTENSION_DIR';

    /**
     * Every file of the bundle except its manifest, as `[relative path,
     * path]` sorted by relative path. A bundle holds only directories and
     * regular files.
     *
     * @return list<array{string, string}>
     * @throws ToolingError
     */
    public static function files(string $root): array
    {
        $files = [];
        self::visit($root, $root, $files);
        usort($files, static fn (array $left, array $right): int => strcmp($left[0], $right[0]));
        return $files;
    }

    /**
     * @param list<array{string, string}> $files
     * @throws ToolingError
     */
    private static function visit(string $root, string $directory, array &$files): void
    {
        try {
            $names = Fs::readDir($directory);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot read bundle directory {$directory}: {$error->getMessage()}");
        }
        foreach ($names as $name) {
            $path = Path::join($directory, $name);
            if (is_link($path)) {
                throw new ToolingError("bundle contains a symbolic link: {$path}");
            }
            if (is_dir($path)) {
                self::visit($root, $path, $files);
            } elseif (is_file($path)) {
                $relative = Path::stripPrefix($path, $root) ?? throw new ToolingError('bundle path escaped its root');
                if ($relative === self::MANIFEST) {
                    continue;
                }
                if (preg_match('//u', $relative) !== 1) {
                    throw new ToolingError("bundle path is not valid UTF-8: {$path}");
                }
                $files[] = [str_replace('\\', '/', $relative), $path];
            } else {
                throw new ToolingError("bundle contains a special file: {$path}");
            }
        }
    }

    /**
     * Writes `manifest.json` with the digest of every file now in `root`.
     * `$manifest` holds every field but `files`, in order.
     *
     * @throws ToolingError
     */
    public static function write(string $root, JsonObject $manifest): void
    {
        $files = [];
        foreach (self::files($root) as [$relative, $path]) {
            [$bytes, $sha256] = UpdateFeed::hashFile($path);
            $files[] = JsonObject::struct(['path' => $relative, 'bytes' => $bytes, 'sha256' => $sha256]);
        }
        $manifest->set('files', $files);
        try {
            Fs::write(Path::join($root, self::MANIFEST), Json::encode($manifest)."\n");
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write the bundle manifest: {$error->getMessage()}");
        }
    }
}
