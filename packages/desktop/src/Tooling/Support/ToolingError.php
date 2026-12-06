<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Support;

use RuntimeException;

/** A command failed: the message is what `pam-desktop: …` prints. */
final class ToolingError extends RuntimeException
{
}
