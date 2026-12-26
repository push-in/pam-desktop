<?php

declare(strict_types=1);

// The tooling of `pam-desktop` in PHP: `init`, `build`, `update-key`,
// `publish-update`, the Windows launcher icon and PE reading. The command
// lines and trees are compared with the Rust host by tests/tooling/parity.php;
// these are the unit tests ported from the host's modules.

use Pam\Desktop\Tooling\Build\BundleManifest;
use Pam\Desktop\Tooling\Build\Installers;
use Pam\Desktop\Tooling\Build\Packager;
use Pam\Desktop\Tooling\Build\PamInstallation;
use Pam\Desktop\Tooling\Build\PhpRuntime;
use Pam\Desktop\Tooling\Cli;
use Pam\Desktop\Tooling\Json\Json;
use Pam\Desktop\Tooling\Json\JsonException;
use Pam\Desktop\Tooling\Json\JsonObject;
use Pam\Desktop\Tooling\Manifest;
use Pam\Desktop\Tooling\Scaffold;
use Pam\Desktop\Tooling\Support\ForeignPhp;
use Pam\Desktop\Tooling\Support\Platform;
use Pam\Desktop\Tooling\Support\ToolingError;
use Pam\Desktop\Tooling\Updates\UpdateFeed;
use Pam\Desktop\Tooling\Windows\LauncherIcon;
use Pam\Desktop\Tooling\Windows\PeImage;
use Pam\Desktop\Tooling\Windows\PeImports;

$assert ??= static function (bool $condition, string $message): void {
    if (!$condition) {
        fwrite(STDERR, $message."\n");
        exit(1);
    }
};
$throws = static function (callable $run, string $message) use ($assert): void {
    try {
        $run();
    } catch (ToolingError|JsonException $error) {
        $assert($error->getMessage() === $message, "expected error '{$message}', got '{$error->getMessage()}'");
        return;
    }
    $assert(false, "expected error '{$message}'");
};
$toolingDirectory = sys_get_temp_dir().'/pam-desktop-tooling-'.getmypid();
@mkdir($toolingDirectory, 0o700, true);
$toolingRemove = static function (string $path) use (&$toolingRemove): void {
    if (is_link($path) || is_file($path)) {
        unlink($path);
    } elseif (is_dir($path)) {
        foreach (array_diff(scandir($path) ?: [], ['.', '..']) as $entry) {
            $toolingRemove("{$path}/{$entry}");
        }
        rmdir($path);
    }
};
$png = static function (int $width, ?int $height = null): string {
    $height ??= $width;
    $chunk = static fn (string $type, string $data): string => pack('N', strlen($data)).$type.$data.pack('N', crc32($type.$data));
    return "\x89PNG\r\n\x1a\n".$chunk('IHDR', pack('NNCCCCC', $width, $height, 8, 6, 0, 0, 0))
        .$chunk('IDAT', (string) gzcompress(str_repeat("\0".str_repeat("\0\0\0\xff", $width), $height))).$chunk('IEND', '');
};

// ---- JSON: the bytes serde_json writes and the errors it reports -------------
$decoded = Json::decode('{"b": [1, 2.5, -0, 1e20, 0.1, 18446744073709551615], "a": {"z": null, "y": true}, "é": "é😀"}');
$assert($decoded instanceof JsonObject, 'objects decode to JsonObject');
$assert(Json::encode($decoded, null) === '{"a":{"y":true,"z":null},"b":[1,2.5,-0.0,1e+20,0.1,18446744073709551615],"é":"é😀"}', 'keys are sorted and numbers written as serde_json does: '.Json::encode($decoded, null));
$assert(Json::encode(JsonObject::struct(['z' => 1, 'a' => [1.0, 1e15, 1e16, 1.5e-7, 0.00001]])) === "{\n  \"z\": 1,\n  \"a\": [\n    1.0,\n    1000000000000000.0,\n    1e+16,\n    1.5e-7,\n    0.00001\n  ]\n}", 'structs keep their field order; floats follow zmij');
$assert(Json::encode([], 2) === '[]' && Json::encode(new JsonObject(), 2) === '{}', 'empty containers stay on one line');
$assert(Json::encode("\x01\"\\/\u{7f}", null) === '"\u0001\"\\\\/'."\u{7f}".'"', 'control characters are escaped, slashes are not');
$throws(static fn () => Json::decode(''), 'EOF while parsing a value at line 1 column 0');
$throws(static fn () => Json::decode('{"a": 1,}'), 'trailing comma at line 1 column 9');
$throws(static fn () => Json::decode('[1, 2'), 'EOF while parsing a list at line 1 column 5');
$throws(static fn () => Json::decode("{\n  \"a\" 1}"), 'expected `:` at line 2 column 7');
$throws(static fn () => Json::decode('nul'), 'EOF while parsing a value at line 1 column 3');
$throws(static fn () => Json::decode('{} x'), 'trailing characters at line 1 column 4');
$throws(static fn () => Json::decode(str_repeat('[', 129)), 'recursion limit exceeded at line 1 column 128');

