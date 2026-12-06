<?php

declare(strict_types=1);

namespace Pam\Desktop\Tooling\Support;

/**
 * Text as the native tooling printed it, so messages stay the same: Rust's
 * `{:?}` of a string, `char::is_control`, `str::trim`, and the `Display` of
 * an operating system error (`No such file or directory (os error 2)`).
 */
final class Rust
{
    /** `White_Space` of Unicode, which `str::trim` removes. */
    private const WHITE_SPACE = "\u{0009}\u{000A}\u{000B}\u{000C}\u{000D}\u{0020}\u{0085}\u{00A0}\u{1680}\u{2000}\u{2001}\u{2002}\u{2003}\u{2004}\u{2005}\u{2006}\u{2007}\u{2008}\u{2009}\u{200A}\u{2028}\u{2029}\u{202F}\u{205F}\u{3000}";

    /** Linux `strerror` texts, for systems without the posix extension. */
    private const ERRORS = [
        1 => 'Operation not permitted',
        2 => 'No such file or directory',
        5 => 'Input/output error',
        13 => 'Permission denied',
        16 => 'Device or resource busy',
        17 => 'File exists',
        18 => 'Invalid cross-device link',
        20 => 'Not a directory',
        21 => 'Is a directory',
        22 => 'Invalid argument',
        24 => 'Too many open files',
        26 => 'Text file busy',
        27 => 'File too large',
        28 => 'No space left on device',
        30 => 'Read-only file system',
        31 => 'Too many links',
        36 => 'File name too long',
        39 => 'Directory not empty',
        40 => 'Too many levels of symbolic links',
        122 => 'Disk quota exceeded',
    ];

    /** @var array<string, int>|null */
    private static ?array $codes = null;

    /** `format!("{value:?}")` of a `&str`. */
    public static function debug(string $value): string
    {
        $escaped = preg_replace_callback(
            '/[\\\\"]|(?! )[\p{Cc}\p{Cf}\p{Cs}\p{Co}\p{Cn}\p{Zl}\p{Zp}\p{Zs}\p{Mn}\p{Me}]/u',
            static function (array $match): string {
                return match ($match[0]) {
                    '\\' => '\\\\',
                    '"' => '\\"',
                    "\t" => '\\t',
                    "\r" => '\\r',
                    "\n" => '\\n',
                    "\0" => '\\0',
                    default => sprintf('\\u{%x}', self::codePoint($match[0])),
                };
            },
            $value,
        );
        // Not UTF-8: Rust would never hold it in a `str`; show it as is.
        return '"'.($escaped ?? $value).'"';
    }

    private static function codePoint(string $character): int
    {
        $bytes = array_values(unpack('C*', $character) ?: []);
        return match (count($bytes)) {
            1 => $bytes[0],
            2 => ($bytes[0] & 0x1F) << 6 | $bytes[1] & 0x3F,
            3 => ($bytes[0] & 0x0F) << 12 | ($bytes[1] & 0x3F) << 6 | $bytes[2] & 0x3F,
            default => ($bytes[0] & 0x07) << 18 | ($bytes[1] & 0x3F) << 12 | ($bytes[2] & 0x3F) << 6 | $bytes[3] & 0x3F,
        };
    }

    /** Whether any character is a control character (Unicode `Cc`). */
    public static function hasControl(string $value): bool
    {
        return preg_match('/\p{Cc}/u', $value) === 1;
    }

    /** `str::trim`: leading and trailing Unicode white space. */
    public static function trim(string $value): string
    {
        $class = '['.preg_quote(self::WHITE_SPACE, '/').']';
        return (string) preg_replace("/^{$class}+|{$class}+\$/u", '', $value);
    }

    /** `String::from_utf8_lossy`: invalid bytes become U+FFFD. */
    public static function lossy(string $value): string
    {
        if (preg_match('//u', $value) === 1) {
            return $value;
        }
        return (string) preg_replace_callback(
            '/([\x00-\x7F]|[\xC2-\xDF][\x80-\xBF]|\xE0[\xA0-\xBF][\x80-\xBF]|[\xE1-\xEC\xEE\xEF][\x80-\xBF]{2}|\xED[\x80-\x9F][\x80-\xBF]|\xF0[\x90-\xBF][\x80-\xBF]{2}|[\xF1-\xF3][\x80-\xBF]{3}|\xF4[\x80-\x8F][\x80-\xBF]{2})|./s',
            static fn (array $match): string => ($match[1] ?? '') !== '' ? $match[1] : "\u{FFFD}",
            $value,
        );
    }

    /** The number of characters (Unicode scalar values) of UTF-8 text. */
    public static function charCount(string $value): int
    {
        return (int) preg_match_all('/./su', $value);
    }

    /** The first `$count` characters of UTF-8 text. */
    public static function takeChars(string $value, int $count): string
    {
        preg_match_all('/./su', $value, $matches);
        return implode('', array_slice($matches[0], 0, $count));
    }

    /** `io::Error`'s `Display` for an operating system error. */
    public static function osError(int $code): string
    {
        $message = function_exists('posix_strerror') ? posix_strerror($code) : (self::ERRORS[$code] ?? "Unknown error {$code}");
        return "{$message} (os error {$code})";
    }

    /**
     * The `io::Error` behind the last failed PHP file function: PHP ends its
     * warning with the system's text, which names the error.
     */
    public static function lastError(int $fallback = 2): string
    {
        $last = error_get_last();
        error_clear_last();
        $message = is_array($last) ? $last['message'] : '';
        self::$codes ??= self::codes();
        $best = null;
        foreach (self::$codes as $text => $code) {
            if (str_ends_with($message, $text) && ($best === null || strlen($text) > strlen((string) array_search($best, self::$codes, true)))) {
                $best = $code;
            }
        }
        return self::osError($best ?? $fallback);
    }

    /** @return array<string, int> */
    private static function codes(): array
    {
        $codes = [];
        if (function_exists('posix_strerror')) {
            for ($code = 1; $code < 134; $code++) {
                $codes[posix_strerror($code)] ??= $code;
            }
            return $codes;
        }
        return array_flip(self::ERRORS);
    }
}
