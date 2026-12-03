<?php

declare(strict_types=1);

/*
 * The PHP side of reference/s4_dump.rs: what the macOS and Windows code
 * paths of the tooling make, which the Linux CLI harness cannot reach.
 *
 *   php tests/tooling/cross_check.php <fixtures> <out> [pe:pe...]
 *
 * Writes the same JSON lines as the Rust dump (run with the same fixtures,
 * stub PATH and PAM_STUB_LOG); the two files and stub logs must be equal.
 * `--make-fixtures <fixtures>` writes the fixtures first.
 */

use Pam\Desktop\Tooling\Build\Installers;
use Pam\Desktop\Tooling\Build\PackageContext;
use Pam\Desktop\Tooling\Build\Packager;
use Pam\Desktop\Tooling\Manifest;
use Pam\Desktop\Tooling\Support\Platform;
use Pam\Desktop\Tooling\Support\Rust;
use Pam\Desktop\Tooling\Support\ToolingError;
use Pam\Desktop\Tooling\Windows\LauncherIcon;
use Pam\Desktop\Tooling\Windows\PeImports;

spl_autoload_register(static function (string $class): void {
    $prefix = 'Pam\\Desktop\\Tooling\\';
    if (str_starts_with($class, $prefix)) {
        $file = dirname(__DIR__, 2).'/src/Tooling/'.str_replace('\\', '/', substr($class, strlen($prefix))).'.php';
        if (is_file($file)) {
            require $file;
        }
    }
});
require_once __DIR__.'/parity_cases.php';

if (($argv[1] ?? '') === '--make-fixtures') {
    $fixtures = $argv[2];
    $apps = [
        'a-full' => ['applicationId' => 'com.example.studio-pro', 'name' => 'Studio & <Pro> "Q"', 'version' => '1.2.3-beta.4', 'build' => '20261202', 'description' => "Draw; paint & 'share'", 'publisher' => 'Example & Sons', 'category' => 'graphics', 'urlSchemes' => ['studio', 'studio-pro'], 'icon' => 'icon.png'],
        'b-minimal' => ['applicationId' => 'org.example.min', 'name' => 'Min', 'icon' => 'icon.png'],
        'c-long-id' => ['applicationId' => 'com.example.'.str_repeat('a', 45), 'name' => 'Long', 'version' => 7, 'icon' => 'icon.png'],
        'd-invalid' => ['applicationId' => 'Not Valid', 'name' => 'X'],
        'e-svg' => ['applicationId' => 'io.example.svg', 'name' => 'Vector', 'version' => '99999.1.0', 'icon' => 'icon.svg', 'category' => 'unknown-category'],
    ];
    foreach ($apps as $name => $manifest) {
        parity_write("{$fixtures}/apps/{$name}/pam-desktop.json", parity_json($manifest));
        parity_write("{$fixtures}/apps/{$name}/index.php", "<?php\n");
        parity_write("{$fixtures}/apps/{$name}/icon.png", parity_png(128));
        parity_write("{$fixtures}/apps/{$name}/icon.svg", "<svg/>\n");
    }
    foreach ([16, 32, 48, 256, 257] as $side) {
        parity_write("{$fixtures}/png/{$side}.png", parity_png($side));
    }
    parity_write("{$fixtures}/png/oblong.png", parity_png(32, 16));
    parity_write("{$fixtures}/png/gif.png", 'GIF89a');
    exit(0);
}