// ---- init ----------------------------------------------------------------------
$assert(Scaffold::slug('My Notes App') === 'my-notes-app' && Scaffold::slug('123 go') === 'go' && Scaffold::slug('---') === 'app', 'slugs are identifier segments');
$assert(Scaffold::parse(['dir', '--name', 'N', '--id', 'com.x.y']) === ['directory' => 'dir', 'name' => 'N', 'id' => 'com.x.y'], 'init parses its options');
$throws(static fn () => Scaffold::parse(['--name']), "--name needs a value\n".Scaffold::USAGE);
$throws(static fn () => Scaffold::parse(['a', 'b']), Scaffold::USAGE);
$project = "{$toolingDirectory}/init/Hello World";
$lines = Scaffold::init(['directory' => $project, 'name' => null, 'id' => null], dirname(__DIR__).'/resources/skeleton', '2.3');
$assert($lines[0] === '[new]  pam-desktop.json' && end($lines) === 'next: composer install, then pam desktop dev', 'init reports each file');
$manifest = Json::decode((string) file_get_contents("{$project}/pam-desktop.json"));
$assert($manifest instanceof JsonObject && $manifest->get('applicationId') === 'com.example.hello-world' && $manifest->get('name') === 'Hello World', 'init derives the identity from the folder');
$assert(str_contains((string) file_get_contents("{$project}/composer.json"), '"pushinbr/pam-desktop": "^2.3"'), 'the skeleton requires this version');
$again = Scaffold::init(['directory' => $project, 'name' => null, 'id' => null], dirname(__DIR__).'/resources/skeleton', '2.3');
$assert($again[0] === '[kept] pam-desktop.json', 'init keeps what exists');

// ---- the manifest ----------------------------------------------------------------
$write = static function (string $directory, array $document) use ($toolingDirectory): string {
    $path = "{$toolingDirectory}/{$directory}";
    @mkdir($path, 0o700, true);
    file_put_contents("{$path}/pam-desktop.json", json_encode($document));
    return $path;
};
$application = Manifest::read($write('manifest-ok', ['applicationId' => 'com.example.app', 'name' => 'App', 'version' => 2, 'urlSchemes' => ['app-link']]))->application();
$assert($application->version === '2' && $application->publisher === 'App' && $application->category === 'utility' && $application->executable() === 'app', 'shipping fills defaults');
$assert($application->urlSchemes === ['app-link'], 'url schemes are kept');
// A decimal version or build loses its trailing zeros in JSON (1.10 is 1.1):
// refused, while a whole number keeps its digits (push-in/pam-team#267).
foreach (['version' => ['1.10', '1.1'], 'build' => ['2.0', '2.0']] as $numberKey => [$numberText, $numberShown]) {
    $numberProject = "{$toolingDirectory}/manifest-decimal-{$numberKey}";
    @mkdir($numberProject, 0o700, true);
    file_put_contents("{$numberProject}/pam-desktop.json", "{\"applicationId\": \"com.example.app\", \"name\": \"App\", \"{$numberKey}\": {$numberText}}\n");
    $throws(static fn () => Manifest::read($numberProject)->application(), "{$numberKey} must be a string, not the number {$numberShown}: quote it (\"1.10\" stays 1.10, the number 1.10 reads as 1.1)");
}
$throws(static fn () => Manifest::read($write('manifest-version-bool', ['applicationId' => 'com.example.app', 'name' => 'App', 'version' => true]))->application(), 'version must be a string or a whole number');
$assert(Manifest::read($write('manifest-version-text', ['applicationId' => 'com.example.app', 'name' => 'App', 'version' => '1.10', 'build' => 42]))->application()->version === '1.10', 'a quoted version keeps its digits');
$throws(static fn () => Manifest::read($write('manifest-id', ['applicationId' => 'App', 'name' => 'X']))->application(), 'applicationId "App" must be a lowercase reverse-DNS name of at most 155 bytes whose segments begin with a letter and contain letters, digits or dashes');
$throws(static fn () => Manifest::read($write('manifest-https', ['applicationId' => 'com.example.app', 'name' => 'X', 'updates' => ['endpoint' => 'http://example.com/a', 'publicKey' => str_repeat('a', 64)]]))->application(), 'updates.endpoint must be an HTTPS URL without credentials or fragment');

