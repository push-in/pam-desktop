<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Json;

use RuntimeException;

/** A syntax error, worded and positioned as `serde_json` reports it. */
final class JsonException extends RuntimeException
{
}
