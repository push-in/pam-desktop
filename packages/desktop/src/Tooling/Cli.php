<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling;

use Pam\Desktop\Tooling\Build\Packager;
use Pam\Desktop\Tooling\Support\Path;
use Pam\Desktop\Tooling\Support\ToolingError;
use Pam\Desktop\Tooling\Updates\UpdateFeed;

/**
 * The commands of `pam-desktop` that make and ship an application:
 * `init`, `build`, `update-key` and `publish-update`. They run in PHP; the
 * native host only runs applications (`dev`, `run`) and applies updates.
 */
final class Cli
{
    /** The commands the native host runs. */
    public const HOST_COMMANDS = ['dev', 'run', 'apply-update'];

    /**
     * Whether `arguments` name a command of this class (the usage and
     * `--version` included): everything but the host commands.
     *
     * @param list<string> $arguments
     */
    public static function handles(array $arguments): bool
    {
        return !in_array($arguments[0] ?? null, self::HOST_COMMANDS, true);
    }

    /**
     * Runs a command and returns its exit code.
     *
     * @param list<string> $arguments
     * @param string $version the version of PAM Desktop (`2.3.1`)
     * @param \Closure(): string $host finds the host binary a build ships
     */
    public static function run(array $arguments, string $version, \Closure $host): int
    {
        $command = array_shift($arguments);
        try {
            switch ($command) {
                case 'init':
                    $options = Scaffold::parse($arguments);
                    $majorMinor = implode('.', array_slice(explode('.', $version), 0, 2));
                    foreach (Scaffold::init($options, dirname(__DIR__, 2).'/resources/skeleton', $majorMinor) as $line) {
                        echo $line, "\n";
                    }
                    return 0;
                case 'build':
                    self::build($arguments, $version, $host);
                    return 0;
                case 'update-key':
                    self::updateKey($arguments);
                    return 0;
                case 'publish-update':
                    self::publishUpdate($arguments);
                    return 0;
                case '--version':
                case '-V':
                    echo "pam-desktop {$version}\n";
                    return 0;
                default:
                    fwrite(STDERR, self::usage($version));
                    return 64;
            }
        } catch (ToolingError $error) {
            fwrite(STDERR, "pam-desktop: {$error->getMessage()}\n");
            return 1;
        }
    }

    public static function usage(string $version): string
    {
        return "PAM Desktop {$version}\n\n"
            ."usage:\n"
            ."  pam-desktop init [directory]          write the files of a new application\n"
            ."  pam-desktop dev [app] [url] [--yes]   run with hot reload (default: current directory)\n"
            ."  pam-desktop run [app] [url] [--yes]   run the application, opened with a link\n"
            ."  (--yes: install PHP without asking when none is found)\n"
            ."  pam-desktop build [app] [options]     bundle the application and build its installers\n"
            ."  pam-desktop update-key --output FILE  create the key that signs updates\n"
            ."  pam-desktop publish-update [app] ...  sign the update feed of a release\n"
            ."  pam-desktop --version\n";
    }

    /**

     * @param list<string> $arguments

     * @param \Closure(): string $host

     * @throws ToolingError

     */
    private static function build(array $arguments, string $version, \Closure $host): void
    {
        $options = Packager::parse($arguments, Support\Platform::current());
        if ($options === null) {
            echo Packager::USAGE, "\n";
            return;
        }
        $result = Packager::build($options, $host(), $version);
        echo '[ok] Built ', count($result['artifacts']), " artifact(s):\n";
        foreach ($result['artifacts'] as $artifact) {
            echo "  {$artifact}\n";
        }
        foreach ($result['notes'] as $note) {
            echo "[info] {$note}\n";
        }
    }

    /**

     * @param list<string> $arguments

     * @throws ToolingError

     */
    private static function updateKey(array $arguments): void
    {
        if (count($arguments) !== 2 || !in_array($arguments[0], ['--output', '-o'], true)) {
            throw new ToolingError('usage: pam-desktop update-key --output <private-key-file>');
        }
        $path = $arguments[1];
        $publicKey = UpdateFeed::generateKey($path);
        echo "[ok] Private update key: {$path}\n";
        echo "[ok] Public update key: {$publicKey}\n";
    }

    /**

     * @param list<string> $arguments

     * @throws ToolingError

     */
    private static function publishUpdate(array $arguments): void
    {
        $first = $arguments[0] ?? null;
        $project = ($first !== null && preg_match('//u', $first) === 1 && !str_starts_with($first, '-'))
            ? (string) array_shift($arguments)
            : Manifest::currentProject();
        $options = UpdateFeed::parse($arguments);
        try {
            $project = Path::canonicalize($project);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot resolve {$project}: {$error->getMessage()}");
        }
        $manifest = Manifest::read($project);
        try {
            $application = $manifest->application();
        } catch (ToolingError $error) {
            throw new ToolingError(Path::join($project, Manifest::FILE_NAME).": {$error->getMessage()}");
        }
        $output = UpdateFeed::publish($application, $options);
        echo "[ok] Signed update feed: {$output}\n";
    }
}