// ---- update keys and feeds ------------------------------------------------------------
$key = "{$toolingDirectory}/feed/update.key";
@mkdir(dirname($key), 0o700, true);
$publicKey = UpdateFeed::generateKey($key);
// Unix modes only: Windows has none to set (the Rust host set them under #[cfg(unix)]).
$assert(strlen($publicKey) === 64 && (PHP_OS_FAMILY === 'Windows' || (fileperms($key) & 0o777) === 0o600), 'update keys are private files');
$throws(static fn () => UpdateFeed::generateKey($key), "update private key {$key} already exists");
$feedProject = $write('feed', ['applicationId' => 'com.example.feed', 'name' => 'Feed', 'version' => '1.0.0', 'updates' => ['endpoint' => 'https://example.com/feed.json', 'publicKey' => $publicKey]]);
file_put_contents("{$feedProject}/app.tar.gz", 'archive');
$options = UpdateFeed::parse(['--key', $key, '--output', "{$feedProject}/feed.json", '--published-at', '2026-12-01T00:00:00Z', '--artifact', "linux,x86_64,portable,{$feedProject}/app.tar.gz,https://cdn.example.com/app.tar.gz"]);
$feedPath = UpdateFeed::publish(Manifest::read($feedProject)->application(), $options);
$feed = Json::decode((string) file_get_contents($feedPath));
$assert($feed instanceof JsonObject, 'the feed is a JSON object');
$release = $feed->get('release');
$signature = (string) hex2bin((string) $feed->get('signature'));
// The signed message is the compact release in field order.
$message = json_encode(json_decode((string) file_get_contents($feedPath))->release, JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE);
$assert($release instanceof JsonObject && sodium_crypto_sign_verify_detached($signature, (string) $message, (string) hex2bin($publicKey)), 'the feed signs its release with the update key');
$throws(static fn () => UpdateFeed::parse(['--key', 'a']), 'publish-update requires at least one --artifact tuple');
$throws(static fn () => UpdateFeed::parse(['--artifact', 'linux,x86_64,zip,a,b']), 'unknown update artifact kind "zip"');

// ---- build options and installer texts ----------------------------------------------------
$linux = new Platform('linux', 'x86_64', 'gnu');
$parsed = Packager::parse(['app', '--format', 'deb', '--format', 'all', '--force'], $linux);
$assert($parsed !== null && $parsed['formats'] === ['directory', 'portable', 'debian', 'appimage', 'rpm'] && $parsed['force'], 'formats are deduplicated in build order');
$assert(Packager::parse(['--format', 'native'], new Platform('macos', 'aarch64', ''))['formats'] === ['dmg'], 'native is the main installer of the system');
$assert(Packager::parse(['-h'], $linux) === null, 'help asks for the usage');
$throws(static fn () => Packager::parse(['--format', 'exe'], $linux), 'unknown package format "exe"; expected directory, portable, deb, appimage, rpm, dmg, pkg, msix, msi or all');
$assert(Installers::numericVersion('1.4.2-rc.3', 3) === '1.4.2' && Installers::numericVersion('2', 3) === '2.0.0' && Installers::numericVersion('1.2.3', 4) === '1.2.3.0' && Installers::numericVersion('1.99999.0', 3) === '1.65535.0', 'versions are reduced to the numbers installers accept');
$guid = Installers::deterministicWindowsGuid('com.pushin.studio');
$assert($guid === Installers::deterministicWindowsGuid('com.pushin.studio') && $guid !== Installers::deterministicWindowsGuid('com.pushin.other') && preg_match('/^[0-9A-F]{8}-[0-9A-F]{4}-4[0-9A-F]{3}-8[0-9A-F]{3}-[0-9A-F]{12}$/', $guid) === 1, 'the upgrade code is stable');
$entry = Installers::desktopEntry($application, '/opt/app/bin/app');
$assert(str_contains($entry, "Exec=/opt/app/bin/app %u\n") && str_contains($entry, "MimeType=x-scheme-handler/app-link;\n"), 'desktop entries open links');
$assert(Installers::xmlEscape("a&b<c>\"'") === 'a&amp;b&lt;c&gt;&quot;&apos;', 'XML text is escaped');
$assert(Packager::excludedPath('vendor/acme/lib/tests/a.php', []) && Packager::excludedPath('.env.local', []) && Packager::excludedPath('auth.json', []) && !Packager::excludedPath('vendor/acme/auth.json', []), 'development and secret files stay out');
$assert(Packager::excludedPath('storage/logs/a.log', ['storage/logs']) && !Packager::excludedPath('storage/app', ['storage/logs']), 'configured exclusions match whole components');
@mkdir("{$toolingDirectory}/cache", 0o700, true);
file_put_contents("{$toolingDirectory}/cache/CACHEDIR.TAG", "Signature: 8a477f597d28d172789f06886806bc55\n");
$assert(Packager::cacheDirectory("{$toolingDirectory}/cache") && !Packager::cacheDirectory($toolingDirectory), 'tagged cache directories stay out');
Packager::validatePngIcon($png(128));
$throws(static fn () => Packager::validatePngIcon($png(128, 64)), 'the application PNG icon must be square and between 64px and 1024px');
$throws(static fn () => Packager::validateSvgIcon('<svg><script/></svg>'), 'the application SVG icon must be self-contained and cannot include scripts or remote resources');
$assert(BundleManifest::SCHEMA_VERSION === 2, 'the bundle manifest schema is the host\'s');

