<?php

declare(strict_types=1);

/*
 * The cases of the tooling parity harness: each one sets a scratch
 * directory up and lists the commands both implementations run in it.
 */

/** @return list<string> */
function pam_desktop_linux_tools(): array
{
    return ['ldd', 'php', 'tar', 'gzip', 'dpkg-deb', 'appimagetool', 'rpmbuild'];
}

function parity_png(int $width, ?int $height = null): string
{
    $height ??= $width;
    $row = "\0".str_repeat("\x3b\x5b\xdb\xff", $width);
    $chunk = static fn (string $type, string $data): string => pack('N', strlen($data)).$type.$data.pack('N', crc32($type.$data));
    return "\x89PNG\r\n\x1a\n".$chunk('IHDR', pack('NNCCCCC', $width, $height, 8, 6, 0, 0, 0))
        .$chunk('IDAT', (string) gzcompress(str_repeat($row, $height))).$chunk('IEND', '');
}

function parity_write(string $path, string $contents, ?int $mode = null): void
{
    if (!is_dir(dirname($path))) {
        mkdir(dirname($path), 0755, true);
    }
    file_put_contents($path, $contents);
    if ($mode !== null) {
        chmod($path, $mode);
    }
}

/** A configured stub answer. */
function parity_answer(string $work, string $name, int $status = 0, string $stdout = '', string $stderr = ''): void
{
    parity_write("{$work}/stub/{$name}.json", (string) json_encode(['status' => $status, 'stdout' => $stdout, 'stderr' => $stderr]));
}

/** @param array<string, mixed> $manifest */
function parity_json(array $manifest): string
{
    return json_encode($manifest, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES)."\n";
}

/**
 * An application with its vendor directory, as `composer install` leaves it.
 *
 * @param array<string, mixed> $manifest merged over the defaults (null removes a key)
 */
function parity_app(string $work, array $manifest = [], string $directory = 'app'): string
{
    $root = "{$work}/{$directory}";
    $document = array_filter(array_merge([
        'applicationId' => 'com.example.notes',
        'name' => 'Notes',
        'version' => '1.2.0',
        'icon' => 'resources/icon.png',
    ], $manifest), static fn ($value): bool => $value !== null);
    parity_write("{$root}/pam-desktop.json", parity_json($document));
    parity_write("{$root}/index.php", "<?php\nrequire __DIR__.'/vendor/autoload.php';\n");
    parity_write("{$root}/resources/icon.png", parity_png(128));
    parity_write("{$root}/src/Screens/Home.pam.php", "<?php\n// The home screen.\n");
    parity_write("{$root}/vendor/autoload.php", "<?php\n");
    parity_write("{$root}/vendor/pushinbr/pam-desktop/packages/desktop/bin/pam-desktop-worker", "#!/usr/bin/env php\n<?php\n", 0755);
    parity_write("{$root}/vendor/pushinbr/pam-desktop/packages/desktop/src/Runtime.php", "<?php\n");
    parity_write("{$root}/vendor/pushinbr/pam-desktop/tests/RuntimeTest.php", "<?php\n");
    parity_write("{$root}/vendor/pushinbr/pam-desktop/vendor/nested.php", "<?php\n");
    parity_write("{$root}/vendor/composer/installed.json", '{"packages": [{"name": "pushinbr/pam-desktop", "install-path": "../pushinbr/pam-desktop"}]}');
    parity_write("{$root}/composer.json", parity_json([
        'name' => 'example/notes',
        'require' => ['pushinbr/pam-desktop' => '^2.3'],
        'repositories' => [['type' => 'path', 'url' => '../pam-desktop'], ['type' => 'vcs', 'url' => 'https://example.com/repo.git']],
    ]));
    parity_write("{$root}/composer.lock", parity_json([
        'packages' => [
            ['name' => 'pushinbr/pam-desktop', 'version' => 'dev-main', 'dist' => ['type' => 'path', 'url' => '../pam-desktop'], 'transport-options' => ['symlink' => true]],
            ['name' => 'other/package', 'version' => '1.0.0', 'dist' => ['type' => 'zip', 'url' => 'https://example.com/a.zip']],
        ],
        'packages-dev' => [],
    ]));
    // What never ships: secrets, version control, caches, build output.
    parity_write("{$root}/.env", "SECRET=1\n");
    parity_write("{$root}/.env.local", "SECRET=2\n");
    parity_write("{$root}/auth.json", "{}\n");
    parity_write("{$root}/.git/HEAD", "ref: refs/heads/main\n");
    parity_write("{$root}/node_modules/left-pad/index.js", "\n");
    parity_write("{$root}/var/cache/CACHEDIR.TAG", "Signature: 8a477f597d28d172789f06886806bc55\n");
    parity_write("{$root}/var/cache/entry", "cached\n");
    parity_write("{$root}/var/log/app.log", "log\n");
    parity_write("{$root}/bin/tool.sh", "#!/bin/sh\n", 0700);
    parity_write("{$root}/private.txt", "secret\n", 0600);
    return $root;
}

