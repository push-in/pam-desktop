<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Build;

use Pam\Desktop\Tooling\Application;
use Pam\Desktop\Tooling\Json\Json;
use Pam\Desktop\Tooling\Json\JsonException;
use Pam\Desktop\Tooling\Json\JsonObject;
use Pam\Desktop\Tooling\Manifest;
use Pam\Desktop\Tooling\Support\Fs;
use Pam\Desktop\Tooling\Support\Path;
use Pam\Desktop\Tooling\Support\Platform;
use Pam\Desktop\Tooling\Support\Process;
use Pam\Desktop\Tooling\Support\Rust;
use Pam\Desktop\Tooling\Support\ToolingError;
use Pam\Desktop\Tooling\Windows\PeImports;

/**
 * `pam-desktop build`: a self-contained bundle of an application and the
 * installers of the system the build runs on.
 *
 * Everything is staged in a private workspace inside the output directory
 * and published by renaming only after every requested artifact was built,
 * so a failing tool never leaves a half-made artifact behind.
 */
final class Packager
{
    public const USAGE = "usage: pam-desktop build [app] [--output DIR] [--format directory|portable|deb|appimage|rpm|dmg|pkg|msix|msi|all]... [--sign] [--force]\n\n"
        ."Default formats: directory and portable.\n"
        ."Linux builds AppImage, DEB and RPM; macOS builds DMG and PKG; Windows builds MSIX and MSI.\n"
        .'--sign reads the credentials of the system from PAM_MACOS_* or PAM_WINDOWS_* environment variables.';

    private const MAX_ICON_BYTES = 2 * 1024 * 1024;
    /** The worker bootstrap inside the PHP package, and the package inside `vendor`. */
    public const BOOTSTRAP = 'packages/desktop/bin/pam-desktop-worker';
    private const VENDOR_PACKAGE = 'vendor/pushinbr/pam-desktop';
    /** What an application of this repository's checkout needs from the PHP package. */
    private const CHECKOUT_PACKAGE_FILES = ['bin/pam-desktop-worker', 'src', 'resources', 'composer.json', 'LICENSE', 'LICENSE-APACHE'];
    /** Package formats in the order they are built. */
    public const FORMATS = ['directory', 'portable', 'debian', 'appimage', 'rpm', 'dmg', 'pkg', 'msix', 'msi'];

    /** Shipped when the manifest names no icon. */
    public const DEFAULT_ICON = <<<'SVG'
        <svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256">
          <rect x="16" y="16" width="224" height="224" rx="48" fill="#3b5bdb"/>
          <rect x="56" y="72" width="144" height="112" rx="14" fill="#ffffff"/>
          <rect x="56" y="72" width="144" height="30" rx="14" fill="#dbe4ff"/>
          <circle cx="76" cy="87" r="6" fill="#3b5bdb"/>
          <circle cx="96" cy="87" r="6" fill="#3b5bdb"/>
        </svg>

        SVG;

    private const LAUNCHER = <<<'SH'
        #!/bin/sh
        set -eu
        PAM_LAUNCHER=$0
        while [ -L "$PAM_LAUNCHER" ]; do
            PAM_LINK=$(readlink "$PAM_LAUNCHER")
            case "$PAM_LINK" in
                /*) PAM_LAUNCHER=$PAM_LINK ;;
                *) PAM_LAUNCHER=$(dirname -- "$PAM_LAUNCHER")/$PAM_LINK ;;
            esac
        done
        PAM_LAUNCHER=$(CDPATH= cd -- "$(dirname -- "$PAM_LAUNCHER")" && pwd)/$(basename -- "$PAM_LAUNCHER")
        PAM_BUNDLE=$(CDPATH= cd -- "$(dirname -- "$PAM_LAUNCHER")/.." && pwd)
        export PAM_DESKTOP_BUNDLE=1
        export PAM_DESKTOP_BUNDLE_ROOT="$PAM_BUNDLE"
        export PAM_DESKTOP_LAUNCHER="$PAM_LAUNCHER"
        export PAM_DESKTOP_PHP="$PAM_BUNDLE/bin/@PHP@"
        if [ -d "$PAM_BUNDLE/lib" ]; then
            export @LIBRARY_PATH@="$PAM_BUNDLE/lib${@LIBRARY_PATH@:+:$@LIBRARY_PATH@}"
        fi
        # The link the system opened the application with (`%u` of the desktop entry).
        if [ "$#" -gt 0 ] && [ -z "${PAM_DESKTOP_LAUNCH_URL:-}" ]; then
            export PAM_DESKTOP_LAUNCH_URL="$1"
        fi
        cd "$PAM_BUNDLE/@PROJECT@"
        exec "$PAM_BUNDLE/bin/pam-desktop" run "$PAM_BUNDLE/@PROJECT@"

        SH;

    private const PHP_WRAPPER_SCRIPT = <<<'SH'
        #!/bin/sh
        set -eu
        PAM_BUNDLE=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
        export PHPRC="$PAM_BUNDLE/@INI@"
        export PHP_INI_SCAN_DIR=
        export @EXTENSION_DIR@="$PAM_BUNDLE/@EXTENSIONS@"
        if [ -d "$PAM_BUNDLE/@LIB@" ]; then
            export @LIBRARY_PATH@="$PAM_BUNDLE/@LIB@${@LIBRARY_PATH@:+:$@LIBRARY_PATH@}"
        fi
        exec "$PAM_BUNDLE/@BIN@/@PHP@" @ARGUMENTS@"$@"

        SH;

    private const PORTABLE_INSTALLER = <<<'SH'
        #!/bin/sh
        set -eu
        BUNDLE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
        DATA_HOME=${XDG_DATA_HOME:-"$HOME/.local/share"}
        BIN_HOME=${XDG_BIN_HOME:-"$HOME/.local/bin"}
        TARGET="$DATA_HOME/pam-desktop/apps/@APP_ID@"
        TEMPORARY="${TARGET}.install-$$"
        BACKUP="${TARGET}.previous-$$"
        NEWLINE=$(printf '\nx')
        case "$TARGET" in *"${NEWLINE%x}"*)
            echo "install.sh: $DATA_HOME has a line break, which a desktop entry cannot hold" >&2
            exit 1 ;;
        esac
        mkdir -p "$(dirname -- "$TARGET")" "$BIN_HOME" "$DATA_HOME/applications" "$DATA_HOME/icons/hicolor/@ICON_THEME@/apps"
        rm -rf "$TEMPORARY" "$BACKUP"
        cp -a "$BUNDLE" "$TEMPORARY"
        if [ -e "$TARGET" ]; then mv "$TARGET" "$BACKUP"; fi
        if ! mv "$TEMPORARY" "$TARGET"; then
            if [ -e "$BACKUP" ]; then mv "$BACKUP" "$TARGET"; fi
            exit 1
        fi
        rm -rf "$BACKUP"
        ln -sfn "$TARGET/bin/@EXECUTABLE@" "$BIN_HOME/@EXECUTABLE@"
        # Exec= quotes the path as the Desktop Entry Specification asks: `"`,
        # `` ` ``, `$` and `\` escaped inside the quotes, then every `\`
        # doubled by the string escape, and `%` written `%%`. GLib (2.88) looks
        # the program up before it expands `%%`, so GNOME cannot start one whose
        # path has a `%`: the link in BIN_HOME still does.
        case "$TARGET" in *%*)
            echo "install.sh: warning: GLib-based launchers do not start a program whose path has a %; run $BIN_HOME/@EXECUTABLE@" >&2 ;;
        esac
        EXEC=$(printf '%s\n' "$TARGET/bin/@EXECUTABLE@" | sed -e 's/\\/\\\\\\\\/g' -e 's/["`$]/\\\\&/g' -e 's/%/%%/g')
        while IFS= read -r line; do
            if [ "$line" = "Exec=@PAM_EXEC@ %u" ]; then
                printf 'Exec="%s" %%u\n' "$EXEC"
            else
                printf '%s\n' "$line"
            fi
        done < "$TARGET/share/applications/@APP_ID@.desktop.in" \
            > "$DATA_HOME/applications/@APP_ID@.desktop"
        cp "$TARGET/share/icons/hicolor/@ICON_THEME@/apps/@APP_ID@.@ICON_EXTENSION@" \
            "$DATA_HOME/icons/hicolor/@ICON_THEME@/apps/@APP_ID@.@ICON_EXTENSION@"
        if command -v update-desktop-database >/dev/null 2>&1; then
            update-desktop-database "$DATA_HOME/applications" >/dev/null 2>&1 || true
        fi
        printf 'Installed @APP_ID@. Run: %s\n' "$BIN_HOME/@EXECUTABLE@"

        SH;

    private const PORTABLE_UNINSTALLER = <<<'SH'
        #!/bin/sh
        set -eu
        DATA_HOME=${XDG_DATA_HOME:-"$HOME/.local/share"}
        BIN_HOME=${XDG_BIN_HOME:-"$HOME/.local/bin"}
        TARGET="$DATA_HOME/pam-desktop/apps/@APP_ID@"
        LINK="$BIN_HOME/@EXECUTABLE@"
        if [ -L "$LINK" ] && [ "$(readlink "$LINK")" = "$TARGET/bin/@EXECUTABLE@" ]; then
            rm -f "$LINK"
        fi
        rm -f "$DATA_HOME/applications/@APP_ID@.desktop"
        rm -f "$DATA_HOME/icons/hicolor/@ICON_THEME@/apps/@APP_ID@.@ICON_EXTENSION@"
        rm -rf "$TARGET"
        if command -v update-desktop-database >/dev/null 2>&1; then
            update-desktop-database "$DATA_HOME/applications" >/dev/null 2>&1 || true
        fi
        printf 'Removed @APP_ID@.\n'

        SH;

    /** Scratch space of the build, removed when it ends. */
    private string $workspace = '';

