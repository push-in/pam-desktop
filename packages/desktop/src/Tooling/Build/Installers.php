<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Build;

use Pam\Desktop\Tooling\Application;
use Pam\Desktop\Tooling\Support\Fs;
use Pam\Desktop\Tooling\Support\Path;
use Pam\Desktop\Tooling\Support\Process;
use Pam\Desktop\Tooling\Support\ToolingError;
use Pam\Desktop\Tooling\Windows\LauncherIcon;

/**
 * The archives and installers of a staged bundle, made by the packaging
 * tools of each system, and the files those tools read (desktop entries,
 * `Info.plist`, `AppxManifest.xml`, the WiX source).
 */
final class Installers
{
    /** The parts of the bundle a system package installs below `/opt`. */
    private const INSTALLED_BUNDLE_ENTRIES = ['app', 'bin', 'lib', 'etc', 'runtime', BundleManifest::MANIFEST];
    /**
     * The directories of a bundle that hold code the system must trust. The
     * `share` of a PAM runtime (PHP sources and ICU data) is not code.
     */
    private const SIGNED_DIRECTORIES = ['bin', 'lib', BundleManifest::PHP_BIN, BundleManifest::PHP_LIB, BundleManifest::PHP_EXTENSIONS, BundleManifest::PHP_ROOT.'/libexec'];
    /** The images of a launcher's icon, in pixels. */
    public const LAUNCHER_ICON_SIZES = [['16.png', 16], ['32.png', 32], ['48.png', 48], ['256.png', 256]];

    /** PHP's JIT writes and runs code at run time, which the hardened runtime only allows with these. */
    public const MACOS_RUNTIME_ENTITLEMENTS = <<<'XML'
        <?xml version="1.0" encoding="UTF-8"?>
        <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "https://www.apple.com/DTDs/PropertyList-1.0.dtd">
        <plist version="1.0">
        <dict>
          <key>com.apple.security.cs.allow-jit</key><true/>
          <key>com.apple.security.cs.allow-unsigned-executable-memory</key><true/>
        </dict>
        </plist>

        XML;

    /**
     * @param list<string> $command
     * @param array<string, string> $environment
     * @throws ToolingError
     */
    public static function runTool(array $command, string $tool, array $environment = []): void
    {
        try {
            $status = Process::status($command, $environment);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot start {$tool}: {$error->getMessage()}");
        }
        if (!Process::success($status)) {
            throw new ToolingError("{$tool} failed with status ".Process::describe($status));
        }
    }

    /**
     * The update-ready archive: the bundle directory (the `.app` on macOS).
     * On Linux, entry order, ownership, timestamps and the gzip header are
     * fixed, so the same inputs give the same bytes.
     *
     * @throws ToolingError
     */
    public static function portableArchive(PackageContext $package, string $output, int $sourceDateEpoch): void
    {
        $bundleName = Path::fileName($package->bundle) ?? throw new ToolingError('the bundle name is not valid UTF-8');
        if ($package->platform->linux()) {
            self::runTool([
                'tar', '--sort=name', "--mtime=@{$sourceDateEpoch}", '--owner=0', '--group=0', '--numeric-owner',
                '--use-compress-program', 'gzip -n', '-cf', $output, '-C', $package->workspace, $bundleName,
            ], 'tar');
        } elseif ($package->platform->macos()) {
            $application = self::macosApplication($package);
            self::runTool(['ditto', '-c', '-k', '--sequesterRsrc', '--keepParent', $application, $output], 'ditto');
        } else {
            self::runTool(
                ['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', 'Compress-Archive -LiteralPath $env:PAM_ARCHIVE_SOURCE -DestinationPath $env:PAM_ARCHIVE_OUTPUT -CompressionLevel Optimal -Force'],
                'the portable archive tool',
                ['PAM_ARCHIVE_SOURCE' => $package->bundle, 'PAM_ARCHIVE_OUTPUT' => $output],
            );
        }
    }

    /**
     * Stages `/opt/<id>`, the launcher link, the desktop entry and the icon
     * the way Debian and RPM packages install them.
     *
     * @throws ToolingError
     */
    private static function stageSystemTree(PackageContext $package, string $root): void
    {
        $application = $package->application;
        $installed = "/opt/{$application->identifier}/bin/{$package->names['executable']}";
        $applicationRoot = Path::join($root, 'opt', $application->identifier);
        Fs::createDirAll($applicationRoot);
        foreach (self::INSTALLED_BUNDLE_ENTRIES as $entry) {
            $source = Path::join($package->bundle, $entry);
            if (file_exists($source)) {
                self::hardlinkOrCopy($source, Path::join($applicationRoot, $entry));
            }
        }
        $applications = Path::join($root, 'usr/share/applications');
        Fs::createDirAll($applications);
        try {
            Fs::write(Path::join($applications, "{$application->identifier}.desktop"), self::desktopEntry($application, $installed));
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write the desktop entry: {$error->getMessage()}");
        }
        $sourceIcon = self::bundleIconPath($package->bundle, $application, $package->icon);
        $relativeIcon = Path::stripPrefix($sourceIcon, $package->bundle) ?? throw new ToolingError('prefix not found');
        $destinationIcon = Path::join($root, 'usr', $relativeIcon);
        $parent = Path::parent($destinationIcon);
        if ($parent !== null) {
            Fs::createDirAll($parent);
        }
        self::hardlinkOrCopy($sourceIcon, $destinationIcon);
        $usrBin = Path::join($root, 'usr/bin');
        Fs::createDirAll($usrBin);
        self::symlink($installed, Path::join($usrBin, $package->names['executable']));
    }

