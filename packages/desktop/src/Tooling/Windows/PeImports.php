<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Windows;

use Pam\Desktop\Tooling\Support\Path;

/**
 * The DLLs a Windows executable or library imports, read from its PE
 * import and delay-load tables, so a bundle ships the libraries beside PHP
 * that it and its extensions really load instead of every DLL of the
 * archive (the official PHP for Windows carries glib, enchant, libpq,
 * phpdbg... beside `php.exe`).
 */
final class PeImports
{
    /** The little-endian 16-bit number at `offset`, or `null` past the end. */
    public static function u16(string $bytes, int $offset): ?int
    {
        return self::number($bytes, $offset, 2, 'v');
    }

    /** The little-endian 32-bit number at `offset`, or `null` past the end. */
    public static function u32(string $bytes, int $offset): ?int
    {
        return self::number($bytes, $offset, 4, 'V');
    }

    private static function number(string $bytes, int $offset, int $size, string $format): ?int
    {
        if ($offset < 0 || $offset + $size > strlen($bytes)) {
            return null;
        }
        $value = unpack($format, $bytes, $offset);
        return ($value !== false && is_int($value[1] ?? null)) ? $value[1] : null;
    }

    /**
     * The names of the DLLs `image` imports, lowercase and sorted; `null`
     * when it is not a PE image this can read.
     *
     * @return list<string>|null
     */
    public static function imports(string $image): ?array
    {
        if (strlen($image) < 2 || substr($image, 0, 2) !== 'MZ') {
            return null;
        }
        $pe = self::u32($image, 0x3C);
        if ($pe === null || strlen($image) < $pe + 4 || substr($image, $pe, 4) !== "PE\0\0") {
            return null;
        }
        $coff = $pe + 4;
        $sections = self::u16($image, $coff + 2);
        $optionalSize = self::u16($image, $coff + 16);
        if ($sections === null || $optionalSize === null) {
            return null;
        }
        $optional = $coff + 20;
        $directories = match (self::u16($image, $optional)) {
            0x10B => $optional + 96,
            0x20B => $optional + 112,
            default => null,
        };
        if ($directories === null) {
            return null;
        }
        $directoryCount = self::u32($image, $directories - 4);
        if ($directoryCount === null) {
            return null;
        }
        $table = $optional + $optionalSize;
        $toOffset = static function (int $rva) use ($image, $sections, $table): ?int {
            for ($index = 0; $index < min($sections, 96); $index++) {
                $header = $table + $index * 40;
                $virtualSize = self::u32($image, $header + 8);
                $address = self::u32($image, $header + 12);
                $rawSize = self::u32($image, $header + 16);
                $raw = self::u32($image, $header + 20);
                if ($virtualSize === null || $address === null || $rawSize === null || $raw === null) {
                    continue;
                }
                $end = $address + max($virtualSize, $rawSize);
                // Checked as Rust does: a section past 4 GiB matches nothing.
                if ($end > 0xFFFFFFFF || $rva < $address || $rva >= $end) {
                    continue;
                }
                $offset = $rva - $address + $raw;
                if ($offset > 0xFFFFFFFF) {
                    continue;
                }
                return $offset;
            }
            return null;
        };
        $nameAt = static function (int $rva) use ($image, $toOffset): ?string {
            $start = $toOffset($rva);
            if ($start === null || $start > strlen($image)) {
                return null;
            }
            $rest = substr($image, $start, 260);
            $end = strpos($rest, "\0");
            if ($end === false || $end === 0) {
                return null;
            }
            $name = substr($rest, 0, $end);
            return preg_match('//u', $name) === 1 ? strtolower($name) : null;
        };
        $names = [];
        // 1: the import table (20-byte descriptors, name at 12); 13: the
        // delay-load table (32-byte descriptors, name at 4).
        foreach ([[1, 20, 12], [13, 32, 4]] as [$directory, $size, $nameField]) {
            if ($directory >= $directoryCount) {
                continue;
            }
            $rva = self::u32($image, $directories + $directory * 8);
            if ($rva === null) {
                return null;
            }
            if ($rva === 0) {
                continue;
            }
            $descriptor = $toOffset($rva);
            if ($descriptor === null) {
                continue;
            }
            for ($count = 0; $count < 4096; $count++) {
                if ($descriptor + $size > strlen($image)) {
                    break;
                }
                if (trim(substr($image, $descriptor, $size), "\0") === '') {
                    break;
                }
                $field = self::u32($image, $descriptor + $nameField);
                $name = $field === null ? null : $nameAt($field);
                if ($name !== null) {
                    $names[$name] = true;
                }
                $descriptor += $size;
            }
        }
        $names = array_map(strval(...), array_keys($names));
        sort($names, SORT_STRING);
        return $names;
    }