    private function __construct(
        private readonly Platform $platform,
        /** The version of PAM Desktop that builds. */
        private readonly string $version,
    ) {
    }

    // ---- options ----------------------------------------------------------

    /**
     * Parses the arguments of `build`; `null` asks for the usage.
     *
     * @param list<string> $arguments
     * @return array{project: string, output: ?string, formats: list<string>, force: bool, sign: bool}|null
     * @throws ToolingError
     */
    public static function parse(array $arguments, Platform $platform): ?array
    {
        $project = null;
        $output = null;
        $formats = ['directory', 'portable'];
        $explicit = false;
        $force = false;
        $sign = false;
        for ($index = 0; $index < count($arguments); $index++) {
            $argument = $arguments[$index];
            switch ($argument) {
                case '--help':
                case '-h':
                    return null;
                case '--output':
                case '-o':
                    $value = $arguments[++$index] ?? throw new ToolingError('--output requires a directory');
                    if ($output !== null) {
                        throw new ToolingError('--output may only be declared once');
                    }
                    $output = $value;
                    break;
                case '--format':
                    $value = $arguments[++$index] ?? throw new ToolingError('--format requires a value');
                    if (preg_match('//u', $value) !== 1) {
                        throw new ToolingError('package format must be valid UTF-8');
                    }
                    if (!$explicit) {
                        $formats = [];
                        $explicit = true;
                    }
                    $formats = [...$formats, ...self::parseFormat($value, $platform)];
                    break;
                case '--force':
                    $force = true;
                    break;
                case '--sign':
                    $sign = true;
                    break;
                default:
                    if (str_starts_with($argument, '-') && preg_match('//u', $argument) === 1) {
                        throw new ToolingError('unknown build option '.Rust::debug($argument));
                    }
                    if ($project !== null) {
                        throw new ToolingError('build accepts only one application');
                    }
                    $project = $argument;
            }
        }
        $formats = array_values(array_intersect(self::FORMATS, array_unique($formats)));
        return ['project' => $project ?? Manifest::currentProject(), 'output' => $output, 'formats' => $formats, 'force' => $force, 'sign' => $sign];
    }

    /**

     * @return list<string>

     * @throws ToolingError

     */
    private static function parseFormat(string $value, Platform $platform): array
    {
        return match ($value) {
            'directory' => ['directory'],
            'portable', 'tar.gz', 'zip' => ['portable'],
            'deb', 'debian' => ['debian'],
            'appimage' => ['appimage'],
            'rpm' => ['rpm'],
            'dmg' => ['dmg'],
            'pkg' => ['pkg'],
            'msix' => ['msix'],
            'msi' => ['msi'],
            // The main installer of the system the build runs on.
            'native' => [$platform->macos() ? 'dmg' : ($platform->windows() ? 'msix' : 'debian')],
            'all' => ['directory', 'portable', ...($platform->macos() ? ['dmg', 'pkg'] : ($platform->windows() ? ['msix', 'msi'] : ['debian', 'appimage', 'rpm']))],
            default => throw new ToolingError('unknown package format '.Rust::debug($value).'; expected directory, portable, deb, appimage, rpm, dmg, pkg, msix, msi or all'),
        };
    }

    // ---- the build ----------------------------------------------------------

    /**
     * Builds the bundle of an application and the requested installers.
     *
     * @param array{project: string, output: ?string, formats: list<string>, force: bool, sign: bool} $options
     * @param string $host the PAM Desktop host binary the bundle ships
     * @return array{artifacts: list<string>, notes: list<string>}
     * @throws ToolingError
     */
    public static function build(array $options, string $host, string $version, ?Platform $platform = null): array
    {
        $platform ??= Platform::current();
        if (!in_array($platform->os, ['linux', 'windows', 'macos'], true)) {
            throw new ToolingError("PAM Desktop packaging does not support {$platform->os}");
        }
        [$php, $phpArguments] = PhpCommand::find($platform);
        $searchPath = (string) getenv('PATH');
        $php = self::resolveExecutable($php, $searchPath);
        $packager = new self($platform, $version);
        return $packager->buildWith($options, $host, $php, $phpArguments, $searchPath);
    }

    /**
     * @param array{project: string, output: ?string, formats: list<string>, force: bool, sign: bool} $options
     * @param list<string> $phpArguments
     * @return array{artifacts: list<string>, notes: list<string>}
     * @throws ToolingError
     */
    private function buildWith(array $options, string $toolchainHost, string $toolchainPhp, array $phpArguments, string $searchPath): array
    {
        $this->validatePlatformFormats($options);
        $this->requireTools($options, $searchPath);
        $project = $this->discover($options['project']);
        $application = $project['application'];
        $host = self::validatedBinary($toolchainHost, 'PAM Desktop host');
        $php = self::pamBinary(self::validatedBinary($toolchainPhp, 'PHP runtime'));
        $output = self::outputDirectory($project, $options);
        $names = self::artifactNames($application, $this->platform);
        $destinations = [];
        foreach (self::FORMATS as $format) {
            if (in_array($format, $options['formats'], true)) {
                $destinations[$format] = Path::join($output, $names[$format === 'directory' ? 'bundle' : $format]);
            }
        }
        if (!$options['force']) {
            foreach ($destinations as $destination) {
                if (file_exists($destination)) {
                    throw new ToolingError("artifact {$destination} already exists; pass --force to replace this exact build");
                }
            }
        }

        $this->workspace = Path::join($output, sprintf('.pam-desktop-build-%d-%s', getmypid(), bin2hex(random_bytes(8))));
        try {
            Fs::createDir($this->workspace);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot create the build workspace {$this->workspace}: {$error->getMessage()}");
        }
        try {
            $icon = $this->resolveIcon($project);
            // Named as it was found (`php`), not as the link resolves (`php8.5`).
            $phpName = Path::fileName($toolchainPhp) ?? throw new ToolingError('the PHP runtime name must be valid UTF-8');
            // The `pam` binary itself, found on `PATH` inside its installation, sets up nothing: its `pam-run` launcher does.
            $run = Path::withFileName($toolchainPhp, 'pam-run');
            $launcher = ($phpName === 'pam' && is_file($run)) ? $run : $toolchainPhp;
            $runtime = PhpRuntime::probe($this->platform, $php, $launcher, $phpName, $phpArguments, PhpRuntime::choice($application->extensions));
            $bundle = Path::join($this->workspace, $names['bundle']);
            [$system, $notes] = $this->materialize($project, $names, $icon, $host, $runtime, $output, $bundle, $options['sign']);

            $sourceDateEpoch = self::sourceDateEpoch();
            $package = new PackageContext($this->platform, $this->workspace, $bundle, $application, $names, $icon, $system, $options['sign']);
            $staged = [];
            foreach (self::FORMATS as $format) {
                if ($format === 'directory' || !isset($destinations[$format])) {
                    continue;
                }
                $artifact = Path::join($this->workspace, $names[$format]);
                match ($format) {
                    'portable' => Installers::portableArchive($package, $artifact, $sourceDateEpoch),
                    'debian' => Installers::debian($package, $artifact, $sourceDateEpoch),
                    'appimage' => Installers::appImage($package, $artifact),
                    'rpm' => Installers::rpm($package, $artifact),
                    'dmg' => Installers::dmg($package, $artifact),
                    'pkg' => Installers::pkg($package, $artifact),
                    'msix' => Installers::msix($package, $artifact),
                    'msi' => Installers::msi($package, $artifact),
                };
                $staged[] = [$artifact, $destinations[$format]];
            }
            // Last: the installers above hard-link from the staged bundle.
            if (isset($destinations['directory'])) {
                $staged[] = [$bundle, $destinations['directory']];
            }

            if ($options['force']) {
                foreach ($destinations as $path) {
                    if (!file_exists($path)) {
                        continue;
                    }
                    try {
                        if (is_dir($path) && !is_link($path)) {
                            Fs::removeDirAll($path);
                        } else {
                            Fs::removeFile($path);
                        }
                    } catch (ToolingError $error) {
                        throw new ToolingError("cannot replace {$path}: {$error->getMessage()}");
                    }
                }
            }
            $artifacts = [];
            foreach ($staged as [$source, $destination]) {
                try {
                    Fs::rename($source, $destination);
                } catch (ToolingError $error) {
                    throw new ToolingError("cannot publish artifact {$source} as {$destination}: {$error->getMessage()}");
                }
                $artifacts[] = $destination;
            }
            return ['artifacts' => $artifacts, 'notes' => $notes];
        } finally {
            try {
                Fs::removeDirAll($this->workspace);
            } catch (ToolingError) {
            }
        }
    }