    /** @throws ToolingError */
    public static function symlink(string $target, string $link): void
    {
        if (DIRECTORY_SEPARATOR === '\\') {
            throw new ToolingError("cannot create the link {$link}: links are a Unix packaging feature");
        }
        try {
            Fs::symlink($target, $link);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot create the link {$link}: {$error->getMessage()}");
        }
    }

    public static function packageDescription(Application $application): string
    {
        return $application->description === '' ? $application->name : $application->description;
    }

    /** @throws ToolingError */
    public static function debian(PackageContext $package, string $output, int $sourceDateEpoch): void
    {
        $application = $package->application;
        $root = Path::join($package->workspace, 'debian-root');
        self::stageSystemTree($package, $root);
        $control = Path::join($root, 'DEBIAN');
        Fs::createDirAll($control);
        $text = sprintf(
            "Package: %s\nVersion: %s\nSection: %s\nPriority: optional\nArchitecture: %s\nMaintainer: %s\nInstalled-Size: %d\nDepends: %s\nDescription: %s\n %s\n",
            $application->identifier,
            $application->version,
            self::debianSection($application->category),
            self::debianArchitecture($package->names['architecture']),
            $application->publisher,
            intdiv(self::directoryBytes($root) + 1023, 1024),
            implode(', ', $package->system['debian']),
            $application->name,
            self::packageDescription($application),
        );
        try {
            Fs::write(Path::join($control, 'control'), $text);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write the Debian control file: {$error->getMessage()}");
        }
        self::normalizePermissions($root);
        self::runTool(['dpkg-deb', '--root-owner-group', '--build', $root, $output], 'dpkg-deb', ['SOURCE_DATE_EPOCH' => (string) $sourceDateEpoch]);
    }

    /** @throws ToolingError */
    public static function appImage(PackageContext $package, string $output): void
    {
        $application = $package->application;
        $executable = $package->names['executable'];
        $appDir = Path::join($package->workspace, "{$executable}.AppDir");
        self::hardlinkOrCopy($package->bundle, Path::join($appDir, 'usr/lib', $application->identifier));
        $usrBin = Path::join($appDir, 'usr/bin');
        Fs::createDirAll($usrBin);
        self::symlink("../lib/{$application->identifier}/bin/{$executable}", Path::join($usrBin, $executable));
        $desktopName = "{$application->identifier}.desktop";
        try {
            Fs::write(Path::join($appDir, $desktopName), self::desktopEntry($application, $executable));
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write the AppImage desktop entry: {$error->getMessage()}");
        }
        $iconName = $application->identifier.'.'.self::iconExtension($package->icon);
        try {
            Fs::copy($package->icon, Path::join($appDir, $iconName));
        } catch (ToolingError $error) {
            throw new ToolingError("cannot copy the AppImage icon: {$error->getMessage()}");
        }
        self::symlink($desktopName, Path::join($appDir, 'AppRun.desktop'));
        Packager::writeScript(
            Path::join($appDir, 'AppRun'),
            "#!/bin/sh\nset -eu\nHERE=\$(CDPATH= cd -- \"\$(dirname -- \"\$0\")\" && pwd)\nexec \"\$HERE/usr/bin/{$executable}\" \"\$@\"\n",
        );
        self::runTool(['appimagetool', $appDir, $output], 'appimagetool', ['ARCH' => self::linuxArchitecture($package->names['architecture'], 'AppImage')]);
    }

