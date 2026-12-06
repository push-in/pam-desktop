<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Windows;

use Pam\Desktop\Tooling\Support\Fs;
use Pam\Desktop\Tooling\Support\ToolingError;

/**
 * The icon of a Windows launcher. The launcher of a bundle is a copy of
 * the host under the application's name, so its icon has to be written
 * into the copy: one `RT_ICON` resource per image and the `RT_GROUP_ICON`
 * that lists them, which is what the shell reads from an executable.
 *
 * Both parts are plain byte work and run on every system: the resource
 * section is rebuilt here instead of through `UpdateResourceW`, keeping
 * the resources the executable already has.
 */
final class LauncherIcon
{
    /** The largest image an icon holds, stored as 0 in its one-byte fields. */
    private const LARGEST = 256;
    private const RT_ICON = 3;
    private const RT_GROUP_ICON = 14;
    /** The group the window class of the host loads its icon from, and the first one the shell finds. */
    private const GROUP_ID = 1;
    /** US English, the language resource compilers give by default. */
    private const LANGUAGE = 0x0409;
    private const RESOURCE_DIRECTORY = 2;
    private const SECURITY_DIRECTORY = 4;

    /** The side of a square PNG image, read from its header. */
    private static function pngSide(string $image): ?int
    {
        if (substr($image, 0, 8) !== "\x89PNG\r\n\x1a\n" || substr($image, 12, 4) !== 'IHDR' || strlen($image) < 24) {
            return null;
        }
        ['width' => $width, 'height' => $height] = (array) unpack('Nwidth/Nheight', $image, 16);
        return $width === $height ? (int) $width : null;
    }

    /**
     * Builds the icon resources from PNG images, one per size. Icons hold
     * PNG images as they are since Windows Vista.
     *
     * @param list<string> $images
     * @return array{group: string, images: list<array{int, string}>}
     * @throws ToolingError
     */
    public static function resources(array $images): array
    {
        $count = count($images);
        if ($count === 0 || $count > 0xFFFF) {
            throw new ToolingError('an icon needs between 1 and 65535 images');
        }
        // GRPICONDIR: reserved, type 1 (icon), count; then 14 bytes per image.
        $group = pack('vvv', 0, 1, $count);
        $resources = [];
        foreach ($images as $index => $image) {
            $side = self::pngSide($image);
            if ($side === null || $side < 1 || $side > self::LARGEST) {
                throw new ToolingError('an icon image must be a square PNG of at most 256 pixels');
            }
            if (strlen($image) > 0xFFFFFFFF) {
                throw new ToolingError('an icon image is too large');
            }
            $id = $index + 1;
            // GRPICONDIRENTRY: width, height, colors in the palette, reserved,
            // planes, bits per pixel, bytes of the image, its RT_ICON identifier.
            $byte = $side % self::LARGEST;
            $group .= pack('CCCCvvVv', $byte, $byte, 0, 0, 1, 32, strlen($image), $id);
            $resources[] = [$id, $image];
        }
        return ['group' => $group, 'images' => $resources];
    }

    /**
     * Writes the icon into `executable`, which must not be signed yet: a
     * resource written after a signature would break it.
     *
     * @param array{group: string, images: list<array{int, string}>} $resources
     * @throws ToolingError
     */
    public static function write(string $executable, array $resources): void
    {
        $fail = static fn (string $reason): ToolingError => new ToolingError("cannot write the application icon into {$executable}: {$reason}");
        try {
            $image = Fs::read($executable);
        } catch (ToolingError $error) {
            throw $fail("reading it failed: {$error->getMessage()}");
        }
        $entries = [];
        foreach ($resources['images'] as [$id, $data]) {
            $entries[] = [self::RT_ICON, $id, $data];
        }
        $entries[] = [self::RT_GROUP_ICON, self::GROUP_ID, $resources['group']];
        try {
            $updated = self::withResources($image, $entries);
        } catch (\UnexpectedValueException $error) {
            throw $fail($error->getMessage());
        }
        try {
            Fs::write($executable, $updated);
        } catch (ToolingError $error) {
            throw $fail("writing it failed: {$error->getMessage()}");
        }
    }