    /**

     * @param array{formats: list<string>, sign: bool} $options

     * @throws ToolingError

     */
    private function validatePlatformFormats(array $options): void
    {
        $requested = static fn (array $formats): bool => array_intersect($formats, $options['formats']) !== [];
        if ($options['formats'] === []) {
            throw new ToolingError('at least one package format is required');
        }
        if ($requested(['debian', 'appimage', 'rpm']) && !$this->platform->linux()) {
            throw new ToolingError('the appimage, deb and rpm formats are only available on Linux');
        }
        if ($requested(['dmg', 'pkg']) && !$this->platform->macos()) {
            throw new ToolingError('the dmg and pkg formats are only available on macOS');
        }
        if ($requested(['msix', 'msi']) && !$this->platform->windows()) {
            throw new ToolingError('the msix and msi formats are only available on Windows');
        }
        if ($options['sign'] && $this->platform->linux()) {
            throw new ToolingError('--sign is available for macOS codesigning/notarization and Windows Authenticode');
        }
    }

    /**
     * Fails before any work when a tool or a signing credential a requested
     * format needs is missing.
     *
     * @param array{formats: list<string>, sign: bool} $options
     * @throws ToolingError
     */
    private function requireTools(array $options, string $searchPath): void
    {
        $tools = [];
        if ($this->platform->linux()) {
            $tools[] = ['ldd', 'part of the C library tools'];
        }
        foreach ($options['formats'] as $format) {
            match (true) {
                $format === 'directory' => null,
                $format === 'portable' && $this->platform->linux() => array_push($tools, ['tar', 'install GNU tar'], ['gzip', 'install gzip']),
                $format === 'portable' && $this->platform->macos() => array_push($tools, ['ditto', 'part of macOS']),
                $format === 'portable' => array_push($tools, ['powershell', 'part of Windows']),
                $format === 'debian' => array_push($tools, ['dpkg-deb', 'install dpkg']),
                $format === 'appimage' => array_push($tools, ['appimagetool', 'install the official AppImageKit appimagetool']),
                $format === 'rpm' => array_push($tools, ['rpmbuild', 'install rpm-build']),
                $format === 'dmg' => array_push($tools, ['hdiutil', 'part of macOS']),
                $format === 'pkg' => array_push($tools, ['pkgbuild', 'install the Xcode command-line tools']),
                $format === 'msix' => array_push($tools, ['makeappx', 'install the Windows SDK'], ['powershell', 'part of Windows']),
                $format === 'msi' => array_push($tools, ['wix', 'install WiX Toolset 5 and place wix on PATH']),
                default => null,
            };
        }
        if ($options['sign'] && $this->platform->macos()) {
            $tools[] = ['codesign', 'install the Xcode command-line tools'];
            self::requireVariable('PAM_MACOS_SIGNING_IDENTITY', 'macOS signing');
            if (in_array('pkg', $options['formats'], true)) {
                self::requireVariable('PAM_MACOS_INSTALLER_IDENTITY', 'signed PKG builds');
            }
        }
        if ($options['sign'] && $this->platform->windows()) {
            $tools[] = ['signtool', 'install the Windows SDK'];
            Installers::windowsCertificateThumbprint();
        }
        foreach ($tools as [$name, $hint]) {
            if (!$this->findTool($name, $searchPath)) {
                throw new ToolingError("{$name} is required ({$hint}) and was not found on PATH");
            }
        }
    }

    /** @throws ToolingError */
    public static function requireVariable(string $name, string $purpose): string
    {
        $value = getenv($name);
        if (!is_string($value) || $value === '') {
            throw new ToolingError("{$name} is required for {$purpose}");
        }
        return $value;
    }

    private function findTool(string $name, string $searchPath): bool
    {
        $file = $name.$this->platform->exeSuffix();
        foreach (explode(PATH_SEPARATOR, $searchPath) as $directory) {
            if (is_file(Path::join($directory, $file))) {
                return true;
            }
        }
        return false;
    }

    // ---- the project ----------------------------------------------------------

    /**
     * What is copied into `app/` and where the application sits inside it.
     *
     * @return array{root: string, manifest: Manifest, application: Application, sourceRoot: string, relative: string, include: ?list<string>}
     * @throws ToolingError
     */
    private function discover(string $target): array
    {
        try {
            $target = Path::canonicalize($target);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot resolve {$target}: {$error->getMessage()}");
        }
        $entryOverride = null;
        if (is_dir($target)) {
            $root = $target;
        } else {
            $entryOverride = Path::fileName($target);
            if ($entryOverride === null || preg_match('//u', $entryOverride) !== 1) {
                throw new ToolingError('the entry script name must be valid UTF-8');
            }
            $root = Path::parent($target) ?? '';
        }
        $manifest = Manifest::read($root);
        try {
            $application = $manifest->application();
        } catch (ToolingError $error) {
            throw new ToolingError(Path::join($root, Manifest::FILE_NAME).": {$error->getMessage()}");
        }
        if ($entryOverride !== null) {
            $application->entry = $entryOverride;
        }
        if (!is_file(Path::join($root, $application->entry))) {
            throw new ToolingError('the entry script '.Path::join($root, $application->entry).' does not exist');
        }
        if (in_array($application->executable(), ['pam-desktop', BundleManifest::PHP_WRAPPER], true)) {
            throw new ToolingError('applicationId cannot end in '.Rust::debug($application->executable()).': the bundle uses that file name itself');
        }
        if (is_file(Path::join($root, 'vendor/autoload.php'))) {
            return ['root' => $root, 'manifest' => $manifest, 'application' => $application, 'sourceRoot' => $root, 'relative' => '', 'include' => null];
        }
        // An application of this repository's checkout (the examples) shares
        // the autoloader and the PHP package of the checkout.
        $checkout = null;
        foreach (array_slice(Path::ancestors($root), 1) as $ancestor) {
            if (is_file(Path::join($ancestor, 'vendor/autoload.php')) && is_file(Path::join($ancestor, self::BOOTSTRAP))) {
                $checkout = $ancestor;
                break;
            }
        }
        if ($checkout === null) {
            throw new ToolingError("vendor/autoload.php is missing in {$root}; run `composer install` in the project");
        }
        $relative = (string) Path::stripPrefix($root, $checkout);
        $include = ['vendor', $relative];
        foreach (self::CHECKOUT_PACKAGE_FILES as $file) {
            $include[] = Path::join('packages/desktop', $file);
        }
        return ['root' => $root, 'manifest' => $manifest, 'application' => $application, 'sourceRoot' => $checkout, 'relative' => $relative, 'include' => $include];
    }

    /** A path with forward slashes, rebuilt from its components. */
    private static function portablePath(string $path): string
    {
        return str_replace('\\', '/', Path::normalize($path));
    }

    // ---- the icon -----------------------------------------------------------

