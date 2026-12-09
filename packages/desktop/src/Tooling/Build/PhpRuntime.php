<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Build;

use Pam\Desktop\Tooling\Json\Json;
use Pam\Desktop\Tooling\Json\JsonException;
use Pam\Desktop\Tooling\Json\JsonObject;
use Pam\Desktop\Tooling\Support\Path;
use Pam\Desktop\Tooling\Support\Platform;
use Pam\Desktop\Tooling\Support\Process;
use Pam\Desktop\Tooling\Support\Rust;
use Pam\Desktop\Tooling\Support\ToolingError;

/**
 * The PHP that runs the application and the shared extensions it ships
 * with, as the build machine's PHP reports them.
 */
final class PhpRuntime
{
    /** `ExtensionChoice`: the ones the application refers to (and those listed next to `auto`). */
    public const USED = 'used';
    /** Every shared extension (`"all"`). */
    public const ALL = 'all';
    /** Exactly the listed ones. */
    public const LISTED = 'listed';

    /**
     * @param list<string> $arguments what the host passes before the worker (`exec` for `pam`)
     * @param list<array{string, string}> $extensions `[name, file]` of the shared extensions to ship, in load order
     * @param list<string>|null $pinned extensions kept even when unused; `null` when the set is not reduced
     */
    public function __construct(
        public string $binary,
        /** How PHP was found: what answers the build's questions. */
        public string $launcher,
        /** `php`, `php.exe` or `pam`: the name of the binary inside the bundle. */
        public string $fileName,
        public array $arguments,
        public string $version,
        public array $extensions,
        public ?array $pinned,
    ) {
    }

    /**
     * `extensions` of the manifest: absent, or a list that may hold `auto` and `all`.
     *
     * @param list<string>|null $extensions
     * @return array{string, list<string>}
     */
    public static function choice(?array $extensions): array
    {
        if ($extensions === null) {
            return [self::USED, []];
        }
        if (in_array('all', $extensions, true)) {
            return [self::ALL, []];
        }
        if (in_array('auto', $extensions, true)) {
            return [self::USED, $extensions];
        }
        return [self::LISTED, $extensions];
    }

    /**

     * @param array{string, list<string>} $choice

     * @return list<string>

     */
    private static function listed(array $choice): array
    {
        return array_values(array_filter($choice[1], static fn (string $name): bool => $name !== 'auto'));
    }