// ---- PAM runtimes: what `pam exec` reads besides bin/pam ----------------------------------------
/** A PAM installation laid out as a release archive of `$layout`: 2.2.29 static (x86_64), 2.2.29 shared, 2.2.28. */
$pamInstallation = static function (string $layout) use ($toolingDirectory): string {
    $root = "{$toolingDirectory}/pam-{$layout}";
    $files = ['bin/pam' => 'ELF pam', 'bin/pam-run' => "#!/bin/sh\nexec \"\$PAM_INSTALL_ROOT/bin/pam\" \"\$@\"\n", 'etc/php.ini' => "expose_php=Off\n",
        'share/pam/runtime/catalog.json' => '{}', 'share/pam/runtime/android/runtime.aar' => 'aar', 'share/pam/native/README.md' => 'sdk'];
    if ($layout !== '2.2.28') {
        $files += ['share/pam/runtime/bootstrap.php' => '<?php // prelude', 'share/pam/runtime/async.php' => '<?php // async',
            'share/pam/runtime/.hidden.php' => '<?php', 'share/pam/cli/bin/pam-cli.php' => '<?php // tooling'];
    }
    if ($layout === 'static') {
        $files += ['libexec/pam-engine' => 'ELF engine', 'lib/libgcc_s.so.1' => 'ELF gcc', 'share/pam/icu/icudt70l.dat' => 'icu data',
            // opened by the engine on first use (dlopen), so ldd does not list them (#613)
            'lib/libavif.so.16' => 'ELF avif', 'lib/libsasl2.so.2' => 'ELF sasl', 'lib/libphp.a' => '!<arch>',
            'lib/php/extensions/ctype.so' => 'ELF ctype', 'lib/.hidden.so.1' => 'ELF hidden', 'lib/libavif.so.16.txt' => 'notes',
            // PAM 2.2.34 and later (#614); THIRD-PARTY-NOTICES at the root is the same file
            'share/pam/THIRD-PARTY-NOTICES' => "PHP License v3.01\nOpenSSL\n", 'THIRD-PARTY-NOTICES' => "PHP License v3.01\nOpenSSL\n"];
    }
    if ($layout !== '2.2.28') {
        $files += ['LICENSE' => "Apache License\nVersion 2.0\n", 'LICENSING.md' => '# PAM licensing'];
    }
    foreach ($files as $relative => $contents) {
        @mkdir(dirname("{$root}/{$relative}"), 0o755, true);
        file_put_contents("{$root}/{$relative}", $contents);
        chmod("{$root}/{$relative}", str_starts_with($relative, 'share/') ? 0o644 : 0o755);
    }
    return $root;
};
/** `$path` with forward slashes: Windows builds paths with backslashes. */
$slashes = static fn (?string $path): ?string => $path === null ? null : str_replace('\\', '/', $path);
/** Every regular file under `$directory`, relative and sorted. */
$treeOf = static function (string $directory) use ($slashes): array {
    $files = [];
    foreach (new RecursiveIteratorIterator(new RecursiveDirectoryIterator($directory, FilesystemIterator::SKIP_DOTS)) as $file) {
        $files[] = (string) $slashes(substr((string) $file, strlen($directory) + 1));
    }
    sort($files);
    return $files;
};
$staticPam = $pamInstallation('static');
$pam = PamInstallation::of("{$staticPam}/bin/pam");
$assert($pam !== null && $slashes($pam->root) === $slashes($staticPam) && $slashes($pam->engine) === $slashes("{$staticPam}/libexec/pam-engine"), 'PAM 2.2.29 is found from bin/pam, with the engine of its static build');
$note = $pam->copyInto("{$toolingDirectory}/bundle-static/runtime/php");
$assert($treeOf("{$toolingDirectory}/bundle-static/runtime/php") === ['lib/libavif.so.16', 'lib/libgcc_s.so.1', 'lib/libsasl2.so.2', 'libexec/pam-engine', 'share/pam/LICENSE', 'share/pam/THIRD-PARTY-NOTICES', 'share/pam/icu/icudt70l.dat', 'share/pam/runtime/async.php', 'share/pam/runtime/bootstrap.php'], 'the engine, its libraries (also those it opens on first use), the prelude, the ICU data, the license and the notices; tooling, SDKs, Android runtimes, the static libphp and the extension directory stay out');
$assert($note === null, 'a PAM with third-party notices builds without a note');
$assert(file_get_contents("{$toolingDirectory}/bundle-static/runtime/php/share/pam/THIRD-PARTY-NOTICES") === file_get_contents("{$staticPam}/share/pam/THIRD-PARTY-NOTICES")
    && file_get_contents("{$toolingDirectory}/bundle-static/runtime/php/share/pam/LICENSE") === file_get_contents("{$staticPam}/LICENSE"), 'the notices and the license are the runtime\'s, byte for byte');
$assert(file_get_contents("{$toolingDirectory}/bundle-static/runtime/php/lib/libavif.so.16") === 'ELF avif', 'a library the engine opens on first use is copied');
$assert(PHP_OS_FAMILY === 'Windows' || (fileperms("{$toolingDirectory}/bundle-static/runtime/php/libexec/pam-engine") & 0o111) !== 0, 'the engine is executable');
$assert(file_get_contents("{$toolingDirectory}/bundle-static/runtime/php/share/pam/runtime/bootstrap.php") === '<?php // prelude', 'the prelude is copied, not linked');
$sharedPam = $pamInstallation('shared');
$pam = PamInstallation::of("{$sharedPam}/bin/pam");
$assert($pam !== null && $pam->engine === null, 'a shared build (aarch64, macOS) has no engine apart');
$note = $pam->copyInto("{$toolingDirectory}/bundle-shared/runtime/php");
$assert($treeOf("{$toolingDirectory}/bundle-shared/runtime/php") === ['share/pam/LICENSE', 'share/pam/runtime/async.php', 'share/pam/runtime/bootstrap.php'], 'a shared build ships its prelude and its license');
$assert(is_string($note) && str_contains($note, 'share/pam/THIRD-PARTY-NOTICES') && str_contains($note, 'PAM 2.2.34'), 'a PAM before 2.2.34 (no notices) builds, with a note: '.var_export($note, true));
$assert(PamInstallation::of($pamInstallation('2.2.28').'/bin/pam') === null, 'PAM 2.2.28 and earlier: bin/pam is the whole runtime');
$assert(PamInstallation::of("{$toolingDirectory}/php/bin/php") === null && PamInstallation::of('php') === null, 'another PHP is no PAM installation');

