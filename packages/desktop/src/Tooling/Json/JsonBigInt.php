<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Json;

/** An unsigned integer above PHP_INT_MAX, kept exact as `serde_json` keeps a u64. */
final class JsonBigInt
{
    public function __construct(public readonly string $digits)
    {
    }
}
