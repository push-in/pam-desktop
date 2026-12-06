<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Support;

/**
 * `std::path::Path` operations on strings: joining, parents, names and
 * component-wise prefixes, with the separators of the system PHP runs on.
 */
final class Path
{
    public static function windows(): bool
    {
        return DIRECTORY_SEPARATOR === '\\';
    }

    public static function isSeparator(string $character): bool
    {
        return $character === '/' || (self::windows() && $character === '\\');
    }

    public static function isAbsolute(string $path): bool
    {
        if (self::windows()) {
            return preg_match('/^(?:[A-Za-z]:[\\\\\/]|[\\\\\/]{2})/', $path) === 1;
        }
        return str_starts_with($path, '/');
    }

    /** `Path::join`: an absolute `$child` replaces `$base`. */
    public static function join(string $base, string ...$children): string
    {
        foreach ($children as $child) {
            if ($child === '') {
                $base = ($base === '' || self::isSeparator(substr($base, -1))) ? $base : $base.DIRECTORY_SEPARATOR;
                continue;
            }
            if (self::isAbsolute($child) || $base === '') {
                $base = $child;
            } elseif (self::isSeparator(substr($base, -1))) {
                $base .= $child;
            } else {
                $base .= DIRECTORY_SEPARATOR.$child;
            }
        }
        return $base;
    }

    /**
     * `Path::components`: the root (`/`, or a Windows prefix) then the
     * names, `.` and `..`; a `.` that does not lead is left out.
     *
     * @return list<string>
     */
    public static function components(string $path): array
    {
        $components = [];
        $rest = $path;
        if (self::windows() && preg_match('/^([A-Za-z]:)?([\\\\\/])?/', $path, $match) === 1 && $match[0] !== '') {
            $components[] = $match[0];
            $rest = substr($path, strlen($match[0]));
        } elseif (str_starts_with($path, '/')) {
            $components[] = '/';
            $rest = substr($path, 1);
        }
        $parts = preg_split(self::windows() ? '/[\\\\\/]/' : '#/#', $rest) ?: [];
        foreach ($parts as $index => $part) {
            if ($part === '' || ($part === '.' && ($index > 0 || $components !== []))) {
                continue;
            }
            $components[] = $part;
        }
        return $components;
    }

    /**

     * The plain names of a path (`Component::Normal`).

     * @return list<string>

     */
    public static function names(string $path): array
    {
        $names = [];
        foreach (self::components($path) as $index => $component) {
            if ($component === '.' || $component === '..' || ($index === 0 && (self::isAbsolute($component) || self::isSeparator(substr($component, -1)) || preg_match('/^[A-Za-z]:$/', $component) === 1))) {
                continue;
            }
            $names[] = $component;
        }
        return $names;
    }

    /** A path rebuilt from its components: `path.components().collect()`. */
    public static function normalize(string $path): string
    {
        $components = self::components($path);
        if ($components === []) {
            return '';
        }
        $first = array_shift($components);
        $result = $first;
        foreach ($components as $component) {
            $result = self::join($result, $component);
        }
        return $result;
    }

    /** `Path::parent`; `null` for a root or an empty path. */
    public static function parent(string $path): ?string
    {
        $components = self::components($path);
        if ($components === []) {
            return null;
        }
        $last = array_pop($components);
        if ($components === [] && (self::isAbsolute($last) || self::isSeparator(substr($last, -1)))) {
            return null;
        }
        if ($components === []) {
            return '';
        }
        $first = array_shift($components);
        $result = $first;
        foreach ($components as $component) {
            $result = self::join($result, $component);
        }
        return $result;
    }

    /** `Path::file_name`; `null` when the path ends in `..` or is a root. */
    public static function fileName(string $path): ?string
    {
        $components = self::components($path);
        $last = end($components);
        if ($last === false || $last === '..' || $last === '.' || self::isAbsolute($last) || self::isSeparator(substr($last, -1))) {
            return null;
        }
        return $last;
    }

    /** `Path::extension`, without the dot. */
    public static function extension(string $path): ?string
    {
        $name = self::fileName($path);
        if ($name === null || $name === '..') {
            return null;
        }
        $dot = strrpos($name, '.');
        if ($dot === false || $dot === 0) {
            return null;
        }
        return substr($name, $dot + 1);
    }

    /** `Path::file_stem`. */
    public static function fileStem(string $path): ?string
    {
        $name = self::fileName($path);
        if ($name === null) {
            return null;
        }
        $dot = strrpos($name, '.');
        return ($dot === false || $dot === 0) ? $name : substr($name, 0, $dot);
    }

    /** `Path::with_file_name`. */
    public static function withFileName(string $path, string $name): string
    {
        $parent = self::fileName($path) === null ? $path : (self::parent($path) ?? '');
        return self::join($parent, $name);
    }

    /** `Path::starts_with`: whole components. */
    public static function startsWith(string $path, string $base): bool
    {
        $components = self::components($path);
        $prefix = self::components($base);
        return array_slice($components, 0, count($prefix)) === $prefix;
    }

    /** `Path::strip_prefix`; `null` when `$base` is not a prefix. */
    public static function stripPrefix(string $path, string $base): ?string
    {
        if (!self::startsWith($path, $base)) {
            return null;
        }
        $rest = array_slice(self::components($path), count(self::components($base)));
        return implode(DIRECTORY_SEPARATOR, $rest);
    }

    /**

     * `Path::ancestors`: the path itself, then each parent.

     * @return list<string>

     */
    public static function ancestors(string $path): array
    {
        $ancestors = [];
        for ($current = $path; $current !== null; $current = self::parent($current)) {
            $ancestors[] = $current;
        }
        return $ancestors;
    }

    /**
     * `Path::canonicalize`; the error is the one the system gives.
     *
     * @throws ToolingError with only the `io::Error` text
     */
    public static function canonicalize(string $path): string
    {
        $resolved = $path === '' ? false : realpath($path);
        if ($resolved !== false && file_exists($path)) {
            return $resolved;
        }
        throw new ToolingError(Rust::osError(self::missingCause($path)));
    }

    /** Why a path cannot be resolved: a file where a directory was needed, or nothing there. */
    private static function missingCause(string $path): int
    {
        if ($path === '') {
            return 2;
        }
        $current = '';
        $components = self::components($path);
        foreach ($components as $index => $component) {
            $current = $current === '' ? $component : self::join($current, $component);
            if ($index === count($components) - 1) {
                break;
            }
            if (is_file($current)) {
                return 20;
            }
            if (!file_exists($current)) {
                return 2;
            }
        }
        if (!file_exists($current) && is_link($current)) {
            return 2;
        }
        $parent = self::parent($current);
        if ($parent !== null && $parent !== '' && is_dir($parent) && !is_executable($parent)) {
            return 13;
        }
        return 2;
    }

    /** `Path::display()` on this system: the path as it is. */
    public static function display(string $path): string
    {
        return $path;
    }
}