// ---- bundle modes and signing -------------------------------------------------------------------
$staged = "{$toolingDirectory}/staged";
foreach (['bin/app', 'bin/pam-desktop', 'lib/libhost.so', 'runtime/php/bin/pam', 'runtime/php/lib/libgcc_s.so.1', 'runtime/php/ext/intl.so',
    'runtime/php/libexec/pam-engine', 'runtime/php/share/pam/runtime/bootstrap.php', 'runtime/php/share/pam/icu/icudt70l.dat', 'app/index.php', 'etc/php.ini', 'install.sh'] as $relative) {
    @mkdir(dirname("{$staged}/{$relative}"), 0o755, true);
    file_put_contents("{$staged}/{$relative}", $relative);
    chmod("{$staged}/{$relative}", 0o600);
}
Installers::normalizePermissions($staged);
if (PHP_OS_FAMILY !== 'Windows') {
    $modes = [];
    foreach ($treeOf($staged) as $relative) {
        $modes[$relative] = fileperms("{$staged}/{$relative}") & 0o777;
    }
    $assert($modes['runtime/php/libexec/pam-engine'] === 0o755 && $modes['runtime/php/bin/pam'] === 0o755 && $modes['bin/app'] === 0o755 && $modes['install.sh'] === 0o755, 'programs are 0755: bin, libexec and scripts');
    $assert($modes['runtime/php/share/pam/runtime/bootstrap.php'] === 0o644 && $modes['runtime/php/lib/libgcc_s.so.1'] === 0o644 && $modes['app/index.php'] === 0o644, 'everything else is 0644');
}
$signed = array_map(static fn (string $path): string => (string) $slashes(substr($path, strlen($staged) + 1)), Installers::signableFiles($staged));
$assert($signed === ['bin/app', 'bin/pam-desktop', 'lib/libhost.so', 'runtime/php/bin/pam', 'runtime/php/ext/intl.so', 'runtime/php/lib/libgcc_s.so.1', 'runtime/php/libexec/pam-engine'], 'only code is signed, not the PHP sources and data of a PAM runtime: '.implode(', ', $signed));
$assert(Cli::handles(['build']) && Cli::handles([]) && !Cli::handles(['dev']) && !Cli::handles(['run']) && !Cli::handles(['apply-update']), 'only dev, run and apply-update reach the host');
$assert(str_starts_with(Cli::usage('2.3.1'), "PAM Desktop 2.3.1\n\nusage:\n"), 'the usage names the version');

// ---- install.sh of the portable archive: Exec= of the desktop entry ----------------------------
// A data directory with a space, `%`, `$`, `"`, `` ` `` and `\` gets a quoted,
// escaped Exec= path (Desktop Entry Specification), so `gio launch` and the
// URL scheme work (but for the `%`, which GLib cannot start: a warning); one
// with a line break is refused (push-in/pam-team#267).
if (PHP_OS_FAMILY !== 'Windows') {
    $installer = str_replace(
        ['@APP_ID@', '@EXECUTABLE@', '@ICON_THEME@', '@ICON_EXTENSION@'],
        ['com.example.quoted', 'quoted', '256x256', 'png'],
        (string) (new ReflectionClassConstant(Packager::class, 'PORTABLE_INSTALLER'))->getValue(),
    );
    $portable = "{$toolingDirectory}/portable-bundle";
    foreach (['bin/quoted' => "#!/bin/sh\n", 'share/icons/hicolor/256x256/apps/com.example.quoted.png' => 'png',
        'share/applications/com.example.quoted.desktop.in' => "[Desktop Entry]\nName=Quoted\nExec=@PAM_EXEC@ %u\nTerminal=false\n",
        'install.sh' => $installer] as $relative => $contents) {
        @mkdir(dirname("{$portable}/{$relative}"), 0o755, true);
        file_put_contents("{$portable}/{$relative}", $contents);
    }
    $runInstaller = static function (string $dataHome) use ($portable, $toolingDirectory): array {
        $environment = ['PATH' => (string) getenv('PATH'), 'HOME' => "{$toolingDirectory}/portable-home",
            'XDG_DATA_HOME' => $dataHome, 'XDG_BIN_HOME' => "{$toolingDirectory}/portable-home/bin"];
        $process = proc_open(['sh', "{$portable}/install.sh"], [1 => ['pipe', 'w'], 2 => ['pipe', 'w']], $pipes, $portable, $environment);
        $output = stream_get_contents($pipes[1]).stream_get_contents($pipes[2]);
        fclose($pipes[1]);
        fclose($pipes[2]);
        return [proc_close($process), $output];
    };
    $dataHome = "{$toolingDirectory}/my data 100% \$HOME \"q\" `b` back\\slash";
    [$status, $output] = $runInstaller($dataHome);
    $assert(
        $status === 0 && str_contains($output, 'warning: GLib-based launchers do not start a program whose path has a %'),
        "install.sh installs into a data directory with special characters, warning about the %: {$output}",
    );
    $executable = "{$dataHome}/pam-desktop/apps/com.example.quoted/bin/quoted";
    $quoted = str_replace('%', '%%', str_replace('\\', '\\\\', strtr($executable, ['\\' => '\\\\', '"' => '\\"', '`' => '\\`', '$' => '\\$'])));
    $entry = (string) @file_get_contents("{$dataHome}/applications/com.example.quoted.desktop");
    $assert(
        $entry === "[Desktop Entry]\nName=Quoted\nExec=\"{$quoted}\" %u\nTerminal=false\n",
        "install.sh quotes and escapes the Exec= path: {$entry}",
    );
    [$status, $output] = $runInstaller("{$toolingDirectory}/line\nbreak");
    $assert(
        $status !== 0 && str_contains($output, 'has a line break, which a desktop entry cannot hold')
            && !is_dir("{$toolingDirectory}/line\nbreak"),
        "install.sh refuses a data directory with a line break: {$output}",
    );
    $toolingRemove($dataHome);
    $toolingRemove($portable);
    $toolingRemove("{$toolingDirectory}/portable-home");
}

