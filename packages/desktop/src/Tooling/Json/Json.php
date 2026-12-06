<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Json;

/**
 * JSON as the native tooling wrote and read it (`serde_json` 1.0, no
 * `preserve_order`, no `float_roundtrip`), so files written by either are
 * the same bytes and errors read the same:
 *
 * - objects decode to {@see JsonObject}, arrays to lists, integers to
 *   `int` (or {@see JsonBigInt} above PHP_INT_MAX), other numbers to `float`;
 * - maps are written with their keys in byte order, structs in field order;
 * - pretty output indents by two spaces (or any width), strings escape only
 *   `"`, `\` and control characters, floats are the shortest round trip
 *   (`1.0`, `1e+16`, `1.5e-7`).
 */
final class Json
{
    private const RECURSION_LIMIT = 128;

    private string $input = '';

    private int $index = 0;

    private int $length = 0;

    private int $remainingDepth = self::RECURSION_LIMIT;

    /** @var list<float>|null */
    private static ?array $powers = null;

    /**
     * Parses a whole document.
     *
     * @throws JsonException with the message `serde_json` gives
     */
    public static function decode(string $input): mixed
    {
        $parser = new self();
        $parser->input = $input;
        $parser->length = strlen($input);
        $value = $parser->parseValue();
        if ($parser->parseWhitespace() !== null) {
            throw $parser->peekError('trailing characters');
        }
        return $value;
    }

    /** `serde_json::to_vec_pretty` (indent 2), or compact `to_vec` with `null`. */
    public static function encode(mixed $value, ?int $indent = 2): string
    {
        $out = '';
        self::write($value, $indent, 0, $out);
        return $out;
    }

    /** A deep copy: objects are not shared between documents. */
    public static function copy(mixed $value): mixed
    {
        if ($value instanceof JsonObject) {
            return clone $value;
        }
        if (is_array($value)) {
            return array_map(self::copy(...), $value);
        }
        return $value;
    }

    /** `serde_json::Number`'s `Display`. */
    public static function numberText(int|float|JsonBigInt $number): string
    {
        if ($number instanceof JsonBigInt) {
            return $number->digits;
        }
        return is_int($number) ? (string) $number : self::formatFloat($number);
    }

    /** The shortest digits that read back as `$value`, laid out as `zmij` does for an f64. */
    public static function formatFloat(float $value): string
    {
        if (is_nan($value) || is_infinite($value)) {
            return 'null';
        }
        $sign = ($value < 0 || ($value === 0.0 && fdiv(1, $value) < 0)) ? '-' : '';
        $value = abs($value);
        if ($value === 0.0) {
            return $sign.'0.0';
        }
        $previous = ini_get('serialize_precision');
        ini_set('serialize_precision', '-1');
        $text = var_export($value, true);
        ini_set('serialize_precision', $previous === false ? '-1' : $previous);
        $exponent = 0;
        if (($position = stripos($text, 'e')) !== false) {
            $exponent = (int) substr($text, $position + 1);
            $text = substr($text, 0, $position);
        }
        $point = strpos($text, '.');
        $integer = $point === false ? $text : substr($text, 0, $point);
        $fraction = $point === false ? '' : substr($text, $point + 1);
        $digits = ltrim($integer.$fraction, '0');
        // The decimal exponent of the first significant digit.
        $leading = strlen($integer.$fraction) - strlen($digits);
        $decimal = strlen($integer) - 1 - $leading + $exponent;
        $digits = rtrim($digits, '0');
        if ($digits === '') {
            return $sign.'0.0';
        }
        $count = strlen($digits);
        if ($decimal >= -5 && $decimal <= 15) {
            if ($count - 1 <= $decimal) {
                return $sign.$digits.str_repeat('0', $decimal + 1 - $count).'.0';
            }
            if ($decimal >= 0) {
                return $sign.substr($digits, 0, $decimal + 1).'.'.substr($digits, $decimal + 1);
            }
            return $sign.'0.'.str_repeat('0', -$decimal - 1).$digits;
        }
        $mantissa = $count > 1 ? $digits[0].'.'.substr($digits, 1) : $digits;
        return $sign.$mantissa.'e'.($decimal >= 0 ? '+' : '-').abs($decimal);
    }

    // ---- writing --------------------------------------------------------

