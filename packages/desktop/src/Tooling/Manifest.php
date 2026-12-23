<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling;

use Pam\Desktop\Tooling\Json\Json;
use Pam\Desktop\Tooling\Json\JsonBigInt;
use Pam\Desktop\Tooling\Json\JsonException;
use Pam\Desktop\Tooling\Json\JsonObject;
use Pam\Desktop\Tooling\Support\Path;
use Pam\Desktop\Tooling\Support\Rust;
use Pam\Desktop\Tooling\Support\ToolingError;

/**
 * `pam-desktop.json`, the application manifest, read for shipping: the
 * identity and distribution fields `build` and `publish-update` rely on are
 * validated by {@see application()}.
 */
final class Manifest
{
    public const FILE_NAME = 'pam-desktop.json';
    /** The script a project directory starts with unless `entry` names another. */
    public const DEFAULT_ENTRY = 'index.php';
    /** Used when the manifest declares no version: older than any release. */
    public const DEFAULT_VERSION = '0.0.0';

    private const MAX_MANIFEST_BYTES = 1024 * 1024;
    private const MAX_EXCLUSIONS = 256;
    private const MAX_EXTENSIONS = 128;
    private const MAX_URL_SCHEMES = 8;
    /** Schemes that belong to the browser, the mail client or the system. */
    private const RESERVED_URL_SCHEMES = ['http', 'https', 'file', 'mailto', 'javascript', 'data'];
    public const CATEGORIES = ['development', 'productivity', 'graphics', 'audio-video', 'network', 'utility', 'game', 'education'];
    private const POLICIES = ['manual', 'notify', 'automatic'];

    private function __construct(
        private JsonObject $document,
        /** The name of the project directory: default identity of the application. */
        private string $folder,
    ) {
    }

    /** The project `start` belongs to: the nearest directory, from `start` up, with a manifest. */
    public static function findProject(string $start): ?string
    {
        foreach (Path::ancestors($start) as $directory) {
            if (is_file(Path::join($directory, self::FILE_NAME))) {
                return $directory;
            }
        }
        return null;
    }

    /** The project of a command given none: the one the current directory is in, else `.`. */
    public static function currentProject(): string
    {
        $directory = getcwd();
        return ($directory === false ? null : self::findProject($directory)) ?? '.';
    }

    /**
     * Reads the manifest for shipping: a missing file is an empty one.
     *
     * @throws ToolingError when the file exists but is not a JSON object of a sane size
     */
    public static function read(string $project): self
    {
        $path = Path::join($project, self::FILE_NAME);
        $folder = self::folderName($project);
        if (!file_exists($path) && !is_link($path)) {
            return new self(new JsonObject(), $folder);
        }
        if (!file_exists($path)) {
            return new self(new JsonObject(), $folder);
        }
        $size = @filesize($path);
        if ($size === false) {
            throw new ToolingError("cannot read {$path}: ".Rust::lastError());
        }
        if ($size > self::MAX_MANIFEST_BYTES) {
            throw new ToolingError("{$path} is larger than one MiB");
        }
        $source = is_dir($path) ? false : @file_get_contents($path);
        if ($source === false) {
            throw new ToolingError("cannot read {$path}: ".(is_dir($path) ? Rust::osError(21) : Rust::lastError()));
        }
        try {
            $document = Json::decode($source);
        } catch (JsonException $error) {
            throw new ToolingError("{$path} is not valid JSON: {$error->getMessage()}");
        }
        if (!$document instanceof JsonObject) {
            throw new ToolingError("{$path} must contain a JSON object");
        }
        return new self($document, $folder);
    }

    private static function folderName(string $project): string
    {
        $name = Path::fileName($project);
        return ($name === null || preg_match('//u', $name) !== 1) ? 'app' : $name;
    }

    /** The document, for writing a completed copy into a bundle. */
    public function document(): JsonObject
    {
        return $this->document;
    }

    /** A string (or number) field. */
    public function text(string $key): ?string
    {
        $value = $this->document->get($key);
        if (is_string($value)) {
            return $value;
        }
        if (is_int($value) || is_float($value) || $value instanceof JsonBigInt) {
            return Json::numberText($value);
        }
        return null;
    }

    /** `entry`: the script a project directory starts with. */
    public function entry(): string
    {
        $entry = $this->document->get('entry');
        if (is_string($entry)) {
            try {
                self::validateProjectPath($entry, 'entry');
                return $entry;
            } catch (ToolingError) {
            }
        }
        return self::DEFAULT_ENTRY;
    }