// ---- PE images: imports and the launcher icon --------------------------------------------
/** A minimal PE32+ image with one section holding an import and a delay-load table. */
$image = static function (array $names, array $delayed): string {
    $bytes = str_repeat("\0", 0x400);
    $put = static function (int $offset, string $data) use (&$bytes): void {
        $bytes = substr_replace($bytes, $data, $offset, strlen($data));
    };
    $put(0, 'MZ');
    $put(0x3C, pack('V', 0x80));
    $put(0x80, "PE\0\0");
    $coff = 0x84;
    $put($coff + 2, pack('v', 1));
    $put($coff + 16, pack('v', 240));
    $optional = $coff + 20;
    $put($optional, pack('v', 0x20B));
    $put($optional + 32, pack('VV', 0x1000, 0x200));
    $put($optional + 56, pack('VV', 0x2000, 0x200));
    $directories = $optional + 112;
    $put($directories - 4, pack('V', 16));
    $section = $optional + 240;
    $put($section, '.idata');
    $put($section + 8, pack('VVVV', 0x200, 0x1000, 0x200, 0x200));
    $strings = 0x300;
    $name = static function (string $name) use (&$strings, $put): int {
        $rva = 0x1000 + $strings - 0x200;
        $put($strings, $name);
        $strings += strlen($name) + 1;
        return $rva;
    };
    $put($directories + 8, pack('V', 0x1000));
    foreach ($names as $index => $dll) {
        $put(0x200 + $index * 20 + 12, pack('V', $name($dll)));
    }
    $put($directories + 13 * 8, pack('V', 0x1080));
    foreach ($delayed as $index => $dll) {
        $put(0x280 + $index * 32, pack('VV', 1, $name($dll)));
    }
    return $bytes;
};
$assert(PeImports::imports($image(['php8.dll', 'KERNEL32.dll'], ['libssl-3-x64.dll'])) === ['kernel32.dll', 'libssl-3-x64.dll', 'php8.dll'], 'imports and delay loads are read, lowercase and sorted');
$assert(PeImports::imports("#!/bin/sh\n") === null && PeImports::imports('') === null, 'what is not a PE image is not read');
$pe = "{$toolingDirectory}/pe";
@mkdir("{$pe}/ext", 0o700, true);
foreach ([
    'php.exe' => [['php8.dll', 'kernel32.dll']],
    'php8.dll' => [['libcrypto-3-x64.dll']],
    'libcrypto-3-x64.dll' => [['kernel32.dll']],
    'ICUUC77.dll' => [['icudt77.dll']],
    'icudt77.dll' => [[]],
    'glib-2.dll' => [[]],
    'ext/php_intl.dll' => [['php8.dll', 'icuuc77.dll']],
    'tool.exe' => [['VCRUNTIME140.dll', 'kernel32.dll']],
] as $file => [$imports]) {
    file_put_contents("{$pe}/{$file}", $image($imports, []));
}
$basenames = static fn (?array $paths): array => array_map('basename', $paths ?? []);
$assert($basenames(PeImports::neededLibraries($pe, ["{$pe}/php.exe"])) === ['libcrypto-3-x64.dll', 'php8.dll'], 'only loaded libraries are followed');
$assert($basenames(PeImports::neededLibraries($pe, ["{$pe}/php.exe", "{$pe}/ext/php_intl.dll"])) === ['icudt77.dll', 'ICUUC77.dll', 'libcrypto-3-x64.dll', 'php8.dll'], 'libraries are followed through one another');
$assert(PeImports::missingVcRuntime($pe, ["{$pe}/tool.exe", "{$pe}/php.exe"]) === ['vcruntime140.dll'], 'a missing Visual C++ runtime is named');
file_put_contents("{$pe}/broken.exe", "#!/bin/sh\n");
$assert(PeImports::neededLibraries($pe, ["{$pe}/broken.exe"]) === null, 'an unreadable root decides nothing');