    private static function write(mixed $value, ?int $indent, int $depth, string &$out): void
    {
        if ($value === null) {
            $out .= 'null';
        } elseif ($value === true) {
            $out .= 'true';
        } elseif ($value === false) {
            $out .= 'false';
        } elseif (is_int($value) || is_float($value) || $value instanceof JsonBigInt) {
            $out .= self::numberText($value);
        } elseif (is_string($value)) {
            $out .= self::quote($value);
        } elseif ($value instanceof JsonObject) {
            $entries = $value->entries;
            if ($value->sorted) {
                uksort($entries, static fn (int|string $left, int|string $right): int => strcmp((string) $left, (string) $right));
            }
            if ($entries === []) {
                $out .= '{}';
                return;
            }
            $out .= '{';
            $first = true;
            foreach ($entries as $key => $item) {
                $out .= $first ? '' : ',';
                $first = false;
                self::newline($indent, $depth + 1, $out);
                $out .= self::quote((string) $key).($indent === null ? ':' : ': ');
                self::write($item, $indent, $depth + 1, $out);
            }
            self::newline($indent, $depth, $out);
            $out .= '}';
        } elseif (is_array($value)) {
            if ($value === []) {
                $out .= '[]';
                return;
            }
            $out .= '[';
            $first = true;
            foreach ($value as $item) {
                $out .= $first ? '' : ',';
                $first = false;
                self::newline($indent, $depth + 1, $out);
                self::write($item, $indent, $depth + 1, $out);
            }
            self::newline($indent, $depth, $out);
            $out .= ']';
        } else {
            throw new \InvalidArgumentException('a value of type '.get_debug_type($value).' cannot be written as JSON');
        }
    }

    private static function newline(?int $indent, int $depth, string &$out): void
    {
        if ($indent !== null) {
            $out .= "\n".str_repeat(' ', $indent * $depth);
        }
    }

    public static function quote(string $text): string
    {
        return '"'.preg_replace_callback('/[\x00-\x1f"\\\\]/', static function (array $match): string {
            return match ($match[0]) {
                '"' => '\\"',
                '\\' => '\\\\',
                "\x08" => '\\b',
                "\x0c" => '\\f',
                "\n" => '\\n',
                "\r" => '\\r',
                "\t" => '\\t',
                default => sprintf('\\u%04x', ord($match[0])),
            };
        }, $text).'"';
    }

    // ---- reading (a port of serde_json's SliceRead deserializer) -----------

    private function parseValue(): mixed
    {
        $peek = $this->parseWhitespace();
        if ($peek === null) {
            throw $this->peekError('EOF while parsing a value');
        }
        switch ($peek) {
            case 'n':
                $this->index++;
                $this->parseIdent('ull');
                return null;
            case 't':
                $this->index++;
                $this->parseIdent('rue');
                return true;
            case 'f':
                $this->index++;
                $this->parseIdent('alse');
                return false;
            case '-':
                $this->index++;
                return $this->parseInteger(false);
            case '"':
                $this->index++;
                return $this->parseString();
            case '[':
                $this->enter();
                $this->index++;
                $items = [];
                $first = true;
                while (true) {
                    $next = $this->parseWhitespace();
                    if ($next === null) {
                        throw $this->peekError('EOF while parsing a list');
                    }
                    if ($next === ']') {
                        break;
                    }
                    if ($first) {
                        $first = false;
                    } elseif ($next === ',') {
                        $this->index++;
                        $after = $this->parseWhitespace();
                        if ($after === ']') {
                            throw $this->peekError('trailing comma');
                        }
                        if ($after === null) {
                            throw $this->peekError('EOF while parsing a value');
                        }
                    } else {
                        throw $this->peekError('expected `,` or `]`');
                    }
                    $items[] = $this->parseValue();
                }
                $this->remainingDepth++;
                $this->endSequence();
                return $items;
            case '{':
                $this->enter();
                $this->index++;
                $object = new JsonObject();
                $first = true;
                while (true) {
                    $next = $this->parseWhitespace();
                    if ($next === null) {
                        throw $this->peekError('EOF while parsing an object');
                    }
                    if ($next === '}') {
                        break;
                    }
                    if ($first) {
                        $first = false;
                        if ($next !== '"') {
                            throw $this->peekError('key must be a string');
                        }
                    } elseif ($next === ',') {
                        $this->index++;
                        $after = $this->parseWhitespace();
                        if ($after === '}') {
                            throw $this->peekError('trailing comma');
                        }
                        if ($after === null) {
                            throw $this->peekError('EOF while parsing a value');
                        }
                        if ($after !== '"') {
                            throw $this->peekError('key must be a string');
                        }
                    } else {
                        throw $this->peekError('expected `,` or `}`');
                    }
                    $this->index++;
                    $key = $this->parseString();
                    $colon = $this->parseWhitespace();
                    if ($colon === null) {
                        throw $this->peekError('EOF while parsing an object');
                    }
                    if ($colon !== ':') {
                        throw $this->peekError('expected `:`');
                    }
                    $this->index++;
                    $object->entries[$key] = $this->parseValue();
                }
                $this->remainingDepth++;
                $this->endMap();
                return $object;
            default:
                if ($peek >= '0' && $peek <= '9') {
                    return $this->parseInteger(true);
                }
                throw $this->peekError('expected value');
        }
    }