    /**

     * @param array{root: string, application: Application} $project

     * @throws ToolingError

     */
    private function resolveIcon(array $project): string
    {
        $icon = $project['application']->icon;
        if ($icon === null) {
            $path = Path::join($this->workspace, 'default-icon.svg');
            try {
                Fs::write($path, self::DEFAULT_ICON);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot write the default icon: {$error->getMessage()}");
            }
            return $path;
        }
        $declared = Path::join($project['root'], $icon);
        try {
            $resolved = Path::canonicalize($declared);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot resolve the application icon {$declared}: {$error->getMessage()}");
        }
        if (!Path::startsWith($resolved, $project['root'])) {
            throw new ToolingError("the application icon must be inside the project: {$resolved}");
        }
        $size = @filesize($resolved);
        if (!is_file($resolved) || $size === false || $size > self::MAX_ICON_BYTES) {
            throw new ToolingError('the application icon must be a file no larger than '.self::MAX_ICON_BYTES." bytes: {$resolved}");
        }
        try {
            $contents = Fs::read($resolved);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot read the icon {$resolved}: {$error->getMessage()}");
        }
        match (Installers::iconExtension($resolved)) {
            'png' => self::validatePngIcon($contents),
            'svg' => self::validateSvgIcon($contents),
            default => throw new ToolingError('the application icon must use the PNG or SVG extension'),
        };
        return $resolved;
    }

    /** @throws ToolingError */
    public static function validatePngIcon(string $contents): void
    {
        if (substr($contents, 0, 8) !== "\x89PNG\r\n\x1a\n" || substr($contents, 12, 4) !== 'IHDR') {
            throw new ToolingError('the application PNG icon has an invalid header');
        }
        if (strlen($contents) >= 24) {
            ['width' => $width, 'height' => $height] = (array) unpack('Nwidth/Nheight', substr($contents, 16, 8));
            if ($width === $height && $width >= 64 && $width <= 1024) {
                return;
            }
        }
        throw new ToolingError('the application PNG icon must be square and between 64px and 1024px');
    }

    /** @throws ToolingError */
    public static function validateSvgIcon(string $contents): void
    {
        if (preg_match('//u', $contents) !== 1) {
            throw new ToolingError('the application SVG icon must contain valid UTF-8');
        }
        $normalized = strtolower($contents);
        if (!str_contains($normalized, '<svg')
            || str_contains($normalized, '<script')
            || str_contains($normalized, '<!doctype')
            || str_contains($normalized, 'href="http')
            || str_contains($normalized, "href='http")) {
            throw new ToolingError('the application SVG icon must be self-contained and cannot include scripts or remote resources');
        }
    }

    // ---- artifact names -----------------------------------------------------

    /**

     * @return array<string, string>

     * @throws ToolingError

     */
    public static function artifactNames(Application $application, Platform $platform): array
    {
        $executable = $application->executable();
        $version = $application->version;
        $architecture = $platform->architecture;
        $bundle = "{$executable}-{$version}-{$platform->os}-{$architecture}";
        return [
            'portable' => $platform->linux() ? "{$bundle}.tar.gz" : "{$bundle}.zip",
            'debian' => $platform->linux()
                ? "{$executable}_{$version}_".Installers::debianArchitecture($architecture).'.deb'
                : "{$executable}-{$version}-{$architecture}.deb",
            'appimage' => "{$executable}-{$version}-{$architecture}.AppImage",
            'rpm' => "{$executable}-{$version}.{$architecture}.rpm",
            'dmg' => "{$executable}-{$version}-{$architecture}.dmg",
            'pkg' => "{$executable}-{$version}-{$architecture}.pkg",
            'msix' => "{$executable}-{$version}-{$architecture}.msix",
            'msi' => "{$executable}-{$version}-{$architecture}.msi",
            'bundle' => $bundle,
            'executable' => $executable,
            'architecture' => $architecture,
        ];
    }

    // ---- the bundle -----------------------------------------------------------

    /**
     * @param array{root: string, manifest: Manifest, application: Application, sourceRoot: string, relative: string, include: ?list<string>} $project
     * @param array<string, string> $names
     * @return array{array{debian: list<string>, rpm: list<string>}, list<string>}
     * @throws ToolingError
     */
    private function materialize(array $project, array $names, string $icon, string $host, PhpRuntime $runtime, string $output, string $bundle, bool $sign): array
    {
        $application = $project['application'];
        $app = Path::join($bundle, 'app');
        $bin = Path::join($bundle, 'bin');
        $phpBin = Path::join($bundle, BundleManifest::PHP_BIN);
        foreach ([$app, $bin, $phpBin, Path::join($bundle, 'etc')] as $directory) {
            try {
                Fs::createDirAll($directory);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot create {$directory}: {$error->getMessage()}");
            }
        }

        $this->copyProject($project, $output, $app);
        $bundledProject = Path::join($app, $project['relative']);
        self::sanitizeComposerMetadata($bundledProject);
        self::completeBundledManifest($project, $bundledProject);
        $bootstrap = self::bundledBootstrap($app, $project['relative']);
        if ($bootstrap === null || !is_file($bootstrap)) {
            throw new ToolingError('the bundle has no PAM Desktop PHP package: `vendor/pushinbr/pam-desktop` is missing or was excluded');
        }
        // Decided on the files that are shipped, not on the whole project.
        [$runtime, $note] = $runtime->forApplication($app);
        $notes = $note === null ? [] : [$note];
        $prebuild = $runtime->prebuildComponents($bundledProject);
        if ($prebuild !== null) {
            $notes[] = $prebuild;
        }

        $exe = $this->platform->exeSuffix();
        self::copyBinary($host, Path::join($bin, "pam-desktop{$exe}"));
        self::copyBinary($runtime->binary, Path::join($phpBin, $runtime->fileName));
        // PAM 2.2.29 and later: the engine, the runtime prelude and the ICU data.
        $pam = PamInstallation::of($runtime->binary);
        $noticesNote = $pam?->copyInto(Path::join($bundle, BundleManifest::PHP_ROOT));
        if ($noticesNote !== null) {
            $notes[] = $noticesNote;
        }
        $extensionSources = array_map(static fn (array $extension): string => $extension[1], $runtime->extensions);
        if ($extensionSources !== []) {
            $extensions = Path::join($bundle, BundleManifest::PHP_EXTENSIONS);
            Fs::createDirAll($extensions);
            foreach ($extensionSources as $source) {
                $name = Path::fileName($source) ?? throw new ToolingError('a PHP extension has no file name');
                try {
                    Fs::copy($source, Path::join($extensions, $name));
                } catch (ToolingError $error) {
                    throw new ToolingError("cannot bundle {$source}: {$error->getMessage()}");
                }
            }
        }

        $launcher = Path::join($bin, $names['executable'].$exe);
        $system = ['debian' => [], 'rpm' => []];
        if ($this->platform->linux()) {
            // A runtime whose extensions link against its own `lib` directory resolves them there.
            $root = Path::parent($runtime->binary);
            $root = $root === null ? null : Path::parent($root);
            $runtimeLib = $root === null ? null : Path::join($root, 'lib');
            $runtimeLib = ($runtimeLib !== null && is_dir($runtimeLib)) ? $runtimeLib : null;
            // A static `bin/pam` links nothing: the engine it runs does.
            $engine = $pam?->engine === null ? [] : [$pam->engine];
            self::copyLibraries(self::linuxLibraries([$runtime->binary, ...$engine, ...$extensionSources], $runtimeLib), Path::join($bundle, BundleManifest::PHP_LIB));
            $hostLibraries = self::linuxLibraries([$host], null);
            $platform = self::platformLibraries($hostLibraries);
            $system = self::systemDependencies(array_keys($hostLibraries), self::usesWebView($bundledProject));
            $own = array_filter($hostLibraries, static fn (string $path, string|int $name): bool => !isset($platform[(string) $name]), ARRAY_FILTER_USE_BOTH);
            self::copyLibraries($own, Path::join($bundle, 'lib'));
        } elseif ($this->platform->macos()) {
            self::copyAdjacentLibraries($host, Path::join($bundle, 'lib'), 'dylib');
            self::copyRuntimeLibraries($runtime->binary, Path::join($bundle, BundleManifest::PHP_LIB));
        } else {
            // Windows finds the DLLs of an executable beside it.
            self::copyWindowsLibraries([$host], $bin);
            self::copyWindowsLibraries([$runtime->binary, ...$extensionSources], $phpBin);
        }
        $bundledProjectPath = self::portablePath(Path::join('app', $project['relative']));
        if ($this->platform->windows()) {
            // A script cannot be the executable of a desktop application there:
            // the host, started under the application's name, launches the bundle.
            self::copyBinary($host, $launcher);
            // Before anything is signed: a resource written later would break the signature.
            $iconNote = Installers::setLauncherIcon($launcher, $icon, $this->workspace);
            if ($iconNote !== null) {
                $notes[] = $iconNote;
            }
        } else {
            self::writeScript(Path::join($bin, BundleManifest::PHP_WRAPPER), $this->phpWrapper($runtime));
            self::writeScript($launcher, $this->launcherScript($bundledProjectPath));
        }
        try {
            Fs::write(Path::join($bundle, BundleManifest::PHP_INI), $runtime->ini());
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write the bundled php.ini: {$error->getMessage()}");
        }

        $iconDestination = Installers::bundleIconPath($bundle, $application, $icon);
        $parent = Path::parent($iconDestination);
        if ($parent !== null) {
            Fs::createDirAll($parent);
        }
        try {
            Fs::copy($icon, $iconDestination);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot copy the icon {$icon} to {$iconDestination}: {$error->getMessage()}");
        }
        if ($this->platform->linux()) {
            $applications = Path::join($bundle, 'share/applications');
            Fs::createDirAll($applications);
            try {
                Fs::write(Path::join($applications, "{$application->identifier}.desktop.in"), Installers::desktopEntry($application, '@PAM_EXEC@'));
            } catch (ToolingError $error) {
                throw new ToolingError("cannot write the desktop entry template: {$error->getMessage()}");
            }
            self::writePortableScripts($bundle, $application, $icon);
        }
        if ($sign && $this->platform->windows()) {
            Installers::signWindowsBundle($bundle);
        }
        if ($sign && $this->platform->macos()) {
            Installers::signMacosBundleBinaries($bundle);
        }

        $updates = $application->updates === null ? null : JsonObject::struct([
            'endpoint' => $application->updates['endpoint'],
            'publicKey' => $application->updates['publicKey'],
            'channel' => $application->updates['channel'],
            'policy' => $application->updates['policy'],
        ]);
        $identity = JsonObject::struct(['identifier' => $application->identifier, 'name' => $application->name, 'version' => $application->version]);
        if ($application->build !== '') {
            $identity->set('build', $application->build);
        }
        $identity->set('description', $application->description);
        $identity->set('publisher', $application->publisher);
        $identity->set('category', $application->category);
        if ($updates !== null) {
            $identity->set('updates', $updates);
        }
        $entry = Path::join('app', $project['relative'], implode('/', Path::names($application->entry)));
        $manifest = JsonObject::struct([
            'schemaVersion' => BundleManifest::SCHEMA_VERSION,
            'application' => $identity,
            'project' => $bundledProjectPath,
            'entry' => self::portablePath($entry),
            'launcher' => "bin/{$names['executable']}{$exe}",
            'runtime' => JsonObject::struct(['pamDesktop' => $this->version, 'php' => $runtime->version, 'phpBinary' => $runtime->fileName]),
            'target' => JsonObject::struct(['operatingSystem' => $this->platform->os, 'architecture' => $this->platform->architecture, 'abi' => $this->platform->abi]),
            'sourceDateEpoch' => self::sourceDateEpoch(),
        ]);
        BundleManifest::write($bundle, $manifest);
        Installers::normalizePermissions($bundle);
        return [$system, $notes];
    }