    /**
     * The identity and distribution settings, validated for shipping.
     *
     * @throws ToolingError when a declared field has the wrong type or an unsafe value
     */
    public function application(): Application
    {
        $identifier = $this->document->get('applicationId');
        if ($identifier === null) {
            $identifier = $this->defaultIdentifier();
        } elseif (!is_string($identifier)) {
            throw new ToolingError('applicationId must be a string');
        }
        self::validateIdentifier($identifier);

        $name = $this->string('name');
        if ($name === null) {
            $name = self::validText($this->folder, 80, false) ? $this->folder : 'Application';
        }
        self::validateText($name, 'name', 80, false);

        $version = $this->numberOrString('version') ?? self::DEFAULT_VERSION;
        self::validateVersion($version);

        $build = $this->numberOrString('build') ?? '';
        self::validateText($build, 'build', 64, true);

        $entry = $this->string('entry') ?? self::DEFAULT_ENTRY;
        self::validateProjectPath($entry, 'entry');
        $singleInstance = $this->document->get('singleInstance');
        if ($singleInstance !== null && !is_bool($singleInstance)) {
            throw new ToolingError('singleInstance must be true or false');
        }

        $description = $this->string('description') ?? '';
        self::validateText($description, 'description', 256, true);
        $publisher = $this->string('publisher') ?? $name;
        self::validateText($publisher, 'publisher', 128, false);
        $category = $this->string('category') ?? 'utility';
        if (!in_array($category, self::CATEGORIES, true)) {
            throw new ToolingError('category must be one of '.implode(', ', self::CATEGORIES));
        }

        $icon = $this->string('icon');
        if ($icon !== null) {
            self::validateProjectPath($icon, 'icon');
            $extension = Path::extension($icon);
            if ($extension === null || !in_array(strtolower($extension), ['png', 'svg'], true) || preg_match('//u', $extension) !== 1) {
                throw new ToolingError('icon must be a PNG or SVG file of the project');
            }
        }

        $exclude = $this->stringList('exclude', self::MAX_EXCLUSIONS) ?? [];
        $required = array_map(self::normalized(...), [self::FILE_NAME, 'composer.json', 'composer.lock', 'vendor', $entry]);
        $unique = [];
        foreach ($exclude as $path) {
            self::validateProjectPath($path, 'exclude');
            $excluded = self::normalized($path);
            foreach ($required as $kept) {
                // Excluding a directory excludes what it holds.
                if (array_slice($kept, 0, count($excluded)) === $excluded) {
                    throw new ToolingError('the required project path '.Rust::debug(implode(DIRECTORY_SEPARATOR, $kept)).' cannot be excluded');
                }
            }
            $key = implode("\0", $excluded);
            if (isset($unique[$key])) {
                throw new ToolingError('exclude lists '.Rust::debug($path).' twice');
            }
            $unique[$key] = true;
        }

        $extensions = $this->stringList('extensions', self::MAX_EXTENSIONS);
        if ($extensions !== null) {
            $seen = [];
            foreach ($extensions as $extension) {
                $valid = strlen($extension) >= 1 && strlen($extension) <= 64 && preg_match('/^[a-z0-9_]+$/', $extension) === 1;
                if (!$valid || isset($seen[$extension])) {
                    throw new ToolingError('extensions lists '.Rust::debug($extension).', which is not a lowercase PHP extension name or is repeated');
                }
                $seen[$extension] = true;
            }
        }

        return new Application(
            $identifier,
            $name,
            $version,
            $build,
            $entry,
            $description,
            $publisher,
            $category,
            $icon,
            $exclude,
            $extensions,
            $this->urlSchemes(),
            $this->updates(),
        );
    }

    /**
     * `urlSchemes`: the schemes of the links that open the application.
     *
     * @return list<string>
     * @throws ToolingError
     */
    public function urlSchemes(): array
    {
        $schemes = $this->stringList('urlSchemes', self::MAX_URL_SCHEMES) ?? [];
        $unique = [];
        foreach ($schemes as $scheme) {
            if (strlen($scheme) < 2 || strlen($scheme) > 32 || preg_match('/^[a-z][a-z0-9+.\-]*$/D', $scheme) !== 1) {
                throw new ToolingError('urlSchemes lists '.Rust::debug($scheme).': a scheme is a lowercase letter followed by 1 to 31 lowercase letters, digits, +, . or -');
            }
            if (in_array($scheme, self::RESERVED_URL_SCHEMES, true)) {
                throw new ToolingError("urlSchemes cannot claim the {$scheme} scheme");
            }
            if (isset($unique[$scheme])) {
                throw new ToolingError('urlSchemes lists '.Rust::debug($scheme).' twice');
            }
            $unique[$scheme] = true;
        }
        return $schemes;
    }