$resources = LauncherIcon::resources([$png(16), $png(256)]);
$assert(bin2hex(substr($resources['group'], 0, 6)) === '000001000200' && strlen($resources['group']) === 6 + 2 * 14, 'the group lists every image');
$assert(ord($resources['group'][6 + 14]) === 0 && unpack('v', $resources['group'], 6 + 14 + 12)[1] === 2, 'a 256-pixel image is stored as 0 and numbered from 1');
$throws(static fn () => LauncherIcon::resources([]), 'an icon needs between 1 and 65535 images');
$throws(static fn () => LauncherIcon::resources([$png(512)]), 'an icon image must be a square PNG of at most 256 pixels');
$launcher = "{$pe}/launcher.exe";
file_put_contents($launcher, $image(['kernel32.dll'], []));
LauncherIcon::write($launcher, $resources);
$written = (string) file_get_contents($launcher);
$assert(PeImports::imports($written) === ['kernel32.dll'], 'the launcher keeps its imports');
$peImage = new PeImage($written);
[$rva, $size] = $peImage->directory(2);
$assert($rva === 0x2000 && $size > 0, 'a resource section is added after the image');
LauncherIcon::write($launcher, LauncherIcon::resources([$png(32)]));
$rewritten = new PeImage((string) file_get_contents($launcher));
$assert($rewritten->directory(2)[0] === 0x2000, 'the last resource section is rebuilt in place');
$group = LauncherIcon::withResources((string) file_get_contents($launcher), []);
$assert(str_contains($group, LauncherIcon::resources([$png(32)])['group']) && str_contains($group, $png(256)), 'resources written before are kept');
$signed = substr_replace($image([], []), pack('VV', 0x400, 8), 0x84 + 20 + 112 + 4 * 8, 8);
$throws(static fn () => LauncherIcon::write((static function () use ($pe, $signed): string {
    file_put_contents("{$pe}/signed.exe", $signed);
    return "{$pe}/signed.exe";
})(), $resources), "cannot write the application icon into {$pe}/signed.exe: it is already signed");