    /** @throws ToolingError */
    public static function rpm(PackageContext $package, string $output): void
    {
        $application = $package->application;
        $executable = $package->names['executable'];
        $top = Path::join($package->workspace, 'rpmbuild');
        $payload = Path::join($package->workspace, 'rpm-payload');
        self::stageSystemTree($package, $payload);
        $specs = Path::join($top, 'SPECS');
        Fs::createDirAll($specs);
        $spec = sprintf(
            "Name: %s\nVersion: %s\nRelease: 1%%{?dist}\nSummary: %s\nLicense: Proprietary\nBuildArch: %s\nRequires: %s\n\n%%description\n%s\n\n%%install\nmkdir -p %%{buildroot}\ncp -a %s/* %%{buildroot}/\n\n%%files\n/opt/%s\n/usr/bin/%s\n/usr/share/applications/%s.desktop\n/usr/share/icons\n",
            $executable,
            str_replace('-', '~', $application->version),
            self::rpmEscape($application->name),
            self::linuxArchitecture($package->names['architecture'], 'RPM'),
            implode(', ', $package->system['rpm']),
            self::rpmEscape(self::packageDescription($application)),
            $payload,
            $application->identifier,
            $executable,
            $application->identifier,
        );
        $specPath = Path::join($specs, "{$executable}.spec");
        try {
            Fs::write($specPath, $spec);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write the RPM spec: {$error->getMessage()}");
        }
        self::runTool(['rpmbuild', '-bb', '--define', "_topdir {$top}", $specPath], 'rpmbuild');
        $built = self::findSingleExtension(Path::join($top, 'RPMS'), 'rpm');
        try {
            Fs::rename($built, $output);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot stage the RPM: {$error->getMessage()}");
        }
    }

    /** @throws ToolingError */
    public static function linuxArchitecture(string $architecture, string $format): string
    {
        return match ($architecture) {
            'x86_64' => 'x86_64',
            'aarch64' => 'aarch64',
            default => throw new ToolingError("unsupported {$format} architecture ".\Pam\Desktop\Tooling\Support\Rust::debug($architecture)),
        };
    }

    public static function rpmEscape(string $value): string
    {
        return str_replace('%', '%%', str_replace(["\n", "\r"], ' ', $value));
    }

    /** @throws ToolingError */
    private static function findSingleExtension(string $root, string $extension): string
    {
        $matches = [];
        $directories = [$root];
        while (($directory = array_pop($directories)) !== null) {
            try {
                $names = Fs::readDir($directory);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot inspect {$directory}: {$error->getMessage()}");
            }
            foreach ($names as $name) {
                $path = Path::join($directory, $name);
                if (is_dir($path)) {
                    $directories[] = $path;
                } elseif (Path::extension($path) === $extension) {
                    $matches[] = $path;
                }
            }
        }
        if (count($matches) === 1) {
            return $matches[0];
        }
        throw new ToolingError("expected exactly one .{$extension} artifact, found ".count($matches));
    }

    /**
     * The `.app`: the bundle below `Contents/Resources/runtime` and a
     * launcher that tells the updater to replace the whole application.
     *
     * @throws ToolingError
     */
    public static function macosApplication(PackageContext $package): string
    {
        $executableName = $package->names['executable'];
        $application = Path::join($package->workspace, "{$executableName}.app");
        if (file_exists($application)) {
            return $application;
        }
        $contents = Path::join($application, 'Contents');
        $macos = Path::join($contents, 'MacOS');
        $resources = Path::join($contents, 'Resources');
        Fs::createDirAll($macos);
        Fs::createDirAll($resources);
        self::hardlinkOrCopy($package->bundle, Path::join($resources, 'runtime'));
        $executable = Path::join($macos, $executableName);
        Packager::writeScript(
            $executable,
            "#!/bin/sh\nset -eu\nAPP=\$(CDPATH= cd -- \"\$(dirname -- \"\$0\")/../..\" && pwd)\nexport PAM_DESKTOP_UPDATE_ROOT=\"\$APP\"\nexec \"\$APP/Contents/Resources/runtime/bin/{$executableName}\" \"\$@\"\n",
        );
        $iconName = 'AppIcon.'.self::iconExtension($package->icon);
        try {
            Fs::copy($package->icon, Path::join($resources, $iconName));
        } catch (ToolingError $error) {
            throw new ToolingError("cannot copy the macOS application icon: {$error->getMessage()}");
        }
        try {
            Fs::write(Path::join($contents, 'Info.plist'), self::macosInfoPlist($package->application, $executableName, $iconName));
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write the macOS Info.plist: {$error->getMessage()}");
        }
        if ($package->sign) {
            self::signMacosPath($executable, null);
            self::signMacosPath($application, null);
        }
        return $application;
    }

    public static function macosInfoPlist(Application $application, string $executable, string $iconName): string
    {
        $version = self::xmlEscape(self::numericVersion($application->version, 3));
        $build = $application->build === '' ? $version : self::xmlEscape(self::numericVersion($application->build, 3));
        $name = self::xmlEscape($application->name);
        $executable = self::xmlEscape($executable);
        $icon = self::xmlEscape($iconName);
        $identifier = self::xmlEscape($application->identifier);
        $urlTypes = self::macosUrlTypes($application);
        return <<<PLIST
            <?xml version="1.0" encoding="UTF-8"?>
            <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "https://www.apple.com/DTDs/PropertyList-1.0.dtd">
            <plist version="1.0">
            <dict>
              <key>CFBundleDevelopmentRegion</key><string>en</string>
              <key>CFBundleDisplayName</key><string>{$name}</string>
              <key>CFBundleExecutable</key><string>{$executable}</string>
              <key>CFBundleIconFile</key><string>{$icon}</string>
              <key>CFBundleIdentifier</key><string>{$identifier}</string>
              <key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
              <key>CFBundleName</key><string>{$name}</string>
              <key>CFBundlePackageType</key><string>APPL</string>
              <key>CFBundleShortVersionString</key><string>{$version}</string>
              <key>CFBundleVersion</key><string>{$build}</string>
              <key>LSMinimumSystemVersion</key><string>12.0</string>
              <key>NSHighResolutionCapable</key><true/>
            {$urlTypes}</dict>
            </plist>

            PLIST;
    }

