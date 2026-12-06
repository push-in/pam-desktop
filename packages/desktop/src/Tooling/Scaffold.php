<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling;

use Pam\Desktop\Tooling\Json\Json;
use Pam\Desktop\Tooling\Json\JsonException;
use Pam\Desktop\Tooling\Json\JsonObject;
use Pam\Desktop\Tooling\Support\Fs;
use Pam\Desktop\Tooling\Support\Path;
use Pam\Desktop\Tooling\Support\Rust;
use Pam\Desktop\Tooling\Support\ToolingError;

/**
 * `pam-desktop init`: the files a new application starts from. Nothing that
 * exists is overwritten: the command fills in what is missing and says what
 * it left alone.
 */
final class Scaffold
{
    public const USAGE = 'usage: pam-desktop init [directory] [--name NAME] [--id APPLICATION-ID]';

    /** The skeleton of a new application, from `resources/skeleton`, in this order. */
    private const SKELETON = [
        'index.php',
        'README.md',
        'composer.json',
        '.gitignore',
        'src/app.css',
        'src/Navigation/AppRoute.php',
        'src/Navigation/AppRouter.php',
        'src/Screens/Home/HomeScreen.pam.php',
        'src/Services/Greeting.php',
        'src/Lib/Plural.php',
        'tests/HomeScreenTest.php',
    ];

    /**
     * @param list<string> $arguments
     * @return array{directory: string, name: ?string, id: ?string}
     * @throws ToolingError
     */
    public static function parse(array $arguments): array
    {
        $options = ['directory' => '.', 'name' => null, 'id' => null];
        $directory = null;
        for ($index = 0; $index < count($arguments); $index++) {
            $argument = $arguments[$index];
            if ($argument === '--name' || $argument === '--id') {
                $value = $arguments[++$index] ?? null;
                if ($value === null || preg_match('//u', $value) !== 1) {
                    throw new ToolingError("{$argument} needs a value\n".self::USAGE);
                }
                $options[substr($argument, 2)] = $value;
            } elseif (str_starts_with($argument, '-')) {
                throw new ToolingError("unknown option {$argument}\n".self::USAGE);
            } elseif ($directory === null) {
                $directory = $argument;
            } else {
                throw new ToolingError(self::USAGE);
            }
        }
        if ($directory !== null) {
            $options['directory'] = $directory;
        }
        return $options;
    }

    /** Lowercase letters, digits and dashes of `text`, starting with a letter. */
    public static function slug(string $text): string
    {
        $slug = '';
        preg_match_all('/./su', $text, $characters);
        foreach ($characters[0] as $character) {
            if (preg_match('/^[A-Za-z0-9]$/D', $character) === 1) {
                $slug .= strtolower($character);
            } elseif ($slug !== '' && !str_ends_with($slug, '-')) {
                $slug .= '-';
            }
        }
        $slug = ltrim(rtrim($slug, '-'), '0123456789-');
        return $slug === '' ? 'app' : substr($slug, 0, 40);
    }

    /**
     * Creates the starting files and returns what it did, one line per file.
     *
     * @param array{directory: string, name: ?string, id: ?string} $options
     * @return list<string>
     * @throws ToolingError
     */
    public static function init(array $options, string $skeleton, string $version): array
    {
        try {
            Fs::createDirAll($options['directory']);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot create {$options['directory']}: {$error->getMessage()}");
        }
        try {
            $directory = Path::canonicalize($options['directory']);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot resolve {$options['directory']}: {$error->getMessage()}");
        }
        $folder = Path::fileName($directory) ?? '';
        if (preg_match('//u', $folder) !== 1) {
            $folder = Rust::lossy($folder);
        }
        $name = $options['name'] ?? ($folder === '' ? 'My application' : $folder);
        $id = $options['id'] ?? 'com.example.'.self::slug($folder);

        // The identity is checked with the rules `build` applies later.
        try {
            Manifest::validateIdentifier($id);
        } catch (ToolingError $error) {
            throw new ToolingError($error->getMessage()."\n".self::USAGE);
        }
        if (Rust::trim($name) === '' || strlen($name) > 80 || Rust::hasControl($name)) {
            throw new ToolingError("the name must be 1 to 80 bytes of printable text\n".self::USAGE);
        }

        $document = new JsonObject([
            '$schema' => './vendor/pushinbr/pam-desktop/packages/desktop/resources/pam-desktop.schema.json',
            'applicationId' => $id,
            'name' => $name,
            'version' => '0.1.0',
            'entry' => Manifest::DEFAULT_ENTRY,
            'window' => new JsonObject(['width' => 960, 'height' => 640]),
        ]);
        $text = Json::encode($document)."\n";

        $report = [];
        $autoloadChanged = false;
        self::create($directory, Manifest::FILE_NAME, $text, $report);
        // Preserve Unicode and escape only PHP single-quoted string delimiters.
        $title = str_replace(['\\', '\''], ['\\\\', '\\\''], $name);
        $jsonName = substr(Json::quote($name), 1, -1);
        foreach (self::SKELETON as $path) {
            $contents = Fs::read(Path::join($skeleton, ...explode('/', $path)));
            if ($path === 'composer.json') {
                $contents = str_replace(['@SLUG@', '@VERSION@', '@NAME@'], [self::slug($folder), $version, $jsonName], $contents);
            } elseif (str_ends_with($path, '.php')) {
                $contents = str_replace('@NAME@', $title, $contents);
            } else {
                $contents = str_replace('@NAME@', $name, $contents);
            }
            if ($path === 'composer.json' && is_file(Path::join($directory, $path))) {
                $autoloadChanged = self::mergeComposer($directory, $contents, $report);
                continue;
            }
            self::create($directory, $path, $contents, $report);
        }
        if (!is_file(Path::join($directory, 'vendor', 'autoload.php'))) {
            $report[] = 'next: composer install, then pam desktop dev';
        } elseif ($autoloadChanged) {
            $report[] = 'next: composer dump-autoload (pam composer dump-autoload without a global Composer), then pam desktop dev';
        } else {
            $report[] = 'next: pam desktop dev';
        }
        return $report;
    }

