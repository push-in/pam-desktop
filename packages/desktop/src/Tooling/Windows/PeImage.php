<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Windows;

/**
 * The headers of a PE image, enough to find its data directories and to
 * give it a new resource section.
 */
final class PeImage
{
    private const SECTION_HEADER = 40;
    /** `IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ`. */
    private const RESOURCE_CHARACTERISTICS = 0x40000040;

    private int $coff;
    private int $optional;
    private int $sectionCount;
    private int $sectionTable;
    private int $directories;
    private int $directoryCount;
    private int $fileAlignment;
    private int $sectionAlignment;
    private int $headersSize;

    /** @throws \UnexpectedValueException */
    public function __construct(public readonly string $bytes)
    {
        $invalid = new \UnexpectedValueException('it is not a PE image');
        if (substr($bytes, 0, 2) !== 'MZ') {
            throw $invalid;
        }
        $pe = $this->u32(0x3C) ?? throw $invalid;
        if (substr($bytes, $pe, 4) !== "PE\0\0") {
            throw $invalid;
        }
        $this->coff = $pe + 4;
        $this->sectionCount = $this->u16($this->coff + 2) ?? throw $invalid;
        $optionalSize = $this->u16($this->coff + 16) ?? throw $invalid;
        $this->optional = $this->coff + 20;
        $this->directories = match ($this->u16($this->optional)) {
            0x10B => $this->optional + 96,
            0x20B => $this->optional + 112,
            default => throw $invalid,
        };
        $this->directoryCount = $this->u32($this->directories - 4) ?? throw $invalid;
        $this->sectionAlignment = $this->u32($this->optional + 32) ?? throw $invalid;
        $this->fileAlignment = $this->u32($this->optional + 36) ?? throw $invalid;
        $this->headersSize = $this->u32($this->optional + 60) ?? throw $invalid;
        $this->sectionTable = $this->optional + $optionalSize;
        if ($this->sectionTable + self::SECTION_HEADER * $this->sectionCount > strlen($bytes)
            || $this->fileAlignment === 0 || $this->sectionAlignment === 0) {
            throw $invalid;
        }
    }

    private function u16(int $offset, ?string $bytes = null): ?int
    {
        return PeImports::u16($bytes ?? $this->bytes, $offset);
    }

    private function u32(int $offset, ?string $bytes = null): ?int
    {
        return PeImports::u32($bytes ?? $this->bytes, $offset);
    }

    /**

     * `[rva, size]` of a data directory; zeros when the image has none.

     * @return array{int, int}

     */
    public function directory(int $index): array
    {
        if ($index >= $this->directoryCount) {
            return [0, 0];
        }
        return [$this->u32($this->directories + 8 * $index) ?? 0, $this->u32($this->directories + 8 * $index + 4) ?? 0];
    }

    /** @return list<array{name: string, virtualSize: int, address: int, rawSize: int, raw: int, header: int}> */
    private function sections(): array
    {
        $sections = [];
        for ($index = 0; $index < $this->sectionCount; $index++) {
            $header = $this->sectionTable + self::SECTION_HEADER * $index;
            $sections[] = [
                'name' => rtrim(substr($this->bytes, $header, 8), "\0"),
                'virtualSize' => (int) $this->u32($header + 8),
                'address' => (int) $this->u32($header + 12),
                'rawSize' => (int) $this->u32($header + 16),
                'raw' => (int) $this->u32($header + 20),
                'header' => $header,
            ];
        }
        return $sections;
    }

    /** The file offset of an RVA, or `null` outside every section. */
    public function offset(int $rva): ?int
    {
        foreach ($this->sections() as $section) {
            if ($rva >= $section['address'] && $rva < $section['address'] + max($section['virtualSize'], $section['rawSize'])) {
                return $rva - $section['address'] + $section['raw'];
            }
        }
        return null;
    }

    private static function align(int $value, int $alignment): int
    {
        return intdiv($value + $alignment - 1, $alignment) * $alignment;
    }