    private function enter(): void
    {
        $this->remainingDepth--;
        if ($this->remainingDepth === 0) {
            throw $this->peekError('recursion limit exceeded');
        }
    }

    private function endSequence(): void
    {
        $next = $this->parseWhitespace();
        if ($next === ']') {
            $this->index++;
            return;
        }
        if ($next === ',') {
            $this->index++;
            throw $this->peekError($this->parseWhitespace() === ']' ? 'trailing comma' : 'trailing characters');
        }
        throw $this->peekError($next === null ? 'EOF while parsing a list' : 'trailing characters');
    }

    private function endMap(): void
    {
        $next = $this->parseWhitespace();
        if ($next === '}') {
            $this->index++;
            return;
        }
        throw $this->peekError(match ($next) {
            ',' => 'trailing comma',
            null => 'EOF while parsing an object',
            default => 'trailing characters',
        });
    }

    private function parseWhitespace(): ?string
    {
        while ($this->index < $this->length) {
            $byte = $this->input[$this->index];
            if ($byte !== ' ' && $byte !== "\n" && $byte !== "\t" && $byte !== "\r") {
                return $byte;
            }
            $this->index++;
        }
        return null;
    }

    private function peekByte(): ?string
    {
        return $this->index < $this->length ? $this->input[$this->index] : null;
    }

    private function nextByte(): ?string
    {
        return $this->index < $this->length ? $this->input[$this->index++] : null;
    }

    private function parseIdent(string $ident): void
    {
        for ($i = 0; $i < strlen($ident); $i++) {
            $next = $this->nextByte();
            if ($next === null) {
                throw $this->error('EOF while parsing a value');
            }
            if ($next !== $ident[$i]) {
                throw $this->error('expected ident');
            }
        }
    }

    private function isDigit(?string $byte): bool
    {
        return $byte !== null && $byte >= '0' && $byte <= '9';
    }

    private function parseInteger(bool $positive): int|float|JsonBigInt
    {
        $next = $this->nextByte();
        if ($next === null) {
            throw $this->error('EOF while parsing a value');
        }
        if ($next === '0') {
            if ($this->isDigit($this->peekByte())) {
                throw $this->peekError('invalid number');
            }
            return $this->parseNumber($positive, '0');
        }
        if ($next >= '1' && $next <= '9') {
            $significand = $next;
            while ($this->isDigit($peek = $this->peekByte())) {
                $candidate = $significand.$peek;
                if (strlen($candidate) > 20 || (strlen($candidate) === 20 && strcmp($candidate, '18446744073709551615') > 0)) {
                    return $this->parseLongInteger($positive, $significand);
                }
                $this->index++;
                $significand = $candidate;
            }
            return $this->parseNumber($positive, $significand);
        }
        throw $this->error('invalid number');
    }

    /** The u64 in `$significand` as a float, as `significand as f64` rounds it. */
    private static function toFloat(string $significand): float
    {
        return (float) $significand;
    }

    private function parseNumber(bool $positive, string $significand): int|float|JsonBigInt
    {
        $peek = $this->peekByte();
        if ($peek === '.') {
            return $this->parseDecimal($positive, $significand, 0);
        }
        if ($peek === 'e' || $peek === 'E') {
            return $this->parseExponent($positive, $significand, 0);
        }
        if ($positive) {
            if (strlen($significand) < 19 || (strlen($significand) === 19 && strcmp($significand, (string) PHP_INT_MAX) <= 0)) {
                return (int) $significand;
            }
            return new JsonBigInt($significand);
        }
        // `-0` and what does not fit an i64 become floats.
        if ($significand === '0' || strlen($significand) > 19 || (strlen($significand) === 19 && strcmp($significand, '9223372036854775808') > 0)) {
            return -self::toFloat($significand);
        }
        return $significand === '9223372036854775808' ? PHP_INT_MIN : -(int) $significand;
    }