    /**
     * Writes `contents` unless the file exists; reports which happened.
     *
     * @param list<string> $report
     * @throws ToolingError
     */
    private static function create(string $directory, string $name, string $contents, array &$report): void
    {
        $path = Path::join($directory, ...explode('/', $name));
        if (file_exists($path)) {
            $report[] = "[kept] {$name}";
            return;
        }
        $parent = Path::parent($path);
        if ($parent !== null) {
            try {
                Fs::createDirAll($parent);
            } catch (ToolingError $error) {
                throw new ToolingError("cannot create {$parent}: {$error->getMessage()}");
            }
        }
        try {
            Fs::write($path, $contents);
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write {$path}: {$error->getMessage()}");
        }
        $report[] = "[new]  {$name}";
    }

    /**
     * Adds to an existing `composer.json` what the skeleton needs and it
     * lacks: the `App\` autoload, the scripts and the PHP requirement.
     * Nothing it already has is changed. Returns whether it wrote.
     *
     * @param list<string> $report
     * @throws ToolingError
     */
    private static function mergeComposer(string $directory, string $skeleton, array &$report): bool
    {
        $path = Path::join($directory, 'composer.json');
        $source = @file_get_contents($path);
        try {
            if ($source === false || preg_match('//u', $source) !== 1) {
                throw new JsonException('unreadable');
            }
            $existing = Json::decode($source);
        } catch (JsonException) {
            $report[] = '[kept] composer.json (not valid JSON; add the App\\ autoload of the skeleton by hand)';
            return false;
        }
        try {
            $wantedDocument = Json::decode($skeleton);
        } catch (JsonException $error) {
            throw new ToolingError($error->getMessage());
        }
        $added = [];
        foreach (['require', 'autoload', 'scripts'] as $section) {
            $wanted = $wantedDocument instanceof JsonObject ? $wantedDocument->get($section) : null;
            if (!$wanted instanceof JsonObject) {
                continue;
            }
            if (!$existing instanceof JsonObject) {
                break;
            }
            if (!$existing->has($section)) {
                $existing->set($section, new JsonObject());
            }
            $target = $existing->get($section);
            if (!$target instanceof JsonObject) {
                continue;
            }
            $keys = $wanted->keys();
            sort($keys, SORT_STRING);
            foreach ($keys as $key) {
                $value = $wanted->get($key);
                $present = $target->has($key) ? $target->get($key) : null;
                if (!$target->has($key)) {
                    $target->set($key, Json::copy($value));
                    $added[] = "{$section}.{$key}";
                } elseif ($present instanceof JsonObject && $value instanceof JsonObject) {
                    // autoload.psr-4: add the namespaces it lacks.
                    $inners = $value->keys();
                    sort($inners, SORT_STRING);
                    foreach ($inners as $inner) {
                        if (!$present->has($inner)) {
                            $present->set($inner, Json::copy($value->get($inner)));
                            $added[] = "{$section}.{$key}.{$inner}";
                        }
                    }
                }
            }
        }
        if ($added === []) {
            $report[] = '[kept] composer.json';
            return false;
        }
        try {
            Fs::write($path, Json::encode($existing, 4)."\n");
        } catch (ToolingError $error) {
            throw new ToolingError("cannot write {$path}: {$error->getMessage()}");
        }
        $report[] = '[merged] composer.json: added '.implode(', ', $added);
        return true;
    }
}