    /** `CFBundleURLTypes`: the schemes macOS opens the application for. */
    private static function macosUrlTypes(Application $application): string
    {
        if ($application->urlSchemes === []) {
            return '';
        }
        $schemes = implode('', array_map(static fn (string $scheme): string => '<string>'.self::xmlEscape($scheme).'</string>', $application->urlSchemes));
        return "  <key>CFBundleURLTypes</key>\n  <array>\n    <dict>\n      <key>CFBundleURLName</key><string>".self::xmlEscape($application->identifier)."</string>\n      <key>CFBundleURLSchemes</key><array>{$schemes}</array>\n    </dict>\n  </array>\n";
    }

    /** The first `parts` numbers of a version, as Apple and Windows want them. */
    public static function numericVersion(string $version, int $parts): string
    {
        $numbers = [];
        foreach (preg_split('/[^0-9]+/', $version) ?: [] as $value) {
            if ($value === '') {
                continue;
            }
            if (count($numbers) === $parts) {
                break;
            }
            $trimmed = ltrim($value, '0');
            $numbers[] = (strlen($trimmed) > 5 || (int) $trimmed > 65535) ? 65535 : (int) $trimmed;
        }
        while (count($numbers) < $parts) {
            $numbers[] = 0;
        }
        return implode('.', $numbers);
    }

    /** @throws ToolingError */
    public static function dmg(PackageContext $package, string $output): void
    {
        $application = self::macosApplication($package);
        self::runTool(['hdiutil', 'create', '-ov', '-format', 'UDZO', '-volname', $package->application->name, '-srcfolder', $application, $output], 'hdiutil');
        if ($package->sign) {
            self::signMacosPath($output, null);
            self::notarizeMacos($output);
        }
    }

    /** @throws ToolingError */
    public static function pkg(PackageContext $package, string $output): void
    {
        $application = self::macosApplication($package);
        $root = Path::join($package->workspace, 'pkg-root');
        $applications = Path::join($root, 'Applications');
        Fs::createDirAll($applications);
        self::hardlinkOrCopy($application, Path::join($applications, Path::fileName($application) ?? ''));
        $command = ['pkgbuild', '--root', $root, '--identifier', $package->application->identifier, '--version', $package->application->version];
        if ($package->sign) {
            // Only a G2 Developer ID Installer certificate keeps installing
            // after 2027-02-01 (InstallerIdentity).
            $identity = InstallerIdentity::resolve(Packager::requireVariable('PAM_MACOS_INSTALLER_IDENTITY', 'signed PKG builds'));
            array_push($command, '--sign', $identity, '--timestamp');
        }
        $command[] = $output;
        self::runTool($command, 'pkgbuild');
        if ($package->sign) {
            InstallerIdentity::verifyPackage($output);
            self::notarizeMacos($output);
        }
    }

    /** @throws ToolingError */
    public static function msix(PackageContext $package, string $output): void
    {
        if (self::iconExtension($package->icon) !== 'png') {
            throw new ToolingError('MSIX packaging requires a PNG application icon');
        }
        if (strlen($package->application->identifier) > 50) {
            throw new ToolingError('MSIX application identifiers must contain at most 50 characters');
        }
        $root = Path::join($package->workspace, 'msix-root');
        $assets = Path::join($root, 'Assets');
        Fs::createDirAll($assets);
        self::hardlinkOrCopy($package->bundle, Path::join($root, 'runtime'));
        self::renderWindowsIcons($package->icon, $assets, [['StoreLogo.png', 50], ['Square44x44Logo.png', 44], ['Square150x150Logo.png', 150]]);
        $publisher = getenv('PAM_WINDOWS_PUBLISHER');
        $publisher = $publisher === false ? 'CN=Pam Desktop Development' : $publisher;
        try {
            Fs::write(Path::join($root, 'AppxManifest.xml'), self::windowsAppxManifest($package->application, $package->names, $publisher));
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write AppxManifest.xml: {$error->getMessage()}");
        }
        self::runTool(['makeappx.exe', 'pack', '/o', '/d', $root, '/p', $output], 'makeappx.exe');
        if ($package->sign) {
            self::signWindowsPath($output);
        }
    }