    /** Where the host will find the worker bootstrap of the bundled project. */
    private static function bundledBootstrap(string $app, string $relative): ?string
    {
        $project = Path::join($app, $relative);
        $vendored = Path::join($project, self::VENDOR_PACKAGE, self::BOOTSTRAP);
        if (is_file($vendored)) {
            return $vendored;
        }
        foreach (Path::ancestors($project) as $ancestor) {
            if (!Path::startsWith($ancestor, $app)) {
                break;
            }
            $candidate = Path::join($ancestor, self::BOOTSTRAP);
            if (is_file($candidate)) {
                return $candidate;
            }
        }
        return null;
    }

    /**
     * Writes what the build resolved into the bundled manifest, so the
     * installed application runs with the identifier and version its
     * packages and update feed carry.
     *
     * @param array{manifest: Manifest, application: Application} $project
     * @throws ToolingError
     */
    private static function completeBundledManifest(array $project, string $bundledProject): void
    {
        $application = $project['application'];
        $manifest = $project['manifest'];
        $document = clone $manifest->document();
        $changed = false;
        foreach ([
            ['applicationId', $application->identifier, $manifest->text('applicationId')],
            ['version', $application->version, $manifest->text('version')],
            ['entry', $application->entry, $manifest->entry()],
        ] as [$key, $value, $current]) {
            if ($current !== $value) {
                $document->set($key, $value);
                $changed = true;
            }
        }
        if ($changed) {
            self::writeJsonObject(Path::join($bundledProject, Manifest::FILE_NAME), $document);
        }
    }

    // ---- copying the project ------------------------------------------------

    /** @var array<string, true> canonical directories being copied, against link cycles */
    private array $active = [];

    /** @var list<string> */
    private array $composerPackages = [];

    private string $sourceRoot = '';

    private string $buildOutput = '';

    /** @var list<string> */
    private array $excludes = [];

    /**
     * @param array{application: Application, sourceRoot: string, relative: string, include: ?list<string>} $project
     * @throws ToolingError
     */
    private function copyProject(array $project, string $output, string $app): void
    {
        $this->sourceRoot = $project['sourceRoot'];
        $this->composerPackages = self::composerPackageRoots($project['sourceRoot']);
        $this->buildOutput = $output;
        $this->excludes = array_map(static fn (string $path): string => Path::join($project['relative'], $path), $project['application']->exclude);
        $this->active = [];
        if ($project['include'] === null) {
            $this->copyDirectory($project['sourceRoot'], $app, '');
            return;
        }
        foreach ($project['include'] as $relative) {
            $source = Path::join($project['sourceRoot'], $relative);
            $destination = Path::join($app, $relative);
            if (self::excludedPath($relative, $this->excludes) || !file_exists($source) || self::cacheDirectory($source)) {
                continue;
            }
            $parent = Path::parent($destination);
            if ($parent !== null) {
                try {
                    Fs::createDirAll($parent);
                } catch (ToolingError $error) {
                    throw new ToolingError("cannot create {$parent}: {$error->getMessage()}");
                }
            }
            if (is_dir($source)) {
                try {
                    Fs::createDirAll($destination);
                } catch (ToolingError $error) {
                    throw new ToolingError("cannot create {$destination}: {$error->getMessage()}");
                }
                $this->copyDirectory($source, $destination, $relative);
            } else {
                try {
                    Fs::copy($source, $destination);
                } catch (ToolingError $error) {
                    throw new ToolingError("cannot copy {$source}: {$error->getMessage()}");
                }
            }
        }
    }

    /** @throws ToolingError */
    private function copyDirectory(string $source, string $destination, string $relative): void
    {
        try {
            $canonical = Path::canonicalize($source);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot resolve {$source}: {$error->getMessage()}");
        }
        if (Path::startsWith($canonical, $this->buildOutput)) {
            return;
        }
        if (isset($this->active[$canonical])) {
            throw new ToolingError("bundle symlink cycle detected at {$source}");
        }
        $this->active[$canonical] = true;
        try {
            try {
                $names = Fs::readDir($source);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot read {$source}: {$error->getMessage()}");
            }
            foreach ($names as $name) {
                $path = Path::join($source, $name);
                $childRelative = Path::join($relative, $name);
                if (self::excludedPath($childRelative, $this->excludes)) {
                    continue;
                }
                $target = Path::join($destination, $name);
                if (is_link($path)) {
                    $this->copyProjectSymlink($path, $target, $childRelative);
                } elseif (is_dir($path)) {
                    try {
                        $resolved = Path::canonicalize($path);
                    } catch (ToolingError $error) {
                        throw new ToolingError("cannot resolve {$path}: {$error->getMessage()}");
                    }
                    if (Path::startsWith($resolved, $this->buildOutput) || self::cacheDirectory($path)) {
                        continue;
                    }
                    try {
                        Fs::createDir($target);
                    } catch (ToolingError $error) {
                        throw new ToolingError("cannot create {$target}: {$error->getMessage()}");
                    }
                    $this->copyDirectory($path, $target, $childRelative);
                } elseif (is_file($path)) {
                    try {
                        Fs::copy($path, $target);
                    } catch (ToolingError $error) {
                        throw new ToolingError("cannot copy {$path}: {$error->getMessage()}");
                    }
                } else {
                    throw new ToolingError("unsupported project file type: {$path}");
                }
            }
        } finally {
            unset($this->active[$canonical]);
        }
    }

