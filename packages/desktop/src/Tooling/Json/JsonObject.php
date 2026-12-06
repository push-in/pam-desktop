<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Json;

/**
 * A JSON object. A map read from a document is written back with its keys
 * in byte order, as `serde_json` (without `preserve_order`) writes a map; a
 * struct is written in the order its fields were set.
 */
final class JsonObject
{
    /**
     * @param array<array-key, mixed> $entries Keys are strings; PHP turns
     *        decimal ones into integers, which are cast back when written.
     */
    public function __construct(public array $entries = [], public bool $sorted = true)
    {
    }

    /**

     * A struct: written in field order.

     * @param array<string, mixed> $fields

     */
    public static function struct(array $fields): self
    {
        return new self($fields, false);
    }

    public function has(string $key): bool
    {
        return array_key_exists($key, $this->entries);
    }

    public function get(string $key): mixed
    {
        return $this->entries[$key] ?? null;
    }

    public function set(string $key, mixed $value): void
    {
        $this->entries[$key] = $value;
    }

    public function remove(string $key): void
    {
        unset($this->entries[$key]);
    }

    /** @return list<string> */
    public function keys(): array
    {
        return array_map(strval(...), array_keys($this->entries));
    }

    public function __clone()
    {
        foreach ($this->entries as $key => $value) {
            $this->entries[$key] = Json::copy($value);
        }
    }
}