    /**
     * The PowerShell command that draws the PNG named by `PAM_ICON_SOURCE`
     * at each size of `renditions`, into `PAM_ICON_OUTPUT`.
     *
     * @param list<array{string, int}> $renditions
     */
    public static function windowsIconScript(array $renditions): string
    {
        $list = implode(',', array_map(static fn (array $rendition): string => "@('{$rendition[0]}',{$rendition[1]})", $renditions));
        return "Add-Type -AssemblyName System.Drawing; \$source=[System.Drawing.Image]::FromFile(\$env:PAM_ICON_SOURCE); foreach(\$asset in @({$list})){\$bitmap=New-Object System.Drawing.Bitmap(\$asset[1],\$asset[1]);\$graphics=[System.Drawing.Graphics]::FromImage(\$bitmap);\$graphics.InterpolationMode=[System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic;\$graphics.DrawImage(\$source,0,0,\$asset[1],\$asset[1]);\$bitmap.Save((Join-Path \$env:PAM_ICON_OUTPUT \$asset[0]),[System.Drawing.Imaging.ImageFormat]::Png);\$graphics.Dispose();\$bitmap.Dispose()};\$source.Dispose()";
    }

    /**
     * Renders a PNG icon at other sizes with the imaging of .NET.
     *
     * @param list<array{string, int}> $renditions
     * @throws ToolingError
     */
    public static function renderWindowsIcons(string $icon, string $output, array $renditions): void
    {
        self::runTool(
            ['powershell.exe', '-NoProfile', '-NonInteractive', '-Command', self::windowsIconScript($renditions)],
            'the Windows icon renderer',
            ['PAM_ICON_SOURCE' => $icon, 'PAM_ICON_OUTPUT' => $output],
        );
    }

    /**
     * Gives the Windows launcher the icon of the application. Returns a
     * note when the icon cannot be made: only a PNG is rendered there.
     *
     * @throws ToolingError
     */
    public static function setLauncherIcon(string $launcher, string $icon, string $workspace): ?string
    {
        if (self::iconExtension($icon) !== 'png') {
            return 'the launcher has no icon of its own: on Windows it is made from a PNG application icon (`icon` in the manifest)';
        }
        $rendered = Path::join($workspace, 'launcher-icon');
        try {
            Fs::createDirAll($rendered);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot create {$rendered}: {$error->getMessage()}");
        }
        // PowerShell may be missing or blocked by policy: the bundle is still made.
        try {
            self::renderWindowsIcons($icon, $rendered, self::LAUNCHER_ICON_SIZES);
        } catch (ToolingError $error) {
            return "the launcher has no icon of its own: rendering the application icon failed ({$error->getMessage()})";
        }
        $images = [];
        foreach (self::LAUNCHER_ICON_SIZES as [$name]) {
            $path = Path::join($rendered, $name);
            try {
                $images[] = Fs::read($path);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot read the rendered icon {$path}: {$error->getMessage()}");
            }
        }
        LauncherIcon::write($launcher, LauncherIcon::resources($images));
        return null;
    }

    public static function windowsArchitecture(string $architecture): string
    {
        return match ($architecture) {
            'x86_64' => 'x64',
            'aarch64' => 'arm64',
            default => $architecture,
        };
    }

    /** @param array<string, string> $names */
    public static function windowsAppxManifest(Application $application, array $names, string $publisher): string
    {
        $identifier = self::xmlEscape($application->identifier);
        $signer = self::xmlEscape($publisher);
        $version = self::numericVersion($application->version, 4);
        $architecture = self::windowsArchitecture($names['architecture']);
        $name = self::xmlEscape($application->name);
        $publisherName = self::xmlEscape($application->publisher);
        $description = self::xmlEscape(self::packageDescription($application));
        $executable = self::xmlEscape($names['executable']);
        $protocols = self::windowsAppxProtocols($application);
        return <<<XML
            <?xml version="1.0" encoding="utf-8"?>
            <Package xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10"
                     xmlns:uap="http://schemas.microsoft.com/appx/manifest/uap/windows10"
                     xmlns:rescap="http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities"
                     IgnorableNamespaces="uap rescap">
              <Identity Name="{$identifier}" Publisher="{$signer}" Version="{$version}" ProcessorArchitecture="{$architecture}"/>
              <Properties>
                <DisplayName>{$name}</DisplayName>
                <PublisherDisplayName>{$publisherName}</PublisherDisplayName>
                <Logo>Assets\StoreLogo.png</Logo>
                <Description>{$description}</Description>
              </Properties>
              <Resources><Resource Language="en-us"/></Resources>
              <Dependencies><TargetDeviceFamily Name="Windows.Desktop" MinVersion="10.0.17763.0" MaxVersionTested="10.0.26100.0"/></Dependencies>
              <Applications>
                <Application Id="App" Executable="runtime\bin\\{$executable}.exe" EntryPoint="Windows.FullTrustApplication">
                  <uap:VisualElements DisplayName="{$name}" Description="{$description}" BackgroundColor="transparent"
                      Square44x44Logo="Assets\Square44x44Logo.png" Square150x150Logo="Assets\Square150x150Logo.png"/>
            {$protocols}    </Application>
              </Applications>
              <Capabilities><rescap:Capability Name="runFullTrust"/></Capabilities>
            </Package>

            XML;
    }