/** The answers of the build machine's tools: PHP and the libraries of each binary. */
function parity_tools(string $work, array $extensions = ['Core', 'date', 'json', 'sodium', 'intl'], array $used = ['sodium']): void
{
    parity_write("{$work}/phpext/sodium.so", "sodium\n");
    parity_write("{$work}/phpext/intl.so", "intl\n");
    parity_write("{$work}/syslib/libgtk-4.so.1", "gtk\n");
    parity_write("{$work}/syslib/libglib-2.0.so.0", "glib\n");
    parity_write("{$work}/syslib/libpango-1.0.so.0", "pango\n");
    parity_write("{$work}/syslib/libgstreamer-1.0.so.0", "gst\n");
    parity_write("{$work}/syslib/libown.so.1", "own\n");
    parity_write("{$work}/syslib/libsodium.so.23", "libsodium\n");
    parity_write("{$work}/syslib/libicu.so.74", "icu\n");
    parity_answer($work, 'php-probe', 0, (string) json_encode(['version' => '8.5.0', 'extensionDir' => "{$work}/phpext", 'extensions' => $extensions]));
    parity_answer($work, 'php-extension_usage', 0, (string) json_encode(['used' => $used]));
    parity_answer($work, 'php-prebuild_components', 0);
    $line = static fn (string $name): string => "\t{$name} => {work}/syslib/{$name} (0x00007f0000000000)\n";
    $system = "\tlinux-vdso.so.1 (0x00007ffc00000000)\n\tlibc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x00007f0000000000)\n\t/lib64/ld-linux-x86-64.so.2 (0x00007f0000000000)\n";
    parity_answer($work, 'ldd', 1, '', "\tnot a dynamic executable\n");
    parity_answer($work, 'ldd-pam-desktop', 0, $system.$line('libgtk-4.so.1').$line('libown.so.1').$line('libgstreamer-1.0.so.0'));
    parity_answer($work, 'ldd-libgtk-4.so.1', 0, $system.$line('libglib-2.0.so.0').$line('libpango-1.0.so.0'));
    parity_answer($work, 'ldd-libgstreamer-1.0.so.0', 0, $system.$line('libglib-2.0.so.0'));
    parity_answer($work, 'ldd-php', 0, $system);
    parity_answer($work, 'ldd-sodium.so', 0, $system.$line('libsodium.so.23'));
    parity_answer($work, 'ldd-intl.so', 0, $system.$line('libicu.so.74'));
}

/** A seed in the format `update-key` writes. */
function parity_key(string $work, string $name = 'update.key', int $mode = 0600): void
{
    parity_write("{$work}/{$name}", str_repeat('4f', 32)."\n", $mode);
}

/** The public key of the seed `parity_key` writes. */
function parity_public_key(): string
{
    return bin2hex(sodium_crypto_sign_publickey(sodium_crypto_sign_seed_keypair(str_repeat("\x4f", 32))));
}

/** A shared object that stops the clock, so expiring feeds sign alike. */
function parity_fixed_clock(string $work): string
{
    $cache = "{$work}.cache";
    $library = "{$cache}/fixed-clock.so";
    if (!is_file($library)) {
        parity_write("{$cache}/fixed-clock.c", <<<'C'
            #include <time.h>
            #include <sys/time.h>
            #define FIXED 1800000000
            int clock_gettime(clockid_t clock, struct timespec *value) { value->tv_sec = FIXED; value->tv_nsec = 0; return 0; }
            time_t time(time_t *value) { if (value) { *value = FIXED; } return FIXED; }
            int gettimeofday(struct timeval *value, void *zone) { (void) zone; value->tv_sec = FIXED; value->tv_usec = 0; return 0; }
            C);
        exec('cc -shared -fPIC -O1 -o '.escapeshellarg($library).' '.escapeshellarg("{$cache}/fixed-clock.c").' 2>&1', $output, $status);
        if ($status !== 0) {
            fwrite(STDERR, "parity: cannot build the fixed clock: ".implode("\n", $output)."\n");
            exit(3);
        }
    }
    return $library;
}