    /**
     * The image with a new resource section built by `build(rva)` at the
     * end of its address space. When the old resource section is the last
     * one, in memory and in the file, it is rebuilt in place; otherwise it
     * stays where it is, renamed, and the data directory names the new one.
     *
     * @param callable(int): string $build
     * @throws \UnexpectedValueException
     */
    public function withResourceSection(callable $build, int $oldRva): string
    {
        $sections = $this->sections();
        $bytes = $this->bytes;
        $last = null;
        $lastRaw = 0;
        $virtualEnd = 0;
        foreach ($sections as $index => $section) {
            $end = $section['address'] + max($section['virtualSize'], $section['rawSize']);
            if ($end > $virtualEnd) {
                $virtualEnd = $end;
                $last = $index;
            }
            $lastRaw = max($lastRaw, $section['raw'] + $section['rawSize']);
        }
        $reuse = null;
        if ($oldRva !== 0 && $last !== null) {
            $section = $sections[$last];
            $inside = $oldRva >= $section['address'] && $oldRva < $section['address'] + max($section['virtualSize'], $section['rawSize']);
            if ($inside && $oldRva === $section['address'] && $section['raw'] + $section['rawSize'] === strlen($bytes) && $section['raw'] + $section['rawSize'] === $lastRaw) {
                $reuse = $last;
            }
        }
        $initializedDelta = 0;
        if ($reuse !== null) {
            $section = $sections[$reuse];
            $address = $section['address'];
            $data = $build($address);
            $rawSize = self::align(strlen($data), $this->fileAlignment);
            $bytes = substr($bytes, 0, $section['raw']).str_pad($data, $rawSize, "\0");
            $header = $section['header'];
            $bytes = substr_replace($bytes, pack('VVVV', strlen($data), $address, $rawSize, $section['raw']), $header + 8, 16);
            $initializedDelta = $rawSize - $section['rawSize'];
        } else {
            $header = $this->sectionTable + self::SECTION_HEADER * $this->sectionCount;
            $firstRaw = PHP_INT_MAX;
            foreach ($sections as $section) {
                if ($section['rawSize'] > 0) {
                    $firstRaw = min($firstRaw, $section['raw']);
                }
            }
            if ($header + self::SECTION_HEADER > min($this->headersSize, $firstRaw)) {
                throw new \UnexpectedValueException('its headers have no room for another section');
            }
            // The old resources stay, unreferenced, under another name.
            foreach ($sections as $section) {
                if ($oldRva !== 0 && $section['name'] === '.rsrc') {
                    $bytes = substr_replace($bytes, '.rsrcold', $section['header'], 8);
                }
            }
            $address = self::align($virtualEnd, $this->sectionAlignment);
            $data = $build($address);
            $rawSize = self::align(strlen($data), $this->fileAlignment);
            // After everything, overlays included: no file offset moves.
            $raw = self::align(strlen($bytes), $this->fileAlignment);
            $bytes = str_pad($bytes, $raw, "\0").str_pad($data, $rawSize, "\0");
            $bytes = substr_replace(
                $bytes,
                str_pad('.rsrc', 8, "\0").pack('VVVVVVvvV', strlen($data), $address, $rawSize, $raw, 0, 0, 0, 0, self::RESOURCE_CHARACTERISTICS),
                $header,
                self::SECTION_HEADER,
            );
            $bytes = substr_replace($bytes, pack('v', $this->sectionCount + 1), $this->coff + 2, 2);
            $initializedDelta = $rawSize;
        }
        // SizeOfInitializedData, SizeOfImage, the resource directory.
        $initialized = (int) $this->u32($this->optional + 8, $bytes) + $initializedDelta;
        $bytes = substr_replace($bytes, pack('V', max(0, $initialized) & 0xFFFFFFFF), $this->optional + 8, 4);
        $imageSize = self::align($address + strlen($data), $this->sectionAlignment);
        $bytes = substr_replace($bytes, pack('V', $imageSize), $this->optional + 56, 4);
        if ($this->directoryCount <= 2) {
            throw new \UnexpectedValueException('it has no resource directory entry');
        }
        $bytes = substr_replace($bytes, pack('VV', $address, strlen($data)), $this->directories + 16, 8);
        // A checksum is only kept up to date when the image had one.
        if ((int) $this->u32($this->optional + 64, $bytes) !== 0) {
            $bytes = substr_replace($bytes, pack('V', self::checksum($bytes, $this->optional + 64)), $this->optional + 64, 4);
        }
        return $bytes;
    }

    /** The PE checksum: 16-bit one's-complement sum of the image, skipping the field, plus its length. */
    public static function checksum(string $bytes, int $field): int
    {
        $sum = 0;
        $length = strlen($bytes);
        $padded = $length % 2 === 1 ? $bytes."\0" : $bytes;
        $padded = substr_replace($padded, "\0\0\0\0", $field, 4);
        for ($offset = 0; $offset < strlen($padded); $offset += 65536) {
            foreach (unpack('v*', substr($padded, $offset, 65536)) ?: [] as $word) {
                $sum += $word;
            }
            $sum = ($sum & 0xFFFF) + ($sum >> 16);
            $sum = ($sum & 0xFFFF) + ($sum >> 16);
        }
        $sum = ($sum & 0xFFFF) + ($sum >> 16);
        return ($sum + $length) & 0xFFFFFFFF;
    }
}