    /** The `windows.protocol` extensions: Windows starts the application with the link as its argument. */
    private static function windowsAppxProtocols(Application $application): string
    {
        if ($application->urlSchemes === []) {
            return '';
        }
        $extensions = '';
        foreach ($application->urlSchemes as $scheme) {
            $extensions .= '        <uap:Extension Category="windows.protocol"><uap:Protocol Name="'.self::xmlEscape($scheme)."\"/></uap:Extension>\n";
        }
        return "      <Extensions>\n{$extensions}      </Extensions>\n";
    }

    /** @throws ToolingError */
    public static function msi(PackageContext $package, string $output): void
    {
        $architecture = $package->names['architecture'];
        if ($architecture !== 'x86_64' && $architecture !== 'aarch64') {
            throw new ToolingError('unsupported MSI architecture '.\Pam\Desktop\Tooling\Support\Rust::debug($architecture));
        }
        $architecture = self::windowsArchitecture($architecture);
        $source = Path::join($package->workspace, 'pam-desktop.wxs');
        try {
            Fs::write($source, self::windowsWixSource($package->bundle, $package->application, $package->names));
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write the WiX source: {$error->getMessage()}");
        }
        self::runTool(['wix', 'build', '-arch', $architecture, '-o', $output, $source], 'wix');
        if ($package->sign) {
            self::signWindowsPath($output);
        }
    }

    /** @param array<string, string> $names */
    public static function windowsWixSource(string $bundle, Application $application, array $names): string
    {
        // Each scheme is registered for the user, pointing at the launcher.
        $components = '';
        $references = '';
        $name = self::xmlEscape($application->name);
        $executable = self::xmlEscape($names['executable']);
        foreach ($application->urlSchemes as $index => $scheme) {
            $scheme = self::xmlEscape($scheme);
            $components .= <<<XML
                    <Component Id="UrlScheme{$index}" Directory="INSTALLFOLDER">
                      <RegistryKey Root="HKCU" Key="Software\Classes\\{$scheme}">
                        <RegistryValue Type="string" Value="URL:{$name}" KeyPath="yes" />
                        <RegistryValue Type="string" Name="URL Protocol" Value="" />
                        <RegistryKey Key="shell\open\command">
                          <RegistryValue Type="string" Value="&quot;[INSTALLFOLDER]bin\\{$executable}.exe&quot; &quot;%1&quot;" />
                        </RegistryKey>
                      </RegistryKey>
                    </Component>

                XML;
            $references .= "<ComponentRef Id=\"UrlScheme{$index}\" />";
        }
        $publisher = self::xmlEscape($application->publisher);
        $version = self::numericVersion($application->version, 4);
        $guid = self::deterministicWindowsGuid($application->identifier);
        $files = self::xmlEscape($bundle);
        return <<<XML
            <Wix xmlns="http://wixtoolset.org/schemas/v4/wxs">
              <Package Name="{$name}" Manufacturer="{$publisher}" Version="{$version}" UpgradeCode="{$guid}" Scope="perUser">
                <MajorUpgrade DowngradeErrorMessage="A newer version is already installed." />
                <MediaTemplate EmbedCab="yes" />
                <StandardDirectory Id="LocalAppDataFolder">
                  <Directory Id="INSTALLFOLDER" Name="{$executable}">
                    <Files Include="{$files}\**" />
                  </Directory>
                </StandardDirectory>
            {$components}    <Feature Id="Main"><FilesRef Id="INSTALLFOLDER" />{$references}</Feature>
              </Package>
            </Wix>

            XML;
    }

    /** The upgrade code of the application: the same for every version. */
    public static function deterministicWindowsGuid(string $identifier): string
    {
        $digest = hash('sha256', $identifier, true);
        $group = static fn (int $start, int $end): string => strtoupper(bin2hex(substr($digest, $start, $end - $start)));
        return sprintf(
            '%s-%s-4%X%s-8%X%s-%s',
            $group(0, 4),
            $group(4, 6),
            ord($digest[6]) & 0x0F,
            $group(7, 8),
            ord($digest[8]) & 0x0F,
            $group(9, 10),
            $group(10, 16),
        );
    }

    /**
     * The files of `bundle` that are signed, in the order of the manifest.
     *
     * @return list<string>
     * @throws ToolingError
     */
    public static function signableFiles(string $bundle): array
    {
        $files = [];
        foreach (BundleManifest::files($bundle) as [$relative, $path]) {
            foreach (self::SIGNED_DIRECTORIES as $directory) {
                if (Path::startsWith($relative, $directory)) {
                    $files[] = $path;
                    break;
                }
            }
        }
        return $files;
    }