/** @param list<string> $args @param array<string, mixed> $extra @return array<string, mixed> */
function parity_command(array $args, string $cwd = 'app', array $extra = []): array
{
    return ['args' => $args, 'cwd' => $cwd, ...$extra];
}

/** @return list<array<string, mixed>> */
function pam_desktop_parity_cases(): array
{
    $cases = [];
    $nothing = static function (string $work): void {
    };

    // ---- usage, version ----------------------------------------------------
    $cases[] = ['name' => 'usage-and-version', 'setup' => $nothing, 'commands' => [
        parity_command([]),
        parity_command(['--version']),
        parity_command(['-V']),
        parity_command(['frobnicate']),
        parity_command(['help']),
    ]];

    // ---- init ----------------------------------------------------------------
    $cases[] = ['name' => 'init-new', 'setup' => $nothing, 'commands' => [
        parity_command(['init', 'My Notes App'], 'w'),
        parity_command(['init', 'second', '--name', 'Ünïcode Notes', '--id', 'com.example.second'], 'w'),
        parity_command(['init'], 'w/third'),
        parity_command(['init', 'My Notes App'], 'w'),
    ]];
    $cases[] = ['name' => 'init-merges-composer', 'setup' => static function (string $work): void {
        parity_write("{$work}/w/app/composer.json", '{"name": "acme/app", "require": {"php": "^8.5", "monolog/monolog": "^3"}, "autoload": {"psr-4": {"Acme\\\\": "lib/"}}, "extra": {"z": 1.5, "a": [1e20, 0.1, -0]}}');
        parity_write("{$work}/w/app/index.php", "<?php // mine\n");
        parity_write("{$work}/w/full/composer.json", '{"require": {"pushinbr/pam-desktop": "^1.0"}, "autoload": {"psr-4": {"App\\\\": "src/"}}}');
        parity_write("{$work}/w/bad/composer.json", '{"require": [1, 2');
        parity_write("{$work}/w/list/composer.json", '[1, 2]');
        parity_write("{$work}/w/file", 'not a directory');
    }, 'commands' => [
        parity_command(['init', 'app'], 'w'),
        parity_command(['init', 'full'], 'w'),
        parity_command(['init', 'bad'], 'w'),
        parity_command(['init', 'list'], 'w'),
        parity_command(['init', 'file'], 'w'),
    ]];
    $cases[] = ['name' => 'init-errors', 'setup' => $nothing, 'commands' => [
        parity_command(['init', '--name'], 'w'),
        parity_command(['init', '--id'], 'w'),
        parity_command(['init', '--force'], 'w'),
        parity_command(['init', 'a', 'b'], 'w'),
        parity_command(['init', 'x', '--id', 'not an id'], 'w'),
        parity_command(['init', 'y', '--name', ''], 'w'),
        parity_command(['init', 'z', '--name', str_repeat('n', 81)], 'w'),
        parity_command(['init', '123'], 'w'),
        parity_command(['init', '---'], 'w'),
    ]];

    // ---- update-key ------------------------------------------------------------
    $cases[] = ['name' => 'update-key', 'random' => ['w/new.key'], 'setup' => static function (string $work): void {
        parity_write("{$work}/w/existing.key", "x\n");
    }, 'commands' => [
        parity_command(['update-key', '--output', 'new.key'], 'w', ['random' => true]),
        parity_command(['update-key', '-o', 'existing.key'], 'w'),
        parity_command(['update-key', '--output', 'missing/dir.key'], 'w'),
        parity_command(['update-key'], 'w'),
        parity_command(['update-key', '--output'], 'w'),
        parity_command(['update-key', '--key', 'a'], 'w'),
        parity_command(['update-key', '--output', 'a', 'b'], 'w'),
    ]];

    // ---- publish-update ----------------------------------------------------------
    $publish = static function (string $work, array $manifest = []): void {
        parity_app($work, $manifest + ['updates' => ['endpoint' => 'https://updates.example.com/notes/stable.json', 'publicKey' => parity_public_key()]]);
        parity_key($work);
        parity_write("{$work}/app/dist/notes-1.2.0-linux-x86_64.tar.gz", str_repeat('portable', 100));
        parity_write("{$work}/app/dist/notes_1.2.0_amd64.deb", str_repeat('deb', 77));
    };
    $portable = 'linux,x86_64,portable,dist/notes-1.2.0-linux-x86_64.tar.gz,https://cdn.example.com/notes-1.2.0-linux-x86_64.tar.gz';
    $installer = 'linux,x86_64,installer,dist/notes_1.2.0_amd64.deb,https://cdn.example.com/notes_1.2.0_amd64.deb';
    $base = ['--key', '../update.key', '--output', 'feed/stable.json', '--published-at', '2026-12-01T10:00:00Z'];
    $cases[] = ['name' => 'publish-update', 'setup' => $publish, 'commands' => [
        parity_command(['publish-update', ...$base, '--artifact', $portable, '--artifact', $installer, '--notes-url', 'https://example.com/notes/1.2.0']),
        parity_command(['publish-update', ...$base, '--artifact', $portable]),
        parity_command(['publish-update', ...$base, '--artifact', $portable, '--force', '--channel', 'beta']),
        parity_command(['publish-update', '.', '--key', '../update.key', '--output', 'feed/native.json', '--published-at', '2026-12-01T10:00:00+02:00', '--artifact', 'linux,aarch64,native,dist/notes_1.2.0_amd64.deb,https://cdn.example.com/a.deb']),
        parity_command(['publish-update', '../app', ...array_slice($base, 0, 2), '--output', 'feed/windows.json', '--published-at', '2026-12-01T10:00:00Z', '--artifact', 'windows,x86_64,portable,dist/notes_1.2.0_amd64.deb,https://cdn.example.com/a.zip', '--artifact', 'macos,aarch64,installer,dist/notes_1.2.0_amd64.deb,https://cdn.example.com/a.dmg'], 'app/dist'),
    ]];
    $cases[] = ['name' => 'publish-update-expiring', 'setup' => $publish, 'commands' => [
        parity_command(['publish-update', ...$base, '--artifact', $portable, '--expires-in', '30'], 'app', ['env' => ['LD_PRELOAD' => '{work}.cache/fixed-clock.so'], 'prepare' => true]),
    ], 'before' => 'parity_fixed_clock'];
    $cases[] = ['name' => 'publish-update-errors', 'setup' => static function (string $work) use ($publish): void {
        $publish($work);
        parity_key($work, 'open.key', 0644);
        parity_write("{$work}/short.key", "abcd\n", 0600);
        parity_write("{$work}/nothex.key", str_repeat('zz', 32)."\n", 0600);
        parity_write("{$work}/app/feed/stable.json", "{}\n");
        parity_app($work, ['updates' => ['endpoint' => 'http://updates.example.com/feed.json', 'publicKey' => str_repeat('ab', 32)]], 'insecure');
        parity_app($work, ['updates' => null], 'noupdates');
        parity_app($work, ['version' => 'not a version!'], 'badversion');
        parity_write("{$work}/broken/pam-desktop.json", '{"applicationId": ');
    }, 'commands' => [
        parity_command(['publish-update', ...$base, '--artifact', $portable]),
        parity_command(['publish-update', '--key', '../open.key', '--output', 'x.json', '--published-at', '2026-12-01T10:00:00Z', '--artifact', $portable]),
        parity_command(['publish-update', '--key', '../short.key', '--output', 'x.json', '--published-at', '2026-12-01T10:00:00Z', '--artifact', $portable]),
        parity_command(['publish-update', '--key', '../nothex.key', '--output', 'x.json', '--published-at', '2026-12-01T10:00:00Z', '--artifact', $portable]),
        parity_command(['publish-update', '--key', '../missing.key', '--output', 'x.json', '--published-at', '2026-12-01T10:00:00Z', '--artifact', $portable]),
        parity_command(['publish-update', ...$base]),
        parity_command(['publish-update', '--output', 'x.json', '--published-at', '2026-12-01T10:00:00Z', '--artifact', $portable]),
        parity_command(['publish-update', '--key', '../update.key', '--published-at', '2026-12-01T10:00:00Z', '--artifact', $portable]),
        parity_command(['publish-update', '--key', '../update.key', '--output', 'x.json', '--artifact', $portable]),
        parity_command(['publish-update', '--key', '../update.key', '--key', 'b']),
        parity_command(['publish-update', '--key']),
        parity_command(['publish-update', '--channel']),
        parity_command(['publish-update', '--bogus']),
        parity_command(['publish-update', ...$base, '--artifact', 'linux,x86_64,portable']),
        parity_command(['publish-update', ...$base, '--artifact', 'linux,,portable,a,b']),
        parity_command(['publish-update', ...$base, '--artifact', 'beos,x86_64,portable,a,https://x.example.com/a']),
        parity_command(['publish-update', ...$base, '--artifact', 'linux,x86_64,tarball,a,https://x.example.com/a']),
        parity_command(['publish-update', ...$base, '--artifact', 'linux,x86_64,portable,dist/missing.tar.gz,https://x.example.com/a']),
        parity_command(['publish-update', ...$base, '--artifact', 'linux,x86_64,portable,dist/notes_1.2.0_amd64.deb,http://x.example.com/a']),
        parity_command(['publish-update', ...$base, '--artifact', 'linux,x86-64!,portable,dist/notes_1.2.0_amd64.deb,https://x.example.com/a']),
        parity_command(['publish-update', ...$base, '--artifact', $portable, '--artifact', $portable]),
        parity_command(['publish-update', ...$base, '--artifact', $portable, '--expires-in', '0']),
        parity_command(['publish-update', ...$base, '--artifact', $portable, '--expires-in', '367']),
        parity_command(['publish-update', ...$base, '--artifact', $portable, '--expires-in', 'soon']),
        parity_command(['publish-update', ...$base, '--artifact', $portable, '--notes-url', 'ftp://example.com/x']),
        parity_command(['publish-update', ...$base, '--artifact', $portable, '--channel', 'Bad Channel']),
        parity_command(['publish-update', '--key', '../update.key', '--output', 'x.json', '--published-at', 'yesterday', '--artifact', $portable]),
        parity_command(['publish-update', '--key', '../update.key', '--output', 'x.json', '--published-at', '2026-02-30T10:00:00Z', '--artifact', $portable]),
        parity_command(['publish-update', '--key', '../update.key', '--output', 'x.json', '--published-at', '2026-12-01T10:00:00Z', '--artifact', 'linux,x86_64,portable,../app/dist/notes_1.2.0_amd64.deb,https://x.example.com/a'], 'insecure'),
        parity_command(['publish-update', '--key', '../update.key', '--output', 'x.json', '--published-at', '2026-12-01T10:00:00Z', '--artifact', 'linux,x86_64,portable,../app/dist/notes_1.2.0_amd64.deb,https://x.example.com/a'], 'noupdates'),
        parity_command(['publish-update', '--key', '../update.key', '--output', 'x.json', '--published-at', '2026-12-01T10:00:00Z', '--artifact', $portable], 'badversion'),
        parity_command(['publish-update', '--key', '../update.key', '--output', 'x.json', '--published-at', '2026-12-01T10:00:00Z', '--artifact', $portable], 'broken'),
        parity_command(['publish-update', 'nowhere', '--key', '../update.key'], 'app'),
        parity_command(['publish-update', '--key', '../update.key', '--output', 'x.json', '--published-at', '2026-12-01T10:00:00Z', '--artifact', $portable], 'empty'),
    ]];

    // ---- build -------------------------------------------------------------------
    $cases[] = ['name' => 'build-default', 'setup' => static function (string $work): void {
        parity_app($work);
        parity_tools($work);
        parity_answer($work, 'php-prebuild_components', 1, '', "Fatal error: the components do not compile\n");
    }, 'commands' => [
        parity_command(['build']),
        parity_command(['build']),
        parity_command(['build', '--force']),
        parity_command(['build', '--help']),
        parity_command(['build', '-h', '--bogus']),
    ]];
    $cases[] = ['name' => 'build-all-formats', 'setup' => static function (string $work): void {
        parity_app($work, [
            'name' => 'Notes; Pro \\ Edition',
            'version' => '2.0.0-beta.1',
            'build' => 42,
            'description' => 'Take notes; 100% offline',
            'publisher' => 'Example Ltd',
            'category' => 'productivity',
            'urlSchemes' => ['notes', 'notes-pro'],
            'updates' => ['endpoint' => 'https://updates.example.com/notes.json', 'publicKey' => str_repeat('cd', 32), 'channel' => 'beta', 'policy' => 'notify'],
            'exclude' => ['var/log', 'private.txt'],
            'extensions' => ['auto', 'intl'],
        ]);
        parity_write("{$work}/app/src/Browser.php", "<?php\nuse Pam\\Desktop\\Elements\\WebView;\n");
        parity_tools($work, used: []);
        mkdir("{$work}/lib");
    }, 'commands' => [
        parity_command(['build', '--format', 'all', '--output', '../out'], 'app', ['env' => ['SOURCE_DATE_EPOCH' => '1700000000']]),
        parity_command(['build', '--format', 'native', '--format', 'tar.gz', '--output', '../out2', '.'], 'app', ['env' => ['SOURCE_DATE_EPOCH' => '+0001700000000']]),
        parity_command(['build', '--format', 'deb', '--output', '../out3'], 'app', ['env' => ['SOURCE_DATE_EPOCH' => 'yesterday']]),
    ]];
    $cases[] = ['name' => 'build-svg-and-defaults', 'setup' => static function (string $work): void {
        parity_app($work, ['icon' => 'icon.svg', 'name' => 'Sketch', 'applicationId' => 'org.example.sketch', 'version' => 3, 'extensions' => ['all']]);
        parity_write("{$work}/app/icon.svg", "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 1 1\"><rect width=\"1\" height=\"1\"/></svg>\n");
        parity_app($work, ['icon' => null, 'entry' => 'public/main.php', 'extensions' => ['intl']], 'plain');
        parity_write("{$work}/plain/public/main.php", "<?php\n");
        parity_tools($work);
    }, 'commands' => [
        parity_command(['build', '--format', 'directory', '--format', 'portable', '--format', 'appimage', '--format', 'rpm']),
        parity_command(['build', '--format', 'debian'], 'plain'),
        parity_command(['build', 'other.php', '--format', 'directory', '--output', 'second'], 'plain'),
        parity_command(['build', 'public/main.php', '--format', 'directory', '--output', 'third'], 'plain'),
    ]];
    $cases[] = ['name' => 'build-option-errors', 'setup' => static function (string $work): void {
        parity_app($work);
        parity_tools($work);
    }, 'commands' => [
        parity_command(['build', '--format', 'dmg']),
        parity_command(['build', '--format', 'pkg']),
        parity_command(['build', '--format', 'msix']),
        parity_command(['build', '--format', 'msi']),
        parity_command(['build', '--format', 'exe']),
        parity_command(['build', '--format']),
        parity_command(['build', '--output']),
        parity_command(['build', '--output', 'a', '--output', 'b']),
        parity_command(['build', '--sign']),
        parity_command(['build', '--frobnicate']),
        parity_command(['build', '.', '..']),
        parity_command(['build', 'missing']),
        parity_command(['build', '--format', 'all', '--format', 'msi']),
    ]];
    $cases[] = ['name' => 'build-missing-tools', 'tools' => ['ldd', 'php', 'tar', 'dpkg-deb'], 'setup' => static function (string $work): void {
        parity_app($work);
        parity_tools($work);
    }, 'commands' => [
        parity_command(['build', '--format', 'rpm']),
        parity_command(['build', '--format', 'appimage']),
        parity_command(['build', '--format', 'portable']),
        parity_command(['build', '--format', 'deb', '--output', '../deb']),
    ]];
    $cases[] = ['name' => 'build-no-ldd', 'tools' => ['php', 'tar', 'gzip'], 'setup' => static function (string $work): void {
        parity_app($work);
        parity_tools($work);
    }, 'commands' => [parity_command(['build'])]];
    $cases[] = ['name' => 'build-tool-failures', 'setup' => static function (string $work): void {
        parity_app($work);
        parity_tools($work);
        parity_answer($work, 'dpkg-deb.fail', 2, '', "dpkg-deb: error: broken\n");
    }, 'commands' => [
        parity_command(['build', '--format', 'directory', '--format', 'deb']),
        parity_command(['build', '--format', 'appimage', '--format', 'deb']),
        ['step' => static function (string $work): void {
            unlink("{$work}/stub/dpkg-deb.fail.json");
            parity_answer($work, 'ldd-pam-desktop', 0, "\tlibmissing.so.1 => not found\n");
        }],
        parity_command(['build', '--format', 'directory']),
        ['step' => static function (string $work): void {
            parity_answer($work, 'ldd-pam-desktop', 3, '', "ldd: something went wrong\n");
        }],
        parity_command(['build', '--format', 'directory']),
        ['step' => static function (string $work): void {
            parity_answer($work, 'ldd-pam-desktop', 0, "\tlibc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x1)\n");
            parity_answer($work, 'php-probe', 0, (string) json_encode(['version' => '8.5.0', 'extensionDir' => "{$work}/phpext", 'extensions' => ['Core', 'sodium']]));
            unlink("{$work}/stub/php-extension_usage.json");
        }],
        parity_command(['build', '--format', 'directory']),
        ['step' => static function (string $work): void {
            parity_answer($work, 'php-probe', 1, '', "probe failed\n");
        }],
        parity_command(['build', '--format', 'directory', '--force']),
        ['step' => static function (string $work): void {
            parity_answer($work, 'php-probe', 0, 'not json');
        }],
        parity_command(['build', '--format', 'directory', '--force']),
    ]];
    $cases[] = ['name' => 'build-extensions', 'setup' => static function (string $work): void {
        parity_app($work, ['extensions' => ['intl']], 'listed');
        parity_app($work, ['extensions' => ['redis']], 'unknown');
        parity_app($work, ['extensions' => ['auto', 'gd']], 'missing');
        parity_app($work, ['extensions' => ['all', 'intl']], 'all');
        parity_app($work, ['extensions' => []], 'none');
        parity_tools($work);
    }, 'commands' => [
        parity_command(['build', '--format', 'directory'], 'listed'),
        parity_command(['build', '--format', 'directory'], 'unknown'),
        parity_command(['build', '--format', 'directory'], 'missing'),
        parity_command(['build', '--format', 'directory'], 'all'),
        parity_command(['build', '--format', 'directory'], 'none'),
    ]];
    $cases[] = ['name' => 'build-icon-errors', 'setup' => static function (string $work): void {
        parity_tools($work);
        parity_app($work, [], 'oblong');
        parity_write("{$work}/oblong/resources/icon.png", parity_png(128, 64));
        parity_app($work, [], 'tiny');
        parity_write("{$work}/tiny/resources/icon.png", parity_png(32));
        parity_app($work, [], 'notpng');
        parity_write("{$work}/notpng/resources/icon.png", 'GIF89a');
        parity_app($work, ['icon' => 'icon.svg'], 'script');
        parity_write("{$work}/script/icon.svg", '<svg><script>alert(1)</script></svg>');
        parity_app($work, ['icon' => 'icon.svg'], 'remote');
        parity_write("{$work}/remote/icon.svg", '<svg><image href="https://example.com/a.png"/></svg>');
        parity_app($work, ['icon' => 'icon.svg'], 'latin1');
        parity_write("{$work}/latin1/icon.svg", "<svg>\xe9</svg>");
        parity_app($work, ['icon' => 'missing.png'], 'missing');
        parity_app($work, ['icon' => 'outside.png'], 'outside');
        parity_write("{$work}/elsewhere.png", parity_png(128));
        symlink("{$work}/elsewhere.png", "{$work}/outside/outside.png");
        parity_app($work, ['icon' => 'icon.gif'], 'gif');
        parity_app($work, ['icon' => 'big.png'], 'big');
        parity_write("{$work}/big/big.png", parity_png(128).str_repeat("\0", 2 * 1024 * 1024));
    }, 'commands' => array_map(
        static fn (string $app): array => parity_command(['build', '--format', 'directory'], $app),
        ['oblong', 'tiny', 'notpng', 'script', 'remote', 'latin1', 'missing', 'outside', 'gif', 'big'],
    )];
    $cases[] = ['name' => 'build-project-errors', 'setup' => static function (string $work): void {
        parity_tools($work);
        parity_app($work, [], 'novendor');
        unlink("{$work}/novendor/vendor/autoload.php");
        parity_app($work, ['entry' => 'absent.php'], 'noentry');
        parity_app($work, ['applicationId' => 'com.example.pam-desktop'], 'reserved');
        parity_app($work, ['applicationId' => 'com.example.pam-desktop-php'], 'reserved-php');
        parity_app($work, [], 'nobootstrap');
        unlink("{$work}/nobootstrap/vendor/pushinbr/pam-desktop/packages/desktop/bin/pam-desktop-worker");
        parity_app($work, ['exclude' => ['vendor']], 'excludesvendor');
        parity_app($work, ['exclude' => ['src/../..']], 'excludeescape');
        parity_app($work, [], 'escape');
        symlink('/etc', "{$work}/escape/etc-link");
        parity_app($work, [], 'cycle');
        symlink('..', "{$work}/cycle/src/loop");
        parity_app($work, [], 'fifo');
        function_exists('posix_mkfifo') ? posix_mkfifo("{$work}/fifo/pipe", 0644) : exec('mkfifo -m 644 '.escapeshellarg("{$work}/fifo/pipe"));
        parity_app($work, [], 'dangling');
        symlink("{$work}/nowhere", "{$work}/dangling/broken");
        parity_write("{$work}/nomanifest/index.php", "<?php\n");
        parity_write("{$work}/badmanifest/pam-desktop.json", '{"applicationId": "Bad Id"}');
    }, 'commands' => array_map(
        static fn (string $app): array => parity_command(['build', '--format', 'directory'], $app),
        ['novendor', 'noentry', 'reserved', 'reserved-php', 'nobootstrap', 'excludesvendor', 'excludeescape', 'escape', 'cycle', 'fifo', 'dangling', 'nomanifest', 'badmanifest'],
    )];
    $cases[] = ['name' => 'build-links-and-checkout', 'setup' => static function (string $work): void {
        parity_tools($work);
        // A path repository: vendor/pushinbr/pam-desktop links outside the project.
        parity_app($work);
        $package = "{$work}/packages/pam-desktop";
        parity_write("{$package}/packages/desktop/bin/pam-desktop-worker", "#!/usr/bin/env php\n<?php // linked\n", 0755);
        parity_write("{$package}/packages/desktop/src/Linked.php", "<?php\n");
        parity_write("{$package}/README.md", "linked\n");
        parity_remove("{$work}/app/vendor/pushinbr/pam-desktop");
        symlink('../../../packages/pam-desktop', "{$work}/app/vendor/pushinbr/pam-desktop");
        symlink('src/Screens', "{$work}/app/screens-link");
        symlink('index.php', "{$work}/app/entry-link.php");
        // An example of the repository's checkout: no vendor of its own.
        $checkout = "{$work}/checkout";
        parity_write("{$checkout}/vendor/autoload.php", "<?php\n");
        parity_write("{$checkout}/vendor/composer/installed.json", '[]');
        parity_write("{$checkout}/packages/desktop/bin/pam-desktop-worker", "#!/usr/bin/env php\n<?php\n", 0755);
        parity_write("{$checkout}/packages/desktop/src/Kernel.php", "<?php\n");
        parity_write("{$checkout}/packages/desktop/resources/skeleton/index.php", "<?php\n");
        parity_write("{$checkout}/packages/desktop/composer.json", "{}\n");
        parity_write("{$checkout}/packages/desktop/LICENSE", "MIT\n");
        parity_write("{$checkout}/packages/desktop/tests/KernelTest.php", "<?php\n");
        parity_write("{$checkout}/crates/host/src/main.rs", "fn main() {}\n");
        parity_write("{$checkout}/examples/hello/pam-desktop.json", parity_json(['applicationId' => 'com.example.hello', 'name' => 'Hello']));
        parity_write("{$checkout}/examples/hello/index.php", "<?php\n");
        parity_write("{$checkout}/examples/hello/composer.json", parity_json(['repositories' => [['type' => 'path', 'url' => '../../packages/desktop']]]));
        parity_write("{$checkout}/examples/other/index.php", "<?php\n");
    }, 'commands' => [
        parity_command(['build', '--format', 'directory', '--format', 'portable']),
        parity_command(['build', '--format', 'directory'], 'checkout/examples/hello'),
    ]];
    $cases[] = ['name' => 'build-pam-runtime', 'tools' => ['ldd', 'pam', 'pam-run', 'tar', 'gzip'], 'setup' => static function (string $work): void {
        parity_app($work);
        parity_tools($work);
        parity_answer($work, 'ldd-pam-run', 0, "\tlibc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x1)\n");
    }, 'commands' => [
        parity_command(['build']),
        parity_command(['build', '--output', '../explicit', '--format', 'directory'], 'app', ['env' => ['PAM_DESKTOP_PHP' => '{work}/bin/pam']]),
        parity_command(['build', '--output', '../relative', '--format', 'directory'], 'app', ['env' => ['PAM_DESKTOP_PHP' => 'php-missing']]),
        parity_command(['build', '--output', '../nowhere', '--format', 'directory'], 'app', ['env' => ['PAM_DESKTOP_PHP' => '{work}/none/php']]),
    ]];
    return $cases;
}
