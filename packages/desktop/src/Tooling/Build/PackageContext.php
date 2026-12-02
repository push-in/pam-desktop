<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Build;

use Pam\Desktop\Tooling\Application;
use Pam\Desktop\Tooling\Support\Platform;

/** What every installer of one build is made from. */
final class PackageContext
{
    /**
     * @param array<string, string> $names the artifact names (`bundle`, `portable`, `debian`…, `executable`, `architecture`)
     * @param array{debian: list<string>, rpm: list<string>} $system packages the bundle expects from the system
     */
    public function __construct(
        public readonly Platform $platform,
        public readonly string $workspace,
        public readonly string $bundle,
        public readonly Application $application,
        public readonly array $names,
        public readonly string $icon,
        public readonly array $system,
        public readonly bool $sign,
    ) {
    }
}
