<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Support;

/**
 * File operations with the semantics of `std::fs`: `copy` keeps the mode of
 * the source, `read_dir` keeps the order of the system, and each failure
 * throws a {@see ToolingError} whose message is the `io::Error` text.
 */
final class Fs
{
    /** @throws ToolingError */
    public static function createDirAll(string $path): void
    {
        if (is_dir($path)) {
            return;
        }
        if (file_exists($path) || is_link($path)) {
            throw new ToolingError(Rust::osError(17));
        }
        $parent = Path::parent($path);
        if ($parent !== null && $parent !== '') {
            self::createDirAll($parent);
        }
        if (!@mkdir($path) && !is_dir($path)) {
            throw new ToolingError(Rust::lastError());
        }
    }

    /** @throws ToolingError */
    public static function createDir(string $path): void
    {
        if (!@mkdir($path)) {
            throw new ToolingError(Rust::lastError());
        }
    }

    /** @throws ToolingError */
    public static function write(string $path, string $contents): void
    {
        if (is_dir($path)) {
            throw new ToolingError(Rust::osError(21));
        }
        if (@file_put_contents($path, $contents) === false) {
            throw new ToolingError(Rust::lastError());
        }
    }

    /** @throws ToolingError */
    public static function read(string $path): string
    {
        if (is_dir($path)) {
            throw new ToolingError(Rust::osError(21));
        }
        $contents = @file_get_contents($path);
        if ($contents === false) {
            throw new ToolingError(Rust::lastError());
        }
        return $contents;
    }

    /**
     * `fs::copy`: the contents, and the permissions of the source.
     *
     * @throws ToolingError
     */
    public static function copy(string $source, string $destination): void
    {
        if (!is_file($source)) {
            throw new ToolingError(Rust::osError(file_exists($source) ? 22 : 2));
        }
        if (!@copy($source, $destination)) {
            throw new ToolingError(Rust::lastError());
        }
        $mode = @fileperms($source);
        if ($mode !== false) {
            @chmod($destination, $mode & 07777);
        }
    }

    /** @throws ToolingError */
    public static function rename(string $from, string $to): void
    {
        if (!file_exists($from) && !is_link($from)) {
            throw new ToolingError(Rust::osError(2));
        }
        if (!@rename($from, $to)) {
            throw new ToolingError(Rust::lastError());
        }
    }

    /** @throws ToolingError */
    public static function setMode(string $path, int $mode): void
    {
        if (!@chmod($path, $mode)) {
            throw new ToolingError(Rust::lastError());
        }
    }

    /** @throws ToolingError */
    public static function hardLink(string $source, string $destination): void
    {
        if (!@link($source, $destination)) {
            throw new ToolingError(Rust::lastError());
        }
    }

    /** @throws ToolingError */
    public static function symlink(string $target, string $link): void
    {
        if (!@symlink($target, $link)) {
            throw new ToolingError(Rust::lastError());
        }
    }

    /** @throws ToolingError */
    public static function removeFile(string $path): void
    {
        if (!@unlink($path)) {
            throw new ToolingError(Rust::lastError());
        }
    }

    /**
     * `fs::read_dir`: the names in the order the system lists them.
     *
     * @return list<string>
     * @throws ToolingError
     */
    public static function readDir(string $directory): array
    {
        if (!is_dir($directory)) {
            throw new ToolingError(Rust::osError(file_exists($directory) ? 20 : 2));
        }
        $handle = @opendir($directory);
        if ($handle === false) {
            throw new ToolingError(Rust::lastError(13));
        }
        $names = [];
        while (($name = readdir($handle)) !== false) {
            if ($name !== '.' && $name !== '..') {
                $names[] = $name;
            }
        }
        closedir($handle);
        return $names;
    }

    /**

     * `fs::remove_dir_all`, which removes links and never follows them.

     * @throws ToolingError

     */
    public static function removeDirAll(string $path): void
    {
        if (is_link($path) || !is_dir($path)) {
            if (!@unlink($path)) {
                throw new ToolingError(Rust::lastError());
            }
            return;
        }
        foreach (self::readDir($path) as $name) {
            self::removeDirAll(Path::join($path, $name));
        }
        if (!@rmdir($path)) {
            throw new ToolingError(Rust::lastError());
        }
    }

    /** Whether a path exists, following links (`Path::exists`). */
    public static function exists(string $path): bool
    {
        return file_exists($path);
    }

    /** Whether something is at the path, link or not (`symlink_metadata().is_ok()`). */
    public static function present(string $path): bool
    {
        return file_exists($path) || is_link($path);
    }
}