    /**
     * Where the packages of `vendor/composer/installed.json` really are:
     * each `install-path` must name a folder below the project's `vendor/`.
     *
     * @return list<string>
     */
    private static function composerPackageRoots(string $sourceRoot): array
    {
        $vendor = Path::join($sourceRoot, 'vendor');
        $composer = Path::join($vendor, 'composer');
        $source = @file_get_contents(Path::join($composer, 'installed.json'));
        error_clear_last();
        if ($source === false) {
            return [];
        }
        try {
            $document = Json::decode($source);
        } catch (JsonException) {
            return [];
        }
        $packages = $document instanceof JsonObject ? $document->get('packages') : null;
        if (!is_array($packages)) {
            $packages = is_array($document) ? $document : [];
        }
        $roots = [];
        foreach ($packages as $package) {
            $installPath = $package instanceof JsonObject ? $package->get('install-path') : null;
            if (!is_string($installPath)) {
                continue;
            }
            $location = Path::components($composer);
            $valid = true;
            foreach (Path::components($installPath) as $index => $component) {
                if ($component === '..') {
                    if (count($location) > 1 || !Path::isAbsolute($location[0] ?? '')) {
                        array_pop($location);
                    }
                } elseif ($component === '.') {
                    continue;
                } elseif ($index === 0 && Path::isAbsolute($component)) {
                    $valid = false;
                    break;
                } else {
                    $location[] = $component;
                }
            }
            if (!$valid) {
                continue;
            }
            $first = array_shift($location);
            $path = $first ?? '';
            foreach ($location as $component) {
                $path = Path::join($path, $component);
            }
            $below = Path::stripPrefix($path, $vendor);
            if ($below === null) {
                continue;
            }
            $names = Path::components($below);
            if (count($names) < 2 || $names[0] === 'composer') {
                continue;
            }
            $resolved = @realpath($path);
            if ($resolved !== false && file_exists($path)) {
                $roots[] = $resolved;
            }
        }
        return $roots;
    }

    /**
     * A bundle has no links: what a link points at is copied in its place.
     *
     * @throws ToolingError
     */
    private function copyProjectSymlink(string $source, string $destination, string $relative): void
    {
        try {
            $canonical = Path::canonicalize($source);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot resolve symlink {$source}: {$error->getMessage()}");
        }
        $composerPackage = false;
        if (Path::startsWith($relative, 'vendor')) {
            foreach ($this->composerPackages as $package) {
                if (Path::startsWith($canonical, $package)) {
                    $composerPackage = true;
                    break;
                }
            }
        }
        if (!Path::startsWith($canonical, $this->sourceRoot) && !$composerPackage) {
            throw new ToolingError("bundle symlink escapes the project: {$source} -> {$canonical}; only links below vendor/ into a package listed in vendor/composer/installed.json may point outside it");
        }
        if (Path::startsWith($canonical, $this->buildOutput)) {
            throw new ToolingError("bundle symlink points into the build output: {$source}");
        }
        if (is_dir($canonical)) {
            try {
                Fs::createDir($destination);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot create {$destination}: {$error->getMessage()}");
            }
            $this->copyDirectory($canonical, $destination, $relative);
        } elseif (is_file($canonical)) {
            try {
                Fs::copy($canonical, $destination);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot materialize {$source}: {$error->getMessage()}");
            }
        } else {
            throw new ToolingError("unsupported project symlink: {$source}");
        }
    }

    /**
     * Removes what only makes sense on the build machine: `path`
     * repositories and the local locations Composer recorded for them.
     *
     * @throws ToolingError
     */
    private static function sanitizeComposerMetadata(string $project): void
    {
        $manifestPath = Path::join($project, 'composer.json');
        if (is_file($manifestPath)) {
            $manifest = self::readJsonObject($manifestPath);
            $repositories = $manifest->get('repositories');
            if (is_array($repositories)) {
                $kept = array_values(array_filter($repositories, static fn (mixed $repository): bool => !($repository instanceof JsonObject && $repository->get('type') === 'path')));
                if ($kept === []) {
                    $manifest->remove('repositories');
                } else {
                    $manifest->set('repositories', $kept);
                }
            }
            self::writeJsonObject($manifestPath, $manifest);
        }
        $lockPath = Path::join($project, 'composer.lock');
        if (!is_file($lockPath)) {
            return;
        }
        $lock = self::readJsonObject($lockPath);
        foreach (['packages', 'packages-dev'] as $key) {
            $packages = $lock->get($key);
            if (!is_array($packages)) {
                continue;
            }
            foreach ($packages as $package) {
                if (!$package instanceof JsonObject) {
                    continue;
                }
                $dist = $package->get('dist');
                if ($dist instanceof JsonObject && $dist->get('type') === 'path') {
                    $package->remove('dist');
                    $package->remove('transport-options');
                }
            }
        }
        self::writeJsonObject($lockPath, $lock);
    }

    /** @throws ToolingError */
    private static function readJsonObject(string $path): JsonObject
    {
        try {
            $source = Fs::read($path);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot read {$path}: {$error->getMessage()}");
        }
        try {
            $document = Json::decode($source);
        } catch (JsonException $error) {
            throw new ToolingError("{$path} is not valid JSON: {$error->getMessage()}");
        }
        if (!$document instanceof JsonObject) {
            throw new ToolingError("{$path} must contain a JSON object");
        }
        return $document;
    }

    /** @throws ToolingError */
    private static function writeJsonObject(string $path, JsonObject $object): void
    {
        $object = clone $object;
        $object->sorted = true;
        try {
            Fs::write($path, Json::encode($object)."\n");
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write {$path}: {$error->getMessage()}");
        }
    }

    /**
     * Whether a path stays out of the bundle: version control, build
     * output, secrets, the host's development state, development-only trees
     * inside vendored packages, and what the manifest excludes.
     *
     * @param list<string> $configured
     */
    public static function excludedPath(string $relative, array $configured): bool
    {
        $names = Path::names($relative);
        $vendorDepth = array_search('vendor', $names, true);
        $after = $vendorDepth === false ? [] : array_slice($names, $vendorDepth + 1);
        $nestedPackageVendor = in_array('vendor', $after, true);
        $developmentTree = array_intersect($after, ['benches', 'benchmarks', 'crates', 'docs', 'examples', 'tests']) !== [];
        $default = false;
        foreach ($names as $name) {
            if (in_array($name, ['.git', '.pam', '.pam-desktop', '.pamignore', 'dist', 'node_modules', 'target', 'target-hostnative', '.env', '.ssh', '.aws', '.gnupg', '.netrc', '.npmrc', '.pypirc'], true)
                || str_starts_with($name, '.env.')) {
                $default = true;
                break;
            }
        }
        // Composer's credentials (`auth.json` beside composer.json) never ship.
        $credentials = $vendorDepth === false && Path::fileName($relative) === 'auth.json';
        if ($default || $credentials || $nestedPackageVendor || $developmentTree) {
            return true;
        }
        foreach ($configured as $excluded) {
            if (Path::startsWith($relative, $excluded)) {
                return true;
            }
        }
        return false;
    }

    /** A directory a tool marked as disposable cache with a `CACHEDIR.TAG`. */
    public static function cacheDirectory(string $directory): bool
    {
        $signature = 'Signature: 8a477f597d28d172789f06886806bc55';
        $tag = Path::join($directory, 'CACHEDIR.TAG');
        if (!is_file($tag)) {
            return false;
        }
        $file = @fopen($tag, 'rb');
        if ($file === false) {
            return false;
        }
        $head = fread($file, strlen($signature));
        fclose($file);
        return $head === $signature;
    }

    // ---- binaries and libraries ---------------------------------------------

    /** @throws ToolingError */
    public static function copyBinary(string $source, string $destination): void
    {
        try {
            Fs::copy($source, $destination);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot copy {$source} to {$destination}: {$error->getMessage()}");
        }
        self::makeExecutable($destination);
    }

    /**
     * The shared libraries of `objects` outside the base system ABI, by file name.
     *
     * @param list<string> $objects
     * @return array<string, string>
     * @throws ToolingError
     */
    private static function linuxLibraries(array $objects, ?string $search): array
    {
        $libraries = [];
        foreach ($objects as $object) {
            foreach (self::runtimeLibraries($object, $search) as $library) {
                $name = Path::fileName($library) ?? throw new ToolingError("runtime library has no file name: {$library}");
                $existing = $libraries[$name] ?? null;
                $libraries[$name] = $library;
                if ($existing !== null && $existing !== $library) {
                    throw new ToolingError("runtime library name conflict for {$name}: {$existing} and {$library}");
                }
            }
        }
        uksort($libraries, static fn (string|int $left, string|int $right): int => strcmp((string) $left, (string) $right));
        return $libraries;
    }