    private function parseDecimal(bool $positive, string $significand, int $exponentBefore): float
    {
        $this->index++;
        $after = 0;
        while ($this->isDigit($peek = $this->peekByte())) {
            $candidate = ltrim($significand.$peek, '0');
            if (strlen($candidate) > 20 || (strlen($candidate) === 20 && strcmp($candidate, '18446744073709551615') > 0)) {
                return $this->parseDecimalOverflow($positive, $significand, $exponentBefore + $after);
            }
            $this->index++;
            $significand = $candidate === '' ? '0' : $candidate;
            $after--;
        }
        if ($after === 0) {
            throw $this->peekError($this->peekByte() === null ? 'EOF while parsing a value' : 'invalid number');
        }
        $exponent = $exponentBefore + $after;
        $peek = $this->peekByte();
        if ($peek === 'e' || $peek === 'E') {
            return $this->parseExponent($positive, $significand, $exponent);
        }
        return $this->floatFromParts($positive, $significand, $exponent);
    }

    private function parseDecimalOverflow(bool $positive, string $significand, int $exponent): float
    {
        while ($this->isDigit($this->peekByte())) {
            $this->index++;
        }
        $peek = $this->peekByte();
        if ($peek === 'e' || $peek === 'E') {
            return $this->parseExponent($positive, $significand, $exponent);
        }
        return $this->floatFromParts($positive, $significand, $exponent);
    }

    private function parseLongInteger(bool $positive, string $significand): float
    {
        $exponent = 0;
        while (true) {
            $peek = $this->peekByte();
            if ($this->isDigit($peek)) {
                $this->index++;
                $exponent++;
            } elseif ($peek === '.') {
                return $this->parseDecimal($positive, $significand, $exponent);
            } elseif ($peek === 'e' || $peek === 'E') {
                return $this->parseExponent($positive, $significand, $exponent);
            } else {
                return $this->floatFromParts($positive, $significand, $exponent);
            }
        }
    }

    private function parseExponent(bool $positive, string $significand, int $startingExponent): float
    {
        $this->index++;
        $positiveExponent = true;
        $peek = $this->peekByte();
        if ($peek === '+') {
            $this->index++;
        } elseif ($peek === '-') {
            $this->index++;
            $positiveExponent = false;
        }
        $next = $this->nextByte();
        if ($next === null) {
            throw $this->error('EOF while parsing a value');
        }
        if (!$this->isDigit($next)) {
            throw $this->error('invalid number');
        }
        $exponent = (int) $next;
        while ($this->isDigit($peek = $this->peekByte())) {
            $this->index++;
            $digit = (int) $peek;
            if ($exponent > intdiv(2147483647 - $digit, 10)) {
                // Error instead of an infinity.
                if ($significand !== '0' && $positiveExponent) {
                    throw $this->error('number out of range');
                }
                while ($this->isDigit($this->peekByte())) {
                    $this->index++;
                }
                return $positive ? 0.0 : -0.0;
            }
            $exponent = $exponent * 10 + $digit;
        }
        $final = $positiveExponent ? $startingExponent + $exponent : $startingExponent - $exponent;
        $final = max(-2147483648, min(2147483647, $final));
        return $this->floatFromParts($positive, $significand, $final);
    }

    private function floatFromParts(bool $positive, string $significand, int $exponent): float
    {
        $powers = self::$powers ??= array_map(static fn (int $power): float => (float) ('1e'.$power), range(0, 308));
        $value = self::toFloat($significand);
        while (true) {
            $magnitude = abs($exponent);
            if ($magnitude <= 308) {
                if ($exponent >= 0) {
                    $value *= $powers[$magnitude];
                    if (is_infinite($value)) {
                        throw $this->error('number out of range');
                    }
                } else {
                    $value /= $powers[$magnitude];
                }
                break;
            }
            if ($value === 0.0) {
                break;
            }
            if ($exponent >= 0) {
                throw $this->error('number out of range');
            }
            $value /= 1e308;
            $exponent += 308;
        }
        return $positive ? $value : -$value;
    }

    private function parseString(): string
    {
        $scratch = '';
        $start = $this->index;
        while (true) {
            $stop = $this->index + strcspn($this->input, "\"\\\x00\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c\x0d\x0e\x0f\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1a\x1b\x1c\x1d\x1e\x1f", $this->index);
            $this->index = $stop;
            if ($this->index >= $this->length) {
                throw $this->error('EOF while parsing a string');
            }
            $byte = $this->input[$this->index];
            if ($byte === '"') {
                $scratch .= substr($this->input, $start, $this->index - $start);
                $this->index++;
                return $this->validUtf8($scratch);
            }
            if ($byte === '\\') {
                $scratch .= substr($this->input, $start, $this->index - $start);
                $this->index++;
                $this->parseEscape($scratch);
                $start = $this->index;
                continue;
            }
            $this->index++;
            throw $this->error('control character (\\u0000-\\u001F) found while parsing a string');
        }
    }

