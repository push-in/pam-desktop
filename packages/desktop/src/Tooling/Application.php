<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling;

/**
 * The validated identity and distribution settings of an application, as
 * {@see Manifest::application()} reads them from `pam-desktop.json`.
 */
final class Application
{
    /**
     * @param list<string> $exclude project-relative paths left out of the bundle
     * @param list<string>|null $extensions PHP extensions to ship; `null` ships
     *        the shared extensions the application refers to
     * @param list<string> $urlSchemes schemes of the links that open the application
     * @param array{endpoint: string, publicKey: string, channel: string, policy: string}|null $updates
     */
    public function __construct(
        public string $identifier,
        public string $name,
        public string $version,
        public string $build,
        public string $entry,
        public string $description,
        public string $publisher,
        /** The keyword of `category` (`utility` by default). */
        public string $category,
        public ?string $icon,
        public array $exclude,
        public ?array $extensions,
        public array $urlSchemes,
        public ?array $updates,
    ) {
    }

    /** The file name of the launcher: the last segment of the identifier. */
    public function executable(): string
    {
        $position = strrpos($this->identifier, '.');
        return $position === false ? $this->identifier : substr($this->identifier, $position + 1);
    }
}