    /**

     * @param array<string, string> $libraries

     * @throws ToolingError

     */
    private static function copyLibraries(array $libraries, string $destination): void
    {
        if ($libraries === []) {
            return;
        }
        try {
            Fs::createDirAll($destination);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot create {$destination}: {$error->getMessage()}");
        }
        foreach ($libraries as $name => $source) {
            try {
                Fs::copy($source, Path::join($destination, (string) $name));
            } catch (ToolingError $error) {
                throw new ToolingError("cannot bundle {$source}: {$error->getMessage()}");
            }
        }
    }

    /**
     * A PAM installation links `pam` to `pam-run`, and ships `bin/php`: both
     * start its `bin/pam`. The bundle ships the binary.
     */
    public static function pamBinary(string $php): string
    {
        $real = Path::withFileName($php, 'pam');
        $name = Path::fileName($php);
        $launcher = false;
        if ($name === 'pam-run' || $name === 'php') {
            $script = @file_get_contents($php);
            error_clear_last();
            $launcher = is_string($script) && str_starts_with($script, '#!') && str_contains($script, 'bin/pam"');
        }
        return ($launcher && is_file($real)) ? $real : $php;
    }

    /** @throws ToolingError */
    private static function copyAdjacentLibraries(string $binary, string $destination, string $extension): void
    {
        $parent = Path::parent($binary);
        if ($parent !== null) {
            self::copyLibrariesIn($parent, $destination, $extension);
        }
    }

    /**
     * The DLLs beside `images[0]` that the images load, directly or through one another.
     *
     * @param list<string> $images
     * @throws ToolingError
     */
    private static function copyWindowsLibraries(array $images, string $destination): void
    {
        $parent = Path::parent($images[0] ?? '');
        if ($parent === null) {
            return;
        }
        $needed = PeImports::neededLibraries($parent, $images);
        if ($needed === null) {
            self::copyLibrariesIn($parent, $destination, 'dll');
            return;
        }
        // A host built with the GNU toolchain loads the WebView2 loader as a DLL.
        if (PeImports::misses($parent, $images, 'WebView2Loader.dll')) {
            throw new ToolingError("{$images[0]} loads WebView2Loader.dll, which is not beside it: build the host with the MSVC toolchain, or copy WebView2Loader.dll (webview2-com-sys, x64) next to it");
        }
        foreach ($needed as $library) {
            $name = Path::fileName($library) ?? throw new ToolingError('a library has no file name');
            self::copyBinary($library, Path::join($destination, $name));
        }
        // The Visual C++ runtime the official PHP is built with ships beside PHP.
        $systemRoot = getenv('SystemRoot');
        $system = Path::join(is_string($systemRoot) && $systemRoot !== '' ? $systemRoot : 'C:\\Windows', 'System32');
        foreach (PeImports::missingVcRuntime($parent, $images) as $name) {
            $source = Path::join($system, $name);
            if (!is_file($source)) {
                throw new ToolingError("{$images[0]} needs {$name}, which is neither beside it nor in {$system}: install the Visual C++ Redistributable 2015-2022 (x64) on the build machine");
            }
            self::copyBinary($source, Path::join($destination, $name));
        }
    }

    /**

     * The libraries of a PHP runtime: beside the binary, and in `../lib`.

     * @throws ToolingError

     */
    private static function copyRuntimeLibraries(string $binary, string $destination): void
    {
        self::copyAdjacentLibraries($binary, $destination, 'dylib');
        $root = Path::parent($binary);
        $root = $root === null ? null : Path::parent($root);
        $lib = $root === null ? null : Path::join($root, 'lib');
        if ($lib !== null && is_dir($lib)) {
            self::copyLibrariesIn($lib, $destination, 'dylib');
        }
    }

    /** @throws ToolingError */
    private static function copyLibrariesIn(string $parent, string $destination, string $extension): void
    {
        try {
            $names = Fs::readDir($parent);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot inspect the runtime directory {$parent}: {$error->getMessage()}");
        }
        foreach ($names as $name) {
            $path = Path::join($parent, $name);
            $found = Path::extension($path);
            if ($found === null || strcasecmp($found, $extension) !== 0 || !is_file($path)) {
                continue;
            }
            try {
                Fs::createDirAll($destination);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot create {$destination}: {$error->getMessage()}");
            }
            try {
                Fs::copy($path, Path::join($destination, $name));
            } catch (ToolingError $error) {
                throw new ToolingError("cannot bundle {$path}: {$error->getMessage()}");
            }
        }
    }

    /**
     * The libraries `ldd` lists for a binary, also looking in `search`
     * before the system paths.
     *
     * @return list<string>
     * @throws ToolingError
     */
    private static function runtimeLibraries(string $binary, ?string $search): array
    {
        $environment = [];
        if ($search !== null) {
            $paths = [$search];
            $current = getenv('LD_LIBRARY_PATH');
            if (is_string($current)) {
                $paths = [...$paths, ...explode(':', $current)];
            }
            $environment['LD_LIBRARY_PATH'] = implode(':', $paths);
        }
        try {
            $output = Process::output(['ldd', $binary], $environment);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot inspect {$binary} with ldd: {$error->getMessage()}");
        }
        $stdout = Rust::lossy($output['stdout']);
        $stderr = Rust::lossy($output['stderr']);
        $diagnostics = "{$stdout}\n{$stderr}";
        if (!Process::success($output) && (str_contains($diagnostics, 'not a dynamic executable') || str_contains($diagnostics, 'statically linked'))) {
            return [];
        }
        if (!Process::success($output)) {
            throw new ToolingError("ldd failed for {$binary}: {$diagnostics}");
        }
        $result = [];
        foreach (self::lines($stdout) as $line) {
            if (str_contains($line, 'not found')) {
                throw new ToolingError("a runtime dependency is missing for {$binary}: ".Rust::trim($line));
            }
            $arrow = strpos($line, '=>');
            if ($arrow !== false) {
                $words = preg_split('/\s+/', trim(substr($line, $arrow + 2))) ?: [];
                $candidate = ($words[0] ?? '') === '' ? null : $words[0];
            } else {
                $candidate = null;
                foreach (preg_split('/\s+/', trim($line)) ?: [] as $word) {
                    if (str_starts_with($word, '/')) {
                        $candidate = $word;
                        break;
                    }
                }
            }
            if ($candidate === null) {
                continue;
            }
            $name = Path::fileName($candidate);
            if ($name === null) {
                continue;
            }
            if (is_file($candidate) && !self::systemAbiLibrary($name)) {
                $result[] = $candidate;
            }
        }
        return $result;
    }

    /**

     * `str::lines`: split on `\n`, a trailing `\r` removed, no last empty line.

     * @return list<string>

     */
    private static function lines(string $text): array
    {
        if ($text === '') {
            return [];
        }
        $lines = explode("\n", $text);
        if (end($lines) === '') {
            array_pop($lines);
        }
        return array_map(static fn (string $line): string => str_ends_with($line, "\r") ? substr($line, 0, -1) : $line, $lines);
    }

    private static function systemAbiLibrary(string $name): bool
    {
        foreach (['ld-linux', 'libc.so', 'libdl.so', 'libm.so', 'libpthread.so', 'libresolv.so', 'librt.so', 'libutil.so', 'libnss_'] as $prefix) {
            if (str_starts_with($name, $prefix)) {
                return true;
            }
        }
        return false;
    }

    /** Libraries of the desktop platform the host is built on: they come from the system. */
    private static function platformRoot(string $name): bool
    {
        foreach (['libgtk-4.', 'libadwaita-1.', 'libwebkitgtk-', 'libjavascriptcoregtk-', 'libgst', 'libglib-2.0.', 'libgobject-2.0.', 'libgio-2.0.', 'libgmodule-2.0.'] as $prefix) {
            if (str_starts_with($name, $prefix)) {
                return true;
            }
        }
        return false;
    }

    /**
     * The platform libraries among `libraries` and everything they depend on.
     *
     * @param array<string, string> $libraries
     * @return array<string, true>
     * @throws ToolingError
     */
    private static function platformLibraries(array $libraries): array
    {
        $platform = [];
        foreach ($libraries as $name => $path) {
            $name = (string) $name;
            if (!self::platformRoot($name) || isset($platform[$name])) {
                continue;
            }
            $platform[$name] = true;
            foreach (self::runtimeLibraries($path, null) as $dependency) {
                $dependencyName = Path::fileName($dependency);
                if ($dependencyName !== null) {
                    $platform[$dependencyName] = true;
                }
            }
        }
        return $platform;
    }