    private function validUtf8(string $text): string
    {
        if (preg_match('//u', $text) === 1) {
            return $text;
        }
        // The length of the valid prefix, as `Utf8Error::valid_up_to` gives it.
        $valid = 0;
        $length = strlen($text);
        while ($valid < $length) {
            $found = false;
            for ($size = 1; $size <= 4 && $valid + $size <= $length; $size++) {
                if (preg_match('//u', substr($text, $valid, $size)) === 1) {
                    $valid += $size;
                    $found = true;
                    break;
                }
            }
            if (!$found) {
                break;
            }
        }
        [$line, $column] = $this->positionOf($this->index);
        throw new JsonException(sprintf('invalid unicode code point at line %d column %d', $line, max(0, $column - ($length - $valid))));
    }

    private function parseEscape(string &$scratch): void
    {
        $byte = $this->nextByte();
        if ($byte === null) {
            throw $this->error('EOF while parsing a string');
        }
        switch ($byte) {
            case '"':
            case '\\':
            case '/':
                $scratch .= $byte;
                return;
            case 'b':
                $scratch .= "\x08";
                return;
            case 'f':
                $scratch .= "\x0c";
                return;
            case 'n':
                $scratch .= "\n";
                return;
            case 'r':
                $scratch .= "\r";
                return;
            case 't':
                $scratch .= "\t";
                return;
            case 'u':
                $this->parseUnicodeEscape($scratch);
                return;
        }
        throw $this->error('invalid escape');
    }

    private function decodeHexEscape(): int
    {
        if ($this->length - $this->index < 4) {
            $this->index = $this->length;
            throw $this->error('EOF while parsing a string');
        }
        $digits = substr($this->input, $this->index, 4);
        $this->index += 4;
        if (strspn($digits, '0123456789abcdefABCDEF') !== 4) {
            throw $this->error('invalid escape');
        }
        return (int) hexdec($digits);
    }

    private function parseUnicodeEscape(string &$scratch): void
    {
        $code = $this->decodeHexEscape();
        if ($code >= 0xDC00 && $code <= 0xDFFF) {
            throw $this->error('lone leading surrogate in hex escape');
        }
        if ($code < 0xD800 || $code > 0xDBFF) {
            $scratch .= self::utf8($code);
            return;
        }
        foreach (['\\', 'u'] as $expected) {
            $peek = $this->peekByte();
            if ($peek === null) {
                throw $this->error('EOF while parsing a string');
            }
            $this->index++;
            if ($peek !== $expected) {
                throw $this->error('unexpected end of hex escape');
            }
        }
        $low = $this->decodeHexEscape();
        if ($low < 0xDC00 || $low > 0xDFFF) {
            throw $this->error('lone leading surrogate in hex escape');
        }
        $scratch .= self::utf8(((($code - 0xD800) << 10) | ($low - 0xDC00)) + 0x10000);
    }

    private static function utf8(int $code): string
    {
        // Code points here are 0..0x10FFFF: the masks only tell static
        // analysis that every byte is in 0..255.
        if ($code < 0x80) {
            return chr($code & 0x7F);
        }
        if ($code < 0x800) {
            return chr(0xC0 | $code >> 6).chr(0x80 | $code & 0x3F);
        }
        if ($code < 0x10000) {
            return chr(0xE0 | $code >> 12).chr(0x80 | $code >> 6 & 0x3F).chr(0x80 | $code & 0x3F);
        }
        return chr(0xF0 | $code >> 18 & 0x07).chr(0x80 | $code >> 12 & 0x3F).chr(0x80 | $code >> 6 & 0x3F).chr(0x80 | $code & 0x3F);
    }

    /** @return array{int, int} */
    private function positionOf(int $index): array
    {
        $before = substr($this->input, 0, $index);
        $lineStart = strrpos($before, "\n");
        $lineStart = $lineStart === false ? 0 : $lineStart + 1;
        return [1 + substr_count($before, "\n", 0, $lineStart), $index - $lineStart];
    }

    private function error(string $reason): JsonException
    {
        [$line, $column] = $this->positionOf($this->index);
        return new JsonException("{$reason} at line {$line} column {$column}");
    }

    private function peekError(string $reason): JsonException
    {
        [$line, $column] = $this->positionOf(min($this->index + 1, $this->length));
        return new JsonException("{$reason} at line {$line} column {$column}");
    }
}