[$fixtures, $outFile] = [$argv[1], $argv[2]];
$peList = array_values(array_filter(explode(':', $argv[3] ?? ''), static fn (string $path): bool => $path !== ''));
$out = fopen($outFile, 'wb');
$line = static function (string $key, string $value) use ($out): void {
    // serde_json's compact form, as the Rust side writes it.
    fwrite($out, \Pam\Desktop\Tooling\Json\Json::encode(\Pam\Desktop\Tooling\Json\JsonObject::struct(['key' => $key, 'value' => $value]), null)."\n");
};
$linux = new Platform('linux', 'x86_64', 'gnu');
$names = array_values(array_diff(scandir("{$fixtures}/apps") ?: [], ['.', '..']));
sort($names, SORT_STRING);
foreach ($names as $name) {
    try {
        $application = Manifest::read("{$fixtures}/apps/{$name}")->application();
    } catch (ToolingError $error) {
        $line("{$name}/error", $error->getMessage());
        continue;
    }
    $artifact = Packager::artifactNames($application, $linux);
    $line("{$name}/plist", Installers::macosInfoPlist($application, $artifact['executable'], 'AppIcon.png'));
    $line("{$name}/appx", Installers::windowsAppxManifest($application, $artifact, 'CN=Pam Test, O=Example'));
    $line("{$name}/wix", Installers::windowsWixSource('C:\\Users\\me\\bundle', $application, $artifact));
    $line("{$name}/guid", Installers::deterministicWindowsGuid($application->identifier));
    $line("{$name}/desktop", Installers::desktopEntry($application, '/opt/app/bin/app'));
}
foreach (['1.4.2-rc.3', '2', '1.2.3', '1.99999.0', '0001.02', '', 'v', '1..2', '99999999999999999999.1', '3.65535.65536'] as $version) {
    foreach ([3, 4] as $parts) {
        $line("numeric/{$version}/{$parts}", Installers::numericVersion($version, $parts));
    }
}
$line('icon-script/launcher', Installers::windowsIconScript(Installers::LAUNCHER_ICON_SIZES));
$line('icon-script/assets', Installers::windowsIconScript([['StoreLogo.png', 50], ['Square44x44Logo.png', 44], ['Square150x150Logo.png', 150]]));
foreach (["a&b<c>\"d'e", 'plain'] as $xml) {
    $line("xml/{$xml}", Installers::xmlEscape($xml));
}
$pngs = array_values(array_diff(scandir("{$fixtures}/png") ?: [], ['.', '..']));
sort($pngs, SORT_STRING);
foreach ($pngs as $png) {
    $image = (string) file_get_contents("{$fixtures}/png/{$png}");
    try {
        $resources = LauncherIcon::resources([$image, $image]);
        $value = bin2hex($resources['group']).' ['.implode(', ', array_map(static fn (array $entry): string => "({$entry[0]}, ".strlen($entry[1]).')', $resources['images'])).']';
    } catch (ToolingError $error) {
        $value = "error: {$error->getMessage()}";
    }
    $line("icon/{$png}", $value);
}
try {
    LauncherIcon::resources([]);
    $line('icon/none', 'None');
} catch (ToolingError $error) {
    $line('icon/none', 'Some('.Rust::debug($error->getMessage()).')');
}
$set = static fn (array $names): string => '{'.implode(', ', array_map(Rust::debug(...), $names)).'}';
foreach ($peList as $image) {
    $imports = PeImports::imports((string) file_get_contents($image));
    $line("pe/{$image}/imports", $imports === null ? 'None' : 'Some('.$set($imports).')');
    $directory = dirname($image);
    $needed = PeImports::neededLibraries($directory, [$image]);
    $line("pe/{$image}/needed", $needed === null ? 'None' : 'Some(['.implode(', ', array_map(Rust::debug(...), $needed)).'])');
    $line("pe/{$image}/vc", $set(PeImports::missingVcRuntime($directory, [$image])));
    $line("pe/{$image}/misses", PeImports::misses($directory, [$image], 'WebView2Loader.DLL') ? 'true' : 'false');
}

// The installers of macOS and Windows, with every tool a stub.
$root = "{$fixtures}/apps/{$names[0]}";
$application = Manifest::read($root)->application();
$artifact = Packager::artifactNames($application, $linux);
$workspace = "{$fixtures}/workspace";
$remove = static function (string $path) use (&$remove): void {
    if (is_link($path) || is_file($path)) {
        unlink($path);
    } elseif (is_dir($path)) {
        foreach (array_diff(scandir($path) ?: [], ['.', '..']) as $entry) {
            $remove("{$path}/{$entry}");
        }
        rmdir($path);
    }
};
$result = static function (callable $run): string {
    try {
        $run();
        return 'ok';
    } catch (ToolingError $error) {
        return "error: {$error->getMessage()}";
    }
};
foreach ([false, true] as $sign) {
    foreach (['dmg' => 'macos', 'pkg' => 'macos', 'msix' => 'windows', 'msi' => 'windows'] as $format => $os) {
        $remove($workspace);
        $bundle = "{$workspace}/{$artifact['bundle']}";
        parity_write("{$bundle}/bin/app.exe", 'exe');
        parity_write("{$bundle}/runtime/php/bin/php8.dll", 'dll');
        parity_write("{$bundle}/runtime/php/bin/php", 'php');
        parity_write("{$bundle}/manifest.json", '{}');
        $package = new PackageContext(new Platform($os, 'x86_64', $os === 'macos' ? '' : 'msvc'), $workspace, $bundle, $application, $artifact, "{$root}/icon.png", ['debian' => [], 'rpm' => []], $sign);
        $output = "{$workspace}/out.{$format}";
        $line("package/{$format}/".($sign ? 'true' : 'false'), $result(static fn () => match ($format) {
            'dmg' => Installers::dmg($package, $output),
            'pkg' => Installers::pkg($package, $output),
            'msix' => Installers::msix($package, $output),
            'msi' => Installers::msi($package, $output),
        }));
        if ($sign) {
            $line("package/{$format}/sign-mac", $result(static fn () => Installers::signMacosBundleBinaries($bundle)));
            $line("package/{$format}/sign-windows", $result(static fn () => Installers::signWindowsBundle($bundle)));
        }
    }
}
$remove($workspace);
fclose($out);