    /**
     * Asks the runtime for its version and extensions. A runtime that does
     * not answer (`pam`, a static build) is shipped as a single binary.
     *
     * @param list<string> $arguments
     * @param array{string, list<string>} $choice
     * @throws ToolingError
     */
    public static function probe(Platform $platform, string $binary, string $launcher, string $fileName, array $arguments, array $choice): self
    {
        if ($platform->windows() && $arguments !== []) {
            throw new ToolingError("{$binary} needs arguments the bundled launcher cannot pass on Windows; set PAM_DESKTOP_PHP to a php.exe");
        }
        $runtime = new self($binary, $launcher, $fileName, $arguments, 'unknown', [], $choice[0] === self::USED ? self::listed($choice) : null);
        $probe = "echo json_encode(['version' => PHP_VERSION, 'extensionDir' => ini_get('extension_dir'), 'extensions' => get_loaded_extensions()]);";
        // Asked through the launcher, from a neutral directory.
        try {
            $answer = Process::output([$launcher, '-r', $probe], [], self::temporaryDirectory());
        } catch (ToolingError) {
            $answer = null;
        }
        // On Windows PHP is always the official php.exe, which answers.
        if ($platform->windows() && $answer !== null && !Process::success($answer)) {
            $line = 'no output';
            foreach ([...preg_split('/\r?\n/', $answer['stderr']) ?: [], ...preg_split('/\r?\n/', $answer['stdout']) ?: []] as $candidate) {
                if (Rust::trim($candidate) !== '') {
                    $line = Rust::trim($candidate);
                    break;
                }
            }
            throw new ToolingError("{$binary} does not start: {$line}. Install the Visual C++ Redistributable 2015-2022 (x64), https://aka.ms/vs/17/release/vc_redist.x64.exe");
        }
        $document = null;
        if ($answer !== null && Process::success($answer)) {
            try {
                $document = Json::decode($answer['stdout']);
            } catch (JsonException) {
                $document = null;
            }
        }
        if ($document === null) {
            // `pam --version` ends in its version; other runtimes stay unknown.
            if ($arguments !== [] && ($version = self::binaryVersion($binary)) !== null) {
                $runtime->version = $version;
            }
            return $runtime;
        }
        $get = static fn (string $key): mixed => $document instanceof JsonObject ? $document->get($key) : null;
        if (is_string($version = $get('version'))) {
            $runtime->version = $version;
        }
        $directory = is_string($directory = $get('extensionDir')) ? $directory : '';
        $loaded = [];
        foreach (is_array($names = $get('extensions')) ? $names : [] as $name) {
            if (is_string($name)) {
                $loaded[] = strtolower($name);
            }
        }
        // A PAM runtime (`pam exec`) keeps its shared extensions in
        // `lib/php/extensions` and loads each one by its full path. The
        // extension_dir it reports is the default its PHP was compiled with
        // (/usr/lib/php/<api> in the Debian layout), where a distribution's
        // PHP keeps its own builds: never take an extension from there. PAM's
        // own `bin/php`, named by PAM_DESKTOP_PHP, takes no `exec` but is a
        // PAM runtime all the same: its installation decides.
        $installation = self::pamInstallation($binary);
        $pamRuntime = $arguments !== [] || $installation !== null;
        $root = $installation;
        if ($root === null) {
            $root = Path::parent($binary);
            $root = $root === null ? null : Path::parent($root);
        }
        $shared = static function (string $name) use ($platform, $directory, $root, $pamRuntime): ?string {
            $file = $platform->windows() ? "php_{$name}.dll" : "{$name}.so";
            $pam = $root === null ? null : Path::join($root, 'lib/php/extensions', $file);
            $candidate = Path::join($directory, $file);
            if (!$pamRuntime && $directory !== '' && is_file($candidate)) {
                return $candidate;
            }
            return ($pam !== null && is_file($pam)) ? $pam : null;
        };
        // Loaded extensions first, in the order PHP sorted their dependencies.
        $listed = self::listed($choice);
        $names = $choice[0] === self::LISTED ? array_values(array_filter($loaded, static fn (string $name): bool => in_array($name, $listed, true))) : $loaded;
        foreach ($listed as $name) {
            if (!in_array($name, $loaded, true)) {
                $names[] = $name;
            }
        }
        foreach ($names as $name) {
            $path = $shared($name);
            if ($path !== null) {
                $runtime->extensions[] = [$name, $path];
            } elseif (!in_array($name, $loaded, true)) {
                throw new ToolingError('the PHP extension '.Rust::debug($name)." is not available in {$binary}");
            }
        }
        return $runtime;
    }

    /**
     * The root of the PAM installation `binary` is in: `<root>/bin/<binary>`
     * next to `<root>/share/pam/runtime/catalog.json`, as named or with its
     * links resolved (`/usr/local/bin/php` linked to `<root>/bin/php`). The
     * runtime catalog marks the installation (PAM 2.2.28 and 2.2.29 ship
     * it); a bare `share/pam` does not: on Debian and Ubuntu `/usr/share/pam`
     * is Linux-PAM's, next to the distribution's `/usr/bin/php8.5`.
     */
    private static function pamInstallation(string $binary): ?string
    {
        $real = realpath($binary);
        foreach ($real === false || $real === $binary ? [$binary] : [$binary, $real] as $path) {
            $directory = Path::parent($path);
            $root = $directory === null ? null : Path::parent($directory);
            if ($root !== null && is_file(Path::join($root, 'share/pam/runtime/catalog.json'))) {
                return $root;
            }
        }
        return null;
    }