    /** @throws ToolingError */
    public static function signWindowsBundle(string $bundle): void
    {
        foreach (self::signableFiles($bundle) as $path) {
            $extension = strtolower((string) Path::extension($path));
            if ($extension === 'exe' || $extension === 'dll') {
                self::signWindowsPath($path);
            }
        }
    }

    /** @throws ToolingError */
    public static function windowsCertificateThumbprint(): string
    {
        $thumbprint = Packager::requireVariable('PAM_WINDOWS_CERTIFICATE_SHA1', 'Windows signing');
        if (preg_match('/^[0-9A-Fa-f]{40}$/D', $thumbprint) !== 1) {
            throw new ToolingError('PAM_WINDOWS_CERTIFICATE_SHA1 must be a 40-digit certificate thumbprint');
        }
        return $thumbprint;
    }

    /** @throws ToolingError */
    public static function signWindowsPath(string $path): void
    {
        $thumbprint = self::windowsCertificateThumbprint();
        $timestamp = getenv('PAM_WINDOWS_TIMESTAMP_URL');
        $timestamp = $timestamp === false ? 'http://timestamp.digicert.com' : $timestamp;
        try {
            self::runTool(['signtool.exe', 'sign', '/fd', 'SHA256', '/td', 'SHA256', '/tr', $timestamp, '/sha1', $thumbprint, $path], 'signtool.exe');
        } catch (ToolingError $error) {
            throw new ToolingError("Authenticode signing failed for {$path}: {$error->getMessage()}");
        }
    }

    /** @throws ToolingError */
    public static function signMacosBundleBinaries(string $bundle): void
    {
        $parent = Path::parent($bundle) ?? throw new ToolingError('the macOS bundle has no build workspace');
        $entitlements = Path::join($parent, 'pam-desktop-entitlements.plist');
        try {
            Fs::write($entitlements, self::MACOS_RUNTIME_ENTITLEMENTS);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write the macOS runtime entitlements: {$error->getMessage()}");
        }
        foreach (self::signableFiles($bundle) as $path) {
            self::signMacosPath($path, $entitlements);
        }
        try {
            Fs::removeFile($entitlements);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot remove the staged macOS runtime entitlements: {$error->getMessage()}");
        }
    }

    /** @throws ToolingError */
    public static function signMacosPath(string $path, ?string $entitlements): void
    {
        $identity = Packager::requireVariable('PAM_MACOS_SIGNING_IDENTITY', 'macOS signing');
        $command = ['codesign', '--force', '--options', 'runtime', '--timestamp', '--sign', $identity];
        if ($entitlements !== null) {
            array_push($command, '--entitlements', $entitlements);
        }
        $command[] = $path;
        try {
            self::runTool($command, 'codesign');
        } catch (ToolingError $error) {
            throw new ToolingError("signing {$path} failed: {$error->getMessage()}");
        }
    }

    /**

     * Notarizes and staples when `PAM_MACOS_NOTARY_PROFILE` names a keychain profile.

     * @throws ToolingError

     */
    public static function notarizeMacos(string $path): void
    {
        $profile = getenv('PAM_MACOS_NOTARY_PROFILE');
        if ($profile === false) {
            return;
        }
        self::runTool(['xcrun', 'notarytool', 'submit', $path, '--keychain-profile', $profile, '--wait'], 'Apple notarytool');
        self::runTool(['xcrun', 'stapler', 'staple', $path], 'Apple stapler');
    }

    public static function xmlEscape(string $value): string
    {
        return str_replace(['&', '<', '>', '"', "'"], ['&amp;', '&lt;', '&gt;', '&quot;', '&apos;'], $value);
    }

    /**
     * Mirrors a tree of the staged bundle with hard links, copying where
     * the file system has none.
     *
     * @throws ToolingError
     */
    public static function hardlinkOrCopy(string $source, string $destination): void
    {
        if (!file_exists($source) && !is_link($source)) {
            throw new ToolingError("cannot inspect {$source}: ".\Pam\Desktop\Tooling\Support\Rust::osError(2));
        }
        if (is_link($source)) {
            throw new ToolingError("unexpected symlink in the materialized bundle: {$source}");
        }
        if (is_dir($source)) {
            try {
                Fs::createDirAll($destination);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot create {$destination}: {$error->getMessage()}");
            }
            try {
                $names = Fs::readDir($source);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot read {$source}: {$error->getMessage()}");
            }
            foreach ($names as $name) {
                self::hardlinkOrCopy(Path::join($source, $name), Path::join($destination, $name));
            }
        } elseif (!@link($source, $destination)) {
            error_clear_last();
            try {
                Fs::copy($source, $destination);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot copy {$source}: {$error->getMessage()}");
            }
        }
    }