    /**
     * The image with `entries` (`[type, id, data]`, language US English)
     * added to its resources, replacing the same type, id and language.
     *
     * @param list<array{int, int, string}> $entries
     * @throws \UnexpectedValueException
     */
    public static function withResources(string $image, array $entries): string
    {
        $pe = new PeImage($image);
        if ($pe->directory(self::SECURITY_DIRECTORY)[1] !== 0) {
            throw new \UnexpectedValueException('it is already signed');
        }
        [$rva, $size] = $pe->directory(self::RESOURCE_DIRECTORY);
        $tree = $rva === 0 ? [] : self::readTree($pe, $rva, $size);
        foreach ($entries as [$type, $id, $data]) {
            $tree["i:{$type}"]["i:{$id}"]['i:'.self::LANGUAGE] = [$data, 0];
        }
        return $pe->withResourceSection(static fn (int $base): string => self::buildTree($tree, $base), $rva);
    }

    /**
     * The resource tree: type → name → language → `[data, code page]`,
     * keyed `i:<id>` or `s:<UTF-16LE name>`.
     *
     * @return array<string, array<string, array<string, array{string, int}>>>
     * @throws \UnexpectedValueException
     */
    private static function readTree(PeImage $pe, int $rva, int $size): array
    {
        $base = $pe->offset($rva) ?? throw new \UnexpectedValueException('its resource directory is outside its sections');
        $section = substr($pe->bytes, $base, $size);
        $tree = [];
        foreach (self::readDirectory($section, 0) as [$type, $typeOffset, $typeIsDirectory]) {
            if (!$typeIsDirectory) {
                throw new \UnexpectedValueException('its resource directory is malformed');
            }
            foreach (self::readDirectory($section, $typeOffset) as [$name, $nameOffset, $nameIsDirectory]) {
                if (!$nameIsDirectory) {
                    throw new \UnexpectedValueException('its resource directory is malformed');
                }
                foreach (self::readDirectory($section, $nameOffset) as [$language, $dataOffset, $languageIsDirectory]) {
                    if ($languageIsDirectory || $dataOffset + 16 > strlen($section)) {
                        throw new \UnexpectedValueException('its resource directory is malformed');
                    }
                    ['rva' => $dataRva, 'size' => $dataSize, 'codepage' => $codepage] = (array) unpack('Vrva/Vsize/Vcodepage', $section, $dataOffset);
                    $offset = $pe->offset((int) $dataRva);
                    if ($offset === null || $offset + $dataSize > strlen($pe->bytes)) {
                        throw new \UnexpectedValueException('a resource of it is outside its sections');
                    }
                    $tree[self::key($section, $type)][self::key($section, $name)][self::key($section, $language)] = [substr($pe->bytes, $offset, (int) $dataSize), (int) $codepage];
                }
            }
        }
        return $tree;
    }

    /**
     * The entries of one directory table: `[name field, offset, is a directory]`.
     *
     * @return list<array{int, int, bool}>
     * @throws \UnexpectedValueException
     */
    private static function readDirectory(string $section, int $offset): array
    {
        if ($offset + 16 > strlen($section)) {
            throw new \UnexpectedValueException('its resource directory is malformed');
        }
        ['named' => $named, 'ids' => $ids] = (array) unpack('vnamed/vids', $section, $offset + 12);
        $count = (int) $named + (int) $ids;
        if ($offset + 16 + 8 * $count > strlen($section)) {
            throw new \UnexpectedValueException('its resource directory is malformed');
        }
        $entries = [];
        for ($index = 0; $index < $count; $index++) {
            ['name' => $name, 'target' => $target] = (array) unpack('Vname/Vtarget', $section, $offset + 16 + 8 * $index);
            $entries[] = [(int) $name, (int) $target & 0x7FFFFFFF, ((int) $target & 0x80000000) !== 0];
        }
        return $entries;
    }

    /** @throws \UnexpectedValueException */
    private static function key(string $section, int $field): string
    {
        if (($field & 0x80000000) === 0) {
            return 'i:'.($field & 0xFFFF);
        }
        $offset = $field & 0x7FFFFFFF;
        if ($offset + 2 > strlen($section)) {
            throw new \UnexpectedValueException('its resource directory is malformed');
        }
        $length = (int) PeImports::u16($section, $offset);
        if ($offset + 2 + 2 * $length > strlen($section)) {
            throw new \UnexpectedValueException('its resource directory is malformed');
        }
        return 's:'.substr($section, $offset + 2, 2 * $length);
    }

    /**
     * Named entries first, in the order of their UTF-16 code units, then
     * identifiers in ascending order: the order the loader searches in.
     *
     * @param list<string> $keys
     * @return list<string>
     */
    private static function sorted(array $keys): array
    {
        usort($keys, static function (string $left, string $right): int {
            $leftNamed = str_starts_with($left, 's:');
            $rightNamed = str_starts_with($right, 's:');
            if ($leftNamed !== $rightNamed) {
                return $leftNamed ? -1 : 1;
            }
            if (!$leftNamed) {
                return (int) substr($left, 2) <=> (int) substr($right, 2);
            }
            $a = array_values((array) unpack('v*', substr($left, 2)));
            $b = array_values((array) unpack('v*', substr($right, 2)));
            return self::compareUnits($a, $b);
        });
        return $keys;
    }