    /**
     * The `updates` block.
     *
     * @return array{endpoint: string, publicKey: string, channel: string, policy: string}|null
     * @throws ToolingError
     */
    public function updates(): ?array
    {
        $block = $this->document->get('updates');
        if ($block === null) {
            return null;
        }
        if (!$block instanceof JsonObject) {
            throw new ToolingError('updates must be an object');
        }
        $keys = $block->keys();
        sort($keys, SORT_STRING);
        foreach ($keys as $key) {
            if (!in_array($key, ['endpoint', 'publicKey', 'channel', 'policy'], true)) {
                throw new ToolingError("updates.{$key} is not a known field");
            }
        }
        $text = static function (string $key) use ($block): ?string {
            if (!$block->has($key)) {
                return null;
            }
            $value = $block->get($key);
            if (!is_string($value)) {
                throw new ToolingError("updates.{$key} must be a string");
            }
            return $value;
        };
        $endpoint = $text('endpoint') ?? throw new ToolingError('updates.endpoint is required');
        self::validateUpdateUrl($endpoint, 'updates.endpoint');
        $publicKey = $text('publicKey') ?? throw new ToolingError('updates.publicKey is required');
        self::validateLowerHex($publicKey, 64, 'updates.publicKey');
        $channel = $text('channel') ?? 'stable';
        self::validateChannel($channel, 'updates.channel');
        $policy = $text('policy');
        if ($policy === null) {
            $policy = 'manual';
        } elseif (!in_array($policy, self::POLICIES, true)) {
            throw new ToolingError('updates.policy must be manual, notify or automatic');
        }
        return ['endpoint' => $endpoint, 'publicKey' => $publicKey, 'channel' => $channel, 'policy' => $policy];
    }

    /** The identifier of an application that declares none. */
    private function defaultIdentifier(): string
    {
        $slug = (string) preg_replace_callback('/./su', static fn (array $match): string => preg_match('/^[A-Za-z0-9]$/D', $match[0]) === 1 ? strtolower($match[0]) : '-', $this->folder);
        $slug = trim($slug, '-');
        $slug = Rust::takeChars($slug, 64);
        return $slug === '' ? 'dev.pam.desktop.app' : "dev.pam.desktop.app-{$slug}";
    }

    /** @throws ToolingError */
    private function string(string $key): ?string
    {
        $value = $this->document->get($key);
        if ($value === null || is_string($value)) {
            return $value;
        }
        throw new ToolingError("{$key} must be a string");
    }

    /** @throws ToolingError */
    /**
     * A string, or a whole number as its digits. A decimal number is refused:
     * JSON drops its trailing zeros, so `1.10` would ship as version 1.1, older
     * than 1.9 to the update feed (push-in/pam-team#267).
     *
     * @throws ToolingError
     */
    private function numberOrString(string $key): ?string
    {
        $value = $this->document->get($key);
        if ($value === null || is_string($value)) {
            return $value;
        }
        if (is_int($value) || $value instanceof JsonBigInt) {
            return Json::numberText($value);
        }
        if (is_float($value)) {
            throw new ToolingError("{$key} must be a string, not the number ".Json::numberText($value).': quote it ("1.10" stays 1.10, the number 1.10 reads as 1.1)');
        }
        throw new ToolingError("{$key} must be a string or a whole number");
    }

    /**
     * @return list<string>|null
     * @throws ToolingError
     */
    private function stringList(string $key, int $limit): ?array
    {
        $items = $this->document->get($key);
        if ($items === null) {
            return null;
        }
        if (!is_array($items)) {
            throw new ToolingError("{$key} must be a list of strings");
        }
        if (count($items) > $limit) {
            throw new ToolingError("{$key} lists more than {$limit} entries");
        }
        foreach ($items as $item) {
            if (!is_string($item)) {
                throw new ToolingError("{$key} must be a list of strings");
            }
        }
        /** @var list<string> $items */
        return $items;
    }

    /**

     * A project-relative path without `.` components.

     * @return list<string>

     */
    public static function normalized(string $path): array
    {
        return Path::names($path);
    }

    /**
     * A lowercase reverse-DNS identifier.
     *
     * @throws ToolingError
     */
    public static function validateIdentifier(string $identifier): void
    {
        $segments = explode('.', $identifier);
        $valid = strlen($identifier) <= 155 && count($segments) >= 2;
        foreach ($segments as $segment) {
            $valid = $valid && preg_match('/^[a-z][a-z0-9-]*$/D', $segment) === 1;
        }
        if (!$valid) {
            throw new ToolingError('applicationId '.Rust::debug($identifier).' must be a lowercase reverse-DNS name of at most 155 bytes whose segments begin with a letter and contain letters, digits or dashes');
        }
    }

    /** @throws ToolingError */
    public static function validateVersion(string $version): void
    {
        $valid = strlen($version) >= 1 && strlen($version) <= 64 && preg_match('/^[0-9][A-Za-z0-9.+\-~]*$/D', $version) === 1;
        if (!$valid) {
            throw new ToolingError('version '.Rust::debug($version).' must begin with a number and contain at most 64 letters, numbers, dots, pluses, dashes or tildes');
        }
    }