    /**
     * The DLLs of `directory` that `roots` load, directly or through one
     * another; `null` when one of the roots cannot be read as a PE image.
     *
     * @param list<string> $roots
     * @return list<string>|null
     */
    public static function neededLibraries(string $directory, array $roots): ?array
    {
        return self::resolve($directory, $roots)[0] ?? null;
    }

    /**
     * The Visual C++ runtime DLLs the images load that are not beside them:
     * `vcruntime140.dll` and friends come with the Visual C++ Redistributable,
     * which a clean Windows does not have.
     *
     * @param list<string> $roots
     * @return list<string>
     */
    public static function missingVcRuntime(string $directory, array $roots): array
    {
        $resolved = self::resolve($directory, $roots);
        return $resolved === null ? [] : array_values(array_filter($resolved[1], self::isVcRuntime(...)));
    }

    /**

     * Whether one of the images loads `name` and it is not beside them.

     * @param list<string> $roots

     */
    public static function misses(string $directory, array $roots, string $name): bool
    {
        $resolved = self::resolve($directory, $roots);
        return $resolved !== null && in_array(strtolower($name), $resolved[1], true);
    }

    /** `vcruntime140.dll`, `vcruntime140_1.dll`, `msvcp140.dll`… */
    public static function isVcRuntime(string $name): bool
    {
        $name = strtolower($name);
        return (str_starts_with($name, 'vcruntime140') || str_starts_with($name, 'msvcp140') || str_starts_with($name, 'concrt140'))
            && str_ends_with($name, '.dll');
    }

    /**
     * @param list<string> $roots
     * @return array{list<string>, list<string>}|null the needed libraries (by name) and the missing names, sorted
     */
    private static function resolve(string $directory, array $roots): ?array
    {
        $entries = @scandir($directory, SCANDIR_SORT_NONE);
        error_clear_last();
        if ($entries === false) {
            return null;
        }
        $available = [];
        foreach ($entries as $entry) {
            if ($entry === '.' || $entry === '..' || preg_match('//u', $entry) !== 1) {
                continue;
            }
            $name = strtolower($entry);
            $path = Path::join($directory, $entry);
            if (str_ends_with($name, '.dll') && is_file($path)) {
                $available[$name] = $path;
            }
        }
        $needed = [];
        $missing = [];
        $rootKeys = array_map(static fn (string $root): string => Path::normalize($root), $roots);
        $pending = $roots;
        while (($path = array_pop($pending)) !== null) {
            $image = @file_get_contents($path);
            error_clear_last();
            $names = is_string($image) ? self::imports($image) : null;
            if ($names === null) {
                // A library that cannot be read is still shipped; a root that
                // cannot be read means nothing can be decided.
                if (in_array(Path::normalize($path), $rootKeys, true)) {
                    return null;
                }
                continue;
            }
            foreach ($names as $name) {
                if (isset($available[$name])) {
                    if (!isset($needed[$name])) {
                        $needed[$name] = true;
                        $pending[] = $available[$name];
                    }
                } else {
                    $missing[$name] = true;
                }
            }
        }
        $neededNames = array_map(strval(...), array_keys($needed));
        sort($neededNames, SORT_STRING);
        $missingNames = array_map(strval(...), array_keys($missing));
        sort($missingNames, SORT_STRING);
        return [array_map(static fn (string $name): string => $available[$name], $neededNames), $missingNames];
    }
}