    /** @throws ToolingError */
    public static function directoryBytes(string $path): int
    {
        try {
            $names = Fs::readDir($path);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot read {$path}: {$error->getMessage()}");
        }
        $bytes = 0;
        foreach ($names as $name) {
            $entry = Path::join($path, $name);
            if (is_link($entry)) {
                continue;
            }
            if (is_dir($entry)) {
                $bytes += self::directoryBytes($entry);
            } elseif (is_file($entry)) {
                $bytes += (int) filesize($entry);
            }
        }
        return $bytes;
    }

    /**
     * Directories and what sits in a `bin` or `libexec` directory (or ends
     * in `.sh`) are 0755, every other file 0644: the modes of the build
     * machine do not leak into archives.
     *
     * @throws ToolingError
     */
    public static function normalizePermissions(string $root): void
    {
        if (DIRECTORY_SEPARATOR === '\\') {
            return;
        }
        self::normalizeVisit($root, $root);
    }

    /** @throws ToolingError */
    private static function normalizeVisit(string $root, string $path): void
    {
        if (is_link($path)) {
            return;
        }
        if (!file_exists($path)) {
            throw new ToolingError("cannot inspect {$path}: ".\Pam\Desktop\Tooling\Support\Rust::osError(2));
        }
        if (is_dir($path)) {
            try {
                $names = Fs::readDir($path);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot read {$path}: {$error->getMessage()}");
            }
            foreach ($names as $name) {
                self::normalizeVisit($root, Path::join($path, $name));
            }
            $mode = 0755;
        } else {
            $relative = (string) Path::stripPrefix($path, $root);
            $parent = Path::parent($relative);
            // `libexec`: the engine a PAM runtime's `bin/pam` runs.
            $program = $parent !== null && array_intersect(['bin', 'libexec'], Path::components($parent)) !== [];
            $mode = ($program || Path::extension($path) === 'sh') ? 0755 : 0644;
        }
        try {
            Fs::setMode($path, $mode);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot set the mode of {$path}: {$error->getMessage()}");
        }
    }

    public static function debianSection(string $category): string
    {
        return match ($category) {
            'development' => 'devel',
            'productivity' => 'office',
            'graphics' => 'graphics',
            'audio-video' => 'sound',
            'network' => 'net',
            'game' => 'games',
            'education' => 'education',
            default => 'utils',
        };
    }

    /** @throws ToolingError */
    public static function debianArchitecture(string $architecture): string
    {
        return match ($architecture) {
            'x86_64' => 'amd64',
            'aarch64' => 'arm64',
            default => throw new ToolingError('Debian packaging does not map the architecture '.\Pam\Desktop\Tooling\Support\Rust::debug($architecture)),
        };
    }

    public static function freedesktopCategory(string $category): string
    {
        return match ($category) {
            'development' => 'Development',
            'productivity' => 'Office',
            'graphics' => 'Graphics',
            'audio-video' => 'AudioVideo',
            'network' => 'Network',
            'game' => 'Game',
            'education' => 'Education',
            default => 'Utility',
        };
    }

    /** The desktop entry: one link per launch (`%u`), and the schemes of `urlSchemes` as MIME types. */
    public static function desktopEntry(Application $application, string $executable): string
    {
        $mimeTypes = implode('', array_map(static fn (string $scheme): string => "x-scheme-handler/{$scheme};", $application->urlSchemes));
        $mimeLine = $mimeTypes === '' ? '' : "MimeType={$mimeTypes}\n";
        return sprintf(
            "[Desktop Entry]\nType=Application\nVersion=1.5\nName=%s\nComment=%s\nExec=%s %%u\nIcon=%s\nTerminal=false\nCategories=%s;\n%sStartupWMClass=%s\n",
            self::desktopValue($application->name),
            self::desktopValue($application->description),
            $executable,
            $application->identifier,
            self::freedesktopCategory($application->category),
            $mimeLine,
            $application->identifier,
        );
    }

    private static function desktopValue(string $value): string
    {
        return str_replace(';', '\\;', str_replace('\\', '\\\\', $value));
    }

    /** @throws ToolingError */
    public static function iconExtension(string $icon): string
    {
        $extension = Path::extension($icon);
        if ($extension === null || preg_match('//u', $extension) !== 1) {
            throw new ToolingError('the application icon has no extension');
        }
        return strtolower($extension);
    }

    /**
     * Where the icon sits in the hicolor theme: `[theme directory, extension]`.
     *
     * @return array{string, string}
     * @throws ToolingError
     */
    public static function iconTheme(string $icon): array
    {
        $extension = self::iconExtension($icon);
        return [$extension === 'svg' ? 'scalable' : '512x512', $extension];
    }

    /** @throws ToolingError */
    public static function bundleIconPath(string $bundle, Application $application, string $icon): string
    {
        [$theme, $extension] = self::iconTheme($icon);
        return Path::join($bundle, "share/icons/hicolor/{$theme}/apps/{$application->identifier}.{$extension}");
    }
}