// ---- PHP from a distribution next to PAM (#266) ---------------------------------
if (DIRECTORY_SEPARATOR === '/') {
    // pam-run exports PAM's ini for PAM's PHP; a PHP from outside reads its own.
    $pamEnvironment = [
        'PAM_HOME' => '/opt/pam/share/pam',
        'PHPRC' => '/opt/pam/etc/php.ini',
        'PHP_INI_SCAN_DIR' => '/opt/pam/etc/conf.d:/srv/app/conf.d',
    ];
    $assert(ForeignPhp::pamIniVariables(['PAM_DESKTOP_PHP' => '/usr/bin/php8.5', ...$pamEnvironment], '/usr/bin/php8.5') === ['PHPRC', 'PHP_INI_SCAN_DIR'], "PAM's ini is dropped for a distribution's PHP");
    $assert(ForeignPhp::pamIniVariables(['PAM_DESKTOP_PHP' => '/opt/pam/bin/php', ...$pamEnvironment], '/opt/pam/bin/php') === [], "PAM's own PHP keeps PAM's ini");
    $assert(ForeignPhp::pamIniVariables(['PAM_DESKTOP_PHP' => '/usr/local/bin/php', ...$pamEnvironment], '/opt/pam/bin/php') === [], 'a link to PAM\'s PHP is PAM\'s PHP');
    $assert(ForeignPhp::pamIniVariables(['PAM_DESKTOP_PHP' => '/usr/bin/php8.5', ...$pamEnvironment, 'PHPRC' => '/home/me/php.ini'], '/usr/bin/php8.5') === ['PHP_INI_SCAN_DIR'], 'a PHPRC the user set for that PHP stays');
    $assert(ForeignPhp::pamIniVariables($pamEnvironment, null) === [], 'without PAM_DESKTOP_PHP the build uses PAM and nothing changes');
    $assert(ForeignPhp::pamIniVariables(['PAM_DESKTOP_PHP' => '/usr/bin/php8.5', 'PHPRC' => '/opt/pam/etc/php.ini'], '/usr/bin/php8.5') === [], 'outside pam-run (no PAM_HOME) nothing is PAM\'s');
    $assert(ForeignPhp::pamIniVariables(['PAM_DESKTOP_PHP' => '/usr/bin/php8.5', ...$pamEnvironment, 'PHPRC' => '/opt/pam-2/etc/php.ini'], '/usr/bin/php8.5') === ['PHP_INI_SCAN_DIR'], 'a sibling directory is not inside the installation');

    // The extension_dir a PAM runtime reports is its PHP's compiled-in
    // default, where the distribution keeps its own builds: a PAM runtime
    // ships only its lib/php/extensions; any other PHP, its extension_dir.
    $probeRoot = "{$toolingDirectory}/probe";
    foreach (['pam/bin', 'pam/lib/php/extensions', 'distro', 'php/bin'] as $directory) {
        @mkdir("{$probeRoot}/{$directory}", 0o700, true);
    }
    foreach (['pam/bin/pam', 'pam/lib/php/extensions/ctype.so', 'distro/ctype.so', 'distro/intl.so', 'php/bin/php'] as $file) {
        file_put_contents("{$probeRoot}/{$file}", '');
    }
    $answer = json_encode(['version' => '8.5.13', 'extensionDir' => "{$probeRoot}/distro", 'extensions' => ['Core', 'ctype', 'intl']]);
    $probeLauncher = "{$probeRoot}/launcher";
    file_put_contents($probeLauncher, "#!/bin/sh\ncat <<'JSON'\n{$answer}\nJSON\n");
    chmod($probeLauncher, 0o700);
    $linux = new Platform('linux', 'x86_64', 'glibc');
    $listed = [PhpRuntime::LISTED, ['ctype', 'intl']];
    $pamRuntime = PhpRuntime::probe($linux, "{$probeRoot}/pam/bin/pam", $probeLauncher, 'pam', ['exec'], $listed);
    $assert($pamRuntime->version === '8.5.13', 'the probe answers through the launcher');
    $assert($pamRuntime->extensions === [['ctype', "{$probeRoot}/pam/lib/php/extensions/ctype.so"]], "a PAM runtime ships its own extensions, never the distribution's: ".json_encode($pamRuntime->extensions));
    $systemRuntime = PhpRuntime::probe($linux, "{$probeRoot}/php/bin/php", $probeLauncher, 'php', [], $listed);
    $assert($systemRuntime->extensions === [['ctype', "{$probeRoot}/distro/ctype.so"], ['intl', "{$probeRoot}/distro/intl.so"]], 'any other PHP ships the extensions of its extension_dir: '.json_encode($systemRuntime->extensions));
    // PAM's own bin/php named by PAM_DESKTOP_PHP takes no `exec`: the
    // installation it is in (share/pam/runtime/catalog.json next to bin/)
    // makes it a PAM runtime.
    foreach (['pamhome/bin', 'pamhome/share/pam/runtime', 'pamhome/lib/php/extensions', 'links/bin'] as $directory) {
        @mkdir("{$probeRoot}/{$directory}", 0o700, true);
    }
    foreach (['pamhome/bin/php', 'pamhome/share/pam/runtime/catalog.json', 'pamhome/lib/php/extensions/ctype.so'] as $file) {
        file_put_contents("{$probeRoot}/{$file}", '');
    }
    $pamPhp = PhpRuntime::probe($linux, "{$probeRoot}/pamhome/bin/php", $probeLauncher, 'php', [], $listed);
    $assert($pamPhp->extensions === [['ctype', "{$probeRoot}/pamhome/lib/php/extensions/ctype.so"]], "PAM's own bin/php ships PAM's extensions, never the distribution's: ".json_encode($pamPhp->extensions));
    @symlink("{$probeRoot}/pamhome/bin/php", "{$probeRoot}/links/bin/php");
    $linkedPhp = PhpRuntime::probe($linux, "{$probeRoot}/links/bin/php", $probeLauncher, 'php', [], $listed);
    $realPamHome = realpath("{$probeRoot}/pamhome");
    $assert($linkedPhp->extensions === [['ctype', "{$realPamHome}/lib/php/extensions/ctype.so"]], "a link to PAM's bin/php is PAM's PHP: ".json_encode($linkedPhp->extensions));
    // Debian and Ubuntu: /usr/share/pam is Linux-PAM's (common-auth, ...),
    // next to the distribution's /usr/bin/php8.5 and its extension_dir
    // /usr/lib/php/<api>. That PHP is not a PAM runtime.
    foreach (['debian/bin', 'debian/share/pam', 'debian/lib/php/20250925'] as $directory) {
        @mkdir("{$probeRoot}/{$directory}", 0o700, true);
    }
    foreach (['debian/bin/php8.5', 'debian/share/pam/common-auth', 'debian/lib/php/20250925/ctype.so', 'debian/lib/php/20250925/intl.so'] as $file) {
        file_put_contents("{$probeRoot}/{$file}", '');
    }
    $debianAnswer = json_encode(['version' => '8.5.13', 'extensionDir' => "{$probeRoot}/debian/lib/php/20250925", 'extensions' => ['Core', 'ctype', 'intl']]);
    $debianLauncher = "{$probeRoot}/debian-launcher";
    file_put_contents($debianLauncher, "#!/bin/sh\ncat <<'JSON'\n{$debianAnswer}\nJSON\n");
    chmod($debianLauncher, 0o700);
    $debianPhp = PhpRuntime::probe($linux, "{$probeRoot}/debian/bin/php8.5", $debianLauncher, 'php', [], $listed);
    $assert($debianPhp->extensions === [['ctype', "{$probeRoot}/debian/lib/php/20250925/ctype.so"], ['intl', "{$probeRoot}/debian/lib/php/20250925/intl.so"]], "Linux-PAM's /usr/share/pam does not make the distribution's PHP a PAM runtime: ".json_encode($debianPhp->extensions));
}

$toolingRemove($toolingDirectory);