    /** `std::env::temp_dir()`. */
    public static function temporaryDirectory(): string
    {
        $directory = getenv('TMPDIR');
        if (DIRECTORY_SEPARATOR === '/') {
            return (is_string($directory) && $directory !== '') ? $directory : '/tmp';
        }
        return sys_get_temp_dir();
    }

    /** The last word `--version` prints, as `pam` reports its version. */
    private static function binaryVersion(string $binary): ?string
    {
        try {
            $output = Process::output([$binary, '--version']);
        } catch (ToolingError) {
            return null;
        }
        if (!Process::success($output) || preg_match('//u', $output['stdout']) !== 1) {
            return null;
        }
        $words = preg_split('/[\s]+/u', Rust::trim($output['stdout'])) ?: [];
        $last = end($words);
        return ($last === false || $last === '') ? null : $last;
    }

    /** The script of `resources/build/<name>.php`, as `php -r` takes it. */
    public static function script(string $name): string
    {
        $source = (string) file_get_contents(dirname(__DIR__, 3).'/resources/build/'.$name.'.php');
        while (str_starts_with($source, '<?php')) {
            $source = substr($source, 5);
        }
        return $source;
    }

    /**
     * Precompiles the components of the bundled project into its prebuilt
     * pack. A note says why not, if not.
     */
    public function prebuildComponents(string $project): ?string
    {
        try {
            $output = Process::output([$this->launcher, '-r', self::script('prebuild_components'), '--', $project], [], self::temporaryDirectory());
        } catch (ToolingError $error) {
            return "components were not precompiled; they compile at the first launch: {$error->getMessage()}";
        }
        if (Process::success($output)) {
            return null;
        }
        return 'components were not precompiled; they compile at the first launch: '.Rust::trim(Rust::lossy($output['stderr']));
    }

    /**
     * The runtime with only the extensions the application in `app` refers
     * to, and a note about the ones left out.
     *
     * @return array{self, ?string}
     */
    public function forApplication(string $app): array
    {
        if ($this->pinned === null || $this->extensions === []) {
            return [clone $this, null];
        }
        try {
            $output = Process::output(
                [$this->launcher, '-r', self::script('extension_usage'), '--', $app, ...array_map(static fn (array $extension): string => $extension[0], $this->extensions)],
                [],
                self::temporaryDirectory(),
            );
            $answer = Process::success($output) ? Json::decode($output['stdout']) : null;
        } catch (ToolingError|JsonException) {
            $answer = null;
        }
        $used = $answer instanceof JsonObject ? $answer->get('used') : null;
        if (!is_array($used)) {
            return [clone $this, null];
        }
        $used = array_filter($used, is_string(...));
        $runtime = clone $this;
        $leftOut = [];
        $runtime->extensions = array_values(array_filter($this->extensions, function (array $extension) use ($used, &$leftOut): bool {
            $keep = in_array($extension[0], $used, true) || in_array($extension[0], (array) $this->pinned, true);
            if (!$keep) {
                $leftOut[] = $extension[0];
            }
            return $keep;
        }));
        if ($leftOut === []) {
            return [$runtime, null];
        }
        $shipped = array_map(static fn (array $extension): string => $extension[0], $runtime->extensions);
        $note = sprintf(
            'PHP extensions: shipped %s; left out, as the application does not refer to them: %s. To ship one anyway, set "extensions": ["auto", "<name>"] in pam-desktop.json (or "all").',
            $shipped === [] ? 'none' : implode(', ', $shipped),
            implode(', ', $leftOut),
        );
        return [$runtime, $note];
    }

    /** The bundled `php.ini`. */
    public function ini(): string
    {
        $ini = "expose_php=Off\ndisplay_errors=Off\nlog_errors=On\nmemory_limit=512M\n";
        if ($this->extensions !== []) {
            // A bundle does not know where it will be installed.
            $ini .= 'extension_dir="${'.BundleManifest::PHP_EXTENSION_DIR_VARIABLE."}\"\n";
            foreach ($this->extensions as [$name]) {
                $ini .= "extension={$name}\n";
            }
        }
        return $ini;
    }
}
