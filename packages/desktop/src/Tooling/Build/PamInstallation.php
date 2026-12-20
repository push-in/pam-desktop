<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Build;

use Closure;
use Pam\Desktop\Tooling\Support\Fs;
use Pam\Desktop\Tooling\Support\Path;
use Pam\Desktop\Tooling\Support\ToolingError;

/**
 * What `pam exec` reads from a PAM installation besides `bin/pam`, from
 * PAM 2.2.29 on (the runtime written in C). A bundle keeps each file at its
 * path under `runtime/php`, where `bin/pam` finds it from its own location,
 * as in the installation:
 *
 *     libexec/pam-engine     PHP itself: the `bin/pam` of the static build
 *                            (Linux x86_64) is a small front that runs it
 *     share/pam/runtime/     the runtime prelude every `pam exec` loads
 *                            (its `*.php` files only)
 *     share/pam/icu/         the ICU data of the static engine; without it
 *                            `intl` is loaded but formats nothing
 *     lib/*.so*              the libraries of the installation (Linux): the
 *                            static engine opens them on first use (AVIF,
 *                            GSSAPI, SASL...) through `$ORIGIN/../lib`, so
 *                            `ldd` does not list them, and without them the
 *                            first `imageavif()` aborts on a system that has
 *                            no `libavif.so.16`, or uses the system's one
 *     share/pam/THIRD-PARTY-NOTICES
 *                            the licenses and notices of what the runtime
 *                            links (PHP, OpenSSL, PCRE2, ICU...), from PAM
 *                            2.2.34: redistributing the runtime needs them
 *     share/pam/LICENSE      PAM's own license (`LICENSE` at the root of the
 *                            installation), next to the notices
 *
 * The rest of the installation (the CLI tooling, the PAM Native SDK, the
 * Android runtimes in `share/pam/runtime/android`) stays out. A PAM before
 * 2.2.29 has no runtime prelude: its `bin/pam` holds everything, and
 * nothing is added.
 */
final class PamInstallation
{
    public const ENGINE = 'libexec/pam-engine';
    public const RUNTIME = 'share/pam/runtime';
    public const ICU = 'share/pam/icu';
    public const LIBRARIES = 'lib';
    public const NOTICES = 'share/pam/THIRD-PARTY-NOTICES';
    public const LICENSE = 'share/pam/LICENSE';

    private function __construct(
        /** The directory that holds `bin`, `lib` and `share`. */
        public readonly string $root,
        /** `libexec/pam-engine`, or `null` when `bin/pam` holds PHP. */
        public readonly ?string $engine,
    ) {
    }

    /** The installation of `binary` (`<root>/bin/pam`), or `null` for another PHP. */
    public static function of(string $binary): ?self
    {
        $bin = Path::parent($binary);
        $root = $bin === null ? null : Path::parent($bin);
        if ($root === null || !is_file(Path::join($root, self::RUNTIME, 'bootstrap.php'))) {
            return null;
        }
        $engine = Path::join($root, self::ENGINE);
        return new self($root, is_file($engine) ? $engine : null);
    }

    /**
     * Copies what `pam exec` reads into `destination`, the bundle's
     * `runtime/php`, at the same relative paths, with PAM's license and
     * third-party notices.
     *
     * @return ?string a note for the build output when the installation
     *                 has no third-party notices (PAM before 2.2.34)
     * @throws ToolingError
     */
    public function copyInto(string $destination): ?string
    {
        if ($this->engine !== null) {
            $engine = Path::join($destination, self::ENGINE);
            self::createParent($engine);
            Packager::copyBinary($this->engine, $engine);
        }
        $this->copyFiles(self::RUNTIME, $destination, static fn (string $name): bool => Path::extension($name) === 'php');
        $this->copyFiles(self::ICU, $destination, static fn (string $name): bool => true);
        // Shared objects only: not `libphp.a` nor the `php/extensions` directory.
        $this->copyFiles(self::LIBRARIES, $destination, static fn (string $name): bool => preg_match('/\.so(\.[0-9]+)*$/D', $name) === 1);
        $this->copyFile('LICENSE', $destination, self::LICENSE);
        if (!$this->copyFile(self::NOTICES, $destination, self::NOTICES)) {
            return "the PAM runtime at {$this->root} has no ".self::NOTICES.' (PAM 2.2.34 and later ship it): '
                .'the bundle redistributes PHP and the libraries it links without their notices; build with PAM 2.2.34 or later';
        }
        return null;
    }

    /**
     * Copies the regular file `relative` of the installation to `target`
     * under `destination`; false when the installation has no such file.
     *
     * @throws ToolingError
     */
    private function copyFile(string $relative, string $destination, string $target): bool
    {
        $source = Path::join($this->root, $relative);
        if (!is_file($source)) {
            return false;
        }
        $copy = Path::join($destination, $target);
        self::createParent($copy);
        try {
            Fs::copy($source, $copy);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot bundle {$source}: {$error->getMessage()}");
        }
        return true;
    }

    /**
     * The regular files directly in `relative` that `wanted` accepts.
     *
     * @param Closure(string): bool $wanted
     * @throws ToolingError
     */
    private function copyFiles(string $relative, string $destination, Closure $wanted): void
    {
        $source = Path::join($this->root, $relative);
        if (!is_dir($source)) {
            return;
        }
        try {
            $names = Fs::readDir($source);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot read the PAM runtime directory {$source}: {$error->getMessage()}");
        }
        sort($names, SORT_STRING);
        $target = Path::join($destination, $relative);
        foreach ($names as $name) {
            $path = Path::join($source, $name);
            if (str_starts_with($name, '.') || !is_file($path) || !$wanted($name)) {
                continue;
            }
            try {
                Fs::createDirAll($target);
                Fs::copy($path, Path::join($target, $name));
            } catch (ToolingError $error) {
                throw new ToolingError("cannot bundle {$path}: {$error->getMessage()}");
            }
        }
    }

    /** @throws ToolingError */
    private static function createParent(string $path): void
    {
        $parent = Path::parent($path);
        if ($parent === null) {
            return;
        }
        try {
            Fs::createDirAll($parent);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot create {$parent}: {$error->getMessage()}");
        }
    }
}