    private static function validText(string $value, int $maximumBytes, bool $allowEmpty): bool
    {
        return !((!$allowEmpty && Rust::trim($value) === '') || strlen($value) > $maximumBytes || Rust::hasControl($value));
    }

    /** @throws ToolingError */
    public static function validateText(string $value, string $label, int $maximumBytes, bool $allowEmpty): void
    {
        if (!self::validText($value, $maximumBytes, $allowEmpty)) {
            throw new ToolingError("{$label} must be printable text of at most {$maximumBytes} bytes");
        }
    }

    /**

     * A path that stays inside the project.

     * @throws ToolingError

     */
    public static function validateProjectPath(string $value, string $label): void
    {
        $drive = preg_match('/^[A-Za-z]:/', $value) === 1;
        $upwards = in_array('..', preg_split('/[\/\\\\]/', $value) ?: [], true);
        if ($value === '' || str_contains($value, "\0") || $value[0] === '/' || $value[0] === '\\' || $drive || $upwards || self::normalized($value) === []) {
            throw new ToolingError("{$label} path ".Rust::debug($value).' must be relative and inside the project');
        }
    }

    /** @throws ToolingError */
    public static function validateLowerHex(string $value, int $length, string $label): void
    {
        if (strlen($value) !== $length || preg_match('/^[0-9a-f]*$/D', $value) !== 1) {
            throw new ToolingError("{$label} must contain exactly {$length} lowercase hexadecimal characters");
        }
    }

    /**

     * The name of an update channel or of a processor architecture.

     * @throws ToolingError

     */
    public static function validateChannel(string $value, string $label): void
    {
        if (strlen($value) > 64 || preg_match('/^[A-Za-z][A-Za-z0-9._\-]*$/D', $value) !== 1) {
            throw new ToolingError("{$label} must begin with a letter and contain at most 64 letters, numbers, dots, dashes or underscores");
        }
    }

    /**
     * A URL updates may be fetched from: HTTPS, without credentials or fragment.
     *
     * @throws ToolingError
     */
    public static function validateUpdateUrl(string $value, string $label): void
    {
        $url = self::parseUrl($value);
        if (strlen($value) > 2048 || str_contains($value, '#') || $url === null || $url['credentials'] || $url['scheme'] !== 'https') {
            throw new ToolingError("{$label} must be an HTTPS URL without credentials or fragment");
        }
    }

    /**
     * The parts of an absolute URL the host checks (`modules::http::parse_url`).
     *
     * @return array{scheme: string, host: string, port: ?int, credentials: bool, ipv6: bool}|null
     */
    public static function parseUrl(string $url): ?array
    {
        if (preg_match('/[\x00-\x20\x7f-\xff\\\\]/', $url) === 1) {
            return null;
        }
        $separator = strpos($url, '://');
        if ($separator === false) {
            return null;
        }
        $scheme = substr($url, 0, $separator);
        $rest = substr($url, $separator + 3);
        if (preg_match('/^[A-Za-z][A-Za-z0-9+\-.]*$/D', $scheme) !== 1) {
            return null;
        }
        $authority = substr($rest, 0, strcspn($rest, '/?#'));
        $at = strrpos($authority, '@');
        $credentials = $at !== false;
        $hostPort = $at === false ? $authority : substr($authority, $at + 1);
        $ipv6 = false;
        if (str_starts_with($hostPort, '[')) {
            $close = strpos($hostPort, ']');
            if ($close === false) {
                return null;
            }
            $host = substr($hostPort, 1, $close - 1);
            if (filter_var($host, FILTER_VALIDATE_IP, FILTER_FLAG_IPV6) === false) {
                return null;
            }
            $after = substr($hostPort, $close + 1);
            if ($after === '') {
                $port = null;
            } elseif ($after[0] === ':') {
                $port = substr($after, 1);
            } else {
                return null;
            }
            $ipv6 = true;
        } else {
            $colon = strrpos($hostPort, ':');
            $host = $colon === false ? $hostPort : substr($hostPort, 0, $colon);
            $port = $colon === false ? null : substr($hostPort, $colon + 1);
            if ($host === '' || preg_match('/^[A-Za-z0-9\-._]+$/D', $host) !== 1) {
                return null;
            }
        }
        if ($port !== null) {
            if (strlen($port) > 5 || preg_match('/^[0-9]+$/D', $port) !== 1 || (int) $port > 65535) {
                return null;
            }
            $port = (int) $port;
        }
        return ['scheme' => strtolower($scheme), 'host' => strtolower($host), 'port' => $port, 'credentials' => $credentials, 'ipv6' => $ipv6];
    }
}