    /**

     * @param list<mixed> $a

     * @param list<mixed> $b

     */
    private static function compareUnits(array $a, array $b): int
    {
        foreach ($a as $index => $unit) {
            if (!array_key_exists($index, $b)) {
                return 1;
            }
            if ($unit !== $b[$index]) {
                return $unit <=> $b[$index];
            }
        }
        return count($a) <=> count($b);
    }

    /**
     * The bytes of a resource section at RVA `base`: the three levels of
     * directory tables, the data entries, the names, then the data.
     *
     * @param array<string, array<string, array<string, array{string, int}>>> $tree
     */
    private static function buildTree(array $tree, int $base): string
    {
        $order = [];
        // Laid out breadth first: types, names, languages.
        $types = self::sorted(array_map(strval(...), array_keys($tree)));
        $size = 16 + 8 * count($types);
        $nameTables = [];
        foreach ($types as $type) {
            $names = self::sorted(array_map(strval(...), array_keys($tree[$type])));
            $nameTables[$type] = $size;
            $size += 16 + 8 * count($names);
        }
        $languageTables = [];
        foreach ($types as $type) {
            foreach (self::sorted(array_map(strval(...), array_keys($tree[$type]))) as $name) {
                $languages = self::sorted(array_map(strval(...), array_keys($tree[$type][$name])));
                $languageTables["{$type}\0{$name}"] = $size;
                $size += 16 + 8 * count($languages);
                $order[] = [$type, $name, $languages];
            }
        }
        $dataEntries = [];
        foreach ($order as [$type, $name, $languages]) {
            foreach ($languages as $language) {
                $dataEntries["{$type}\0{$name}\0{$language}"] = $size;
                $size += 16;
            }
        }
        $strings = [];
        $keys = $types;
        foreach ($order as [$type, $name, $languages]) {
            array_push($keys, $name, ...$languages);
        }
        foreach ($keys as $key) {
            if (str_starts_with($key, 's:') && !isset($strings[$key])) {
                $strings[$key] = $size;
                $size += strlen($key);
            }
        }
        $size = ($size + 7) & ~7;
        $dataOffsets = [];
        foreach ($order as [$type, $name, $languages]) {
            foreach ($languages as $language) {
                $dataOffsets["{$type}\0{$name}\0{$language}"] = $size;
                $size += (strlen($tree[$type][$name][$language][0]) + 7) & ~7;
            }
        }

        $field = static fn (string $key): int => str_starts_with($key, 's:') ? (0x80000000 | $strings[$key]) : (int) substr($key, 2);
        $directory = static function (array $keys, callable $target) use ($field): string {
            $named = count(array_filter($keys, static fn (string $key): bool => str_starts_with($key, 's:')));
            $bytes = pack('VVvvvv', 0, 0, 0, 0, $named, count($keys) - $named);
            foreach ($keys as $key) {
                $bytes .= pack('VV', $field($key), $target($key));
            }
            return $bytes;
        };
        $out = $directory($types, static fn (string $type): int => 0x80000000 | $nameTables[$type]);
        foreach ($types as $type) {
            $out .= $directory(self::sorted(array_map(strval(...), array_keys($tree[$type]))), static fn (string $name): int => 0x80000000 | $languageTables["{$type}\0{$name}"]);
        }
        foreach ($order as [$type, $name, $languages]) {
            $out .= $directory($languages, static fn (string $language): int => $dataEntries["{$type}\0{$name}\0{$language}"]);
        }
        foreach ($order as [$type, $name, $languages]) {
            foreach ($languages as $language) {
                [$data, $codepage] = $tree[$type][$name][$language];
                $out .= pack('VVVV', $base + $dataOffsets["{$type}\0{$name}\0{$language}"], strlen($data), $codepage, 0);
            }
        }
        foreach ($strings as $key => $offset) {
            $units = substr((string) $key, 2);
            $out .= pack('v', intdiv(strlen($units), 2)).$units;
        }
        $out = str_pad($out, (strlen($out) + 7) & ~7, "\0");
        foreach ($order as [$type, $name, $languages]) {
            foreach ($languages as $language) {
                $data = $tree[$type][$name][$language][0];
                $out .= str_pad($data, (strlen($data) + 7) & ~7, "\0");
            }
        }
        return $out;
    }
}