    /**
     * The packages that provide the platform libraries the host links
     * against, and WebKitGTK when the application shows web pages.
     *
     * @param list<string|int> $libraries
     * @return array{debian: list<string>, rpm: list<string>}
     */
    private static function systemDependencies(array $libraries, bool $webView): array
    {
        $links = static function (string $prefix) use ($libraries): bool {
            foreach ($libraries as $name) {
                if (str_starts_with((string) $name, $prefix)) {
                    return true;
                }
            }
            return false;
        };
        $debian = ['libc6'];
        $rpm = ['glibc'];
        if ($links('libgtk-4.')) {
            [$debian[], $rpm[]] = ['libgtk-4-1', 'gtk4'];
        }
        if ($links('libadwaita-1.')) {
            [$debian[], $rpm[]] = ['libadwaita-1-0', 'libadwaita'];
        }
        if ($webView) {
            [$debian[], $rpm[]] = ['libwebkitgtk-6.0-4', 'webkitgtk6.0'];
        }
        // GTK plays media through GStreamer, which needs its plugins at run time.
        if ($links('libgst')) {
            array_push($debian, 'gstreamer1.0-plugins-base', 'gstreamer1.0-plugins-good');
            array_push($rpm, 'gstreamer1-plugins-base', 'gstreamer1-plugins-good');
        }
        return ['debian' => $debian, 'rpm' => $rpm];
    }

    /** Whether a source file of the application names the `WebView` element. */
    private static function usesWebView(string $project): bool
    {
        return self::searchWebView($project, 0);
    }

    private static function searchWebView(string $directory, int $depth): bool
    {
        try {
            $names = Fs::readDir($directory);
        } catch (ToolingError) {
            return false;
        }
        foreach ($names as $name) {
            $path = Path::join($directory, $name);
            if (is_link($path)) {
                continue;
            }
            if (is_dir($path)) {
                if (!in_array($name, ['vendor', 'node_modules', '.git'], true) && $depth < 24 && self::searchWebView($path, $depth + 1)) {
                    return true;
                }
            } elseif (is_file($path) && in_array(Path::extension($path), ['php', 'pam'], true)) {
                $source = @file_get_contents($path);
                error_clear_last();
                if (is_string($source) && str_contains($source, 'WebView')) {
                    return true;
                }
            }
        }
        return false;
    }

    // ---- scripts ----------------------------------------------------------------

    /**

     * `value` inside a double-quoted shell word.

     * @throws ToolingError

     */
    private static function shellDoubleQuoted(string $value): string
    {
        if (strpbrk($value, "\n\r\0") !== false) {
            throw new ToolingError('path '.Rust::debug($value).' cannot be used in a launcher');
        }
        return (string) preg_replace('/(["\\\\$`])/', '\\\\$1', $value);
    }

    private function libraryPathVariable(): string
    {
        return $this->platform->macos() ? 'DYLD_LIBRARY_PATH' : 'LD_LIBRARY_PATH';
    }

    /**

     * The launcher: finds the bundle through links, points the host at the bundled PHP.

     * @throws ToolingError

     */
    private function launcherScript(string $project): string
    {
        return str_replace(
            ['@LIBRARY_PATH@', '@PHP@', '@PROJECT@'],
            [$this->libraryPathVariable(), BundleManifest::PHP_WRAPPER, self::shellDoubleQuoted($project)],
            self::LAUNCHER,
        );
    }

    /**

     * Starts the bundled PHP with its own libraries and configuration.

     * @throws ToolingError

     */
    private function phpWrapper(PhpRuntime $runtime): string
    {
        $arguments = '';
        foreach ($runtime->arguments as $argument) {
            if (preg_match('//u', $argument) !== 1) {
                throw new ToolingError('the PHP runtime arguments must be valid UTF-8');
            }
            $arguments .= '"'.self::shellDoubleQuoted($argument).'" ';
        }
        $replacements = [
            '@LIBRARY_PATH@' => $this->libraryPathVariable(),
            '@EXTENSION_DIR@' => BundleManifest::PHP_EXTENSION_DIR_VARIABLE,
            '@INI@' => BundleManifest::PHP_INI,
            '@EXTENSIONS@' => BundleManifest::PHP_EXTENSIONS,
            '@LIB@' => BundleManifest::PHP_LIB,
            '@BIN@' => BundleManifest::PHP_BIN,
            '@PHP@' => self::shellDoubleQuoted($runtime->fileName),
            '@ARGUMENTS@' => $arguments,
        ];
        $script = self::PHP_WRAPPER_SCRIPT;
        foreach ($replacements as $from => $to) {
            $script = str_replace($from, $to, $script);
        }
        return $script;
    }

    /** @throws ToolingError */
    public static function writeScript(string $path, string $script): void
    {
        try {
            Fs::write($path, $script);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write {$path}: {$error->getMessage()}");
        }
        self::makeExecutable($path);
    }

    /**

     * `install.sh` and `uninstall.sh` of the portable bundle.

     * @throws ToolingError

     */
    private static function writePortableScripts(string $bundle, Application $application, string $icon): void
    {
        [$theme, $extension] = Installers::iconTheme($icon);
        foreach (['install.sh' => self::PORTABLE_INSTALLER, 'uninstall.sh' => self::PORTABLE_UNINSTALLER] as $name => $template) {
            $script = str_replace(
                ['@APP_ID@', '@EXECUTABLE@', '@ICON_THEME@', '@ICON_EXTENSION@'],
                [$application->identifier, $application->executable(), $theme, $extension],
                $template,
            );
            self::writeScript(Path::join($bundle, $name), $script);
        }
    }

    // ---- small helpers ----------------------------------------------------------

    /**

     * `SOURCE_DATE_EPOCH`, the timestamp of every archived file; zero by default.

     * @throws ToolingError

     */
    public static function sourceDateEpoch(): int
    {
        $value = getenv('SOURCE_DATE_EPOCH');
        if ($value === false) {
            return 0;
        }
        $digits = str_starts_with($value, '+') ? substr($value, 1) : $value;
        $trimmed = ltrim($digits, '0');
        if (preg_match('/^[0-9]+$/D', $digits) !== 1 || strlen($trimmed) > 19 || ($trimmed !== '' && (strlen($trimmed) === 19 && strcmp($trimmed, (string) PHP_INT_MAX) > 0))) {
            throw new ToolingError('SOURCE_DATE_EPOCH must be an unsigned integer');
        }
        return (int) $digits;
    }

    /**

     * @param array{root: string} $project

     * @param array{output: ?string} $options

     * @throws ToolingError

     */
    private static function outputDirectory(array $project, array $options): string
    {
        $path = $options['output'] ?? Path::join($project['root'], 'dist');
        try {
            Fs::createDirAll($path);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot create the output directory {$path}: {$error->getMessage()}");
        }
        try {
            return Path::canonicalize($path);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot resolve the output directory {$path}: {$error->getMessage()}");
        }
    }

    /** @throws ToolingError */
    private static function validatedBinary(string $path, string $label): string
    {
        try {
            $resolved = Path::canonicalize($path);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot resolve the {$label} {$path}: {$error->getMessage()}");
        }
        if (!is_file($resolved)) {
            throw new ToolingError("the {$label} is not a file: {$resolved}");
        }
        return $resolved;
    }

    /**

     * A program given as a path, or as a name to look up on `PATH`.

     * @throws ToolingError

     */
    private static function resolveExecutable(string $program, string $searchPath): string
    {
        if (Path::isAbsolute($program) || count(Path::components($program)) > 1) {
            // Not resolved further: the bundle names the runtime as it was found.
            if (is_file($program)) {
                return $program;
            }
            throw new ToolingError("the PHP runtime {$program} is not a file");
        }
        foreach (explode(PATH_SEPARATOR, $searchPath) as $directory) {
            $candidate = Path::join($directory, $program);
            if (is_file($candidate)) {
                return $candidate;
            }
        }
        throw new ToolingError("cannot find {$program} on PATH; install PHP or set PAM_DESKTOP_PHP");
    }

    /** @throws ToolingError */
    private static function makeExecutable(string $path): void
    {
        if (DIRECTORY_SEPARATOR === '\\') {
            return;
        }
        try {
            Fs::setMode($path, 0755);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot mark {$path} executable: {$error->getMessage()}");
        }
    }
}
