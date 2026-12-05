<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Support;

/**
 * The system the tooling builds for: the one it runs on, or another one
 * named by a test. Mirrors `std::env::consts` of the host the bundle ships.
 */
final class Platform
{
    public function __construct(
        /** `linux`, `macos` or `windows`. */
        public readonly string $os,
        /** `x86_64` or `aarch64`. */
        public readonly string $architecture,
        /** `glibc`, `musl`, `darwin` or `msvc`. */
        public readonly string $abi,
    ) {
    }

    public static function current(): self
    {
        $os = match (PHP_OS_FAMILY) {
            'Darwin' => 'macos',
            'Windows' => 'windows',
            'Linux' => 'linux',
            default => strtolower(PHP_OS_FAMILY),
        };
        $machine = strtolower(php_uname('m'));
        $architecture = match ($machine) {
            'x86_64', 'amd64', 'x64' => 'x86_64',
            'arm64', 'aarch64' => 'aarch64',
            default => $machine,
        };
        $abi = match ($os) {
            'windows' => 'msvc',
            'macos' => 'darwin',
            default => is_file('/etc/alpine-release') ? 'musl' : 'glibc',
        };
        return new self($os, $architecture, $abi);
    }

    public function linux(): bool
    {
        return $this->os === 'linux';
    }

    public function macos(): bool
    {
        return $this->os === 'macos';
    }

    public function windows(): bool
    {
        return $this->os === 'windows';
    }

    public function unix(): bool
    {
        return !$this->windows();
    }

    public function exeSuffix(): string
    {
        return $this->windows() ? '.exe' : '';
    }
}
