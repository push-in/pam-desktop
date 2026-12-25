<?php

declare(strict_types=1);

// The packages under packages/* carry composer.json files with names of their
// own (pushinbr/pam-desktop-ssh, -printing, -qr...), but none is published:
// their code ships inside pushinbr/pam-desktop through the root autoload. The
// documentation must say so instead of telling readers to require a package
// that Composer cannot find.

$assert ??= static function (bool $condition, string $message): void {
    if (!$condition) {
        fwrite(STDERR, $message."\n");
        exit(1);
    }
};

$repository = dirname(__DIR__, 3);
$readJson = static function (string $path): array {
    $data = json_decode((string) file_get_contents($path), true, flags: JSON_THROW_ON_ERROR);

    return is_array($data) ? $data : [];
};

$root = $readJson($repository.'/composer.json');
$rootAutoload = $root['autoload']['psr-4'] ?? [];
$rootRequire = $root['require'] ?? [];
$rootSuggest = $root['suggest'] ?? [];

// name => [directory, requirements the root does not bring]
$included = [];
foreach (glob($repository.'/packages/*/composer.json') ?: [] as $manifest) {
    $package = $readJson($manifest);
    $name = (string) ($package['name'] ?? '');
    if ($name === 'pushinbr/pam-desktop') {
        continue;
    }
    $directory = basename(dirname($manifest));
    foreach ($package['autoload']['psr-4'] ?? [] as $namespace => $path) {
        $expected = 'packages/'.$directory.'/'.rtrim((string) $path, '/').'/';
        $assert(
            rtrim((string) ($rootAutoload[$namespace] ?? ''), '/').'/' === $expected,
            "{$name}: the root composer.json must map {$namespace} to {$expected}, or the package is not included in pushinbr/pam-desktop.",
        );
    }
    $missing = [];
    foreach (array_keys($package['require'] ?? []) as $requirement) {
        if ($requirement === 'php' || str_starts_with($requirement, 'ext-') || str_starts_with($requirement, 'pushinbr/pam-desktop')) {
            continue;
        }
        if (!isset($rootRequire[$requirement])) {
            $assert(isset($rootSuggest[$requirement]), "{$name} requires {$requirement}, which the root composer.json neither requires nor suggests.");
            $missing[] = $requirement;
        }
    }
    $included[$name] = [$directory, $missing];
}
$assert(isset($included['pushinbr/pam-desktop-ssh'], $included['pushinbr/pam-desktop-printing']), 'The included packages were not found under packages/*.');

// Names the core points to when a class moved to a separate plugin
// (MovedToPlugin::alias). They appear in documentation only as quoted errors.
$plugins = [];
$sources = new RecursiveIteratorIterator(new RecursiveDirectoryIterator($repository.'/packages/desktop/src', FilesystemIterator::SKIP_DOTS));
foreach ($sources as $source) {
    if ($source->getExtension() === 'php' && preg_match_all("~'(pushinbr/pam-desktop-[a-z0-9-]+)'~", (string) file_get_contents($source->getPathname()), $found)) {
        foreach ($found[1] as $plugin) {
            $plugins[$plugin] = true;
        }
    }
}

$documents = array_merge(
    glob($repository.'/README.md') ?: [],
    glob($repository.'/docs/*.md') ?: [],
    glob($repository.'/packages/*/README.md') ?: [],
);
$shipsInside = 'ships inside `pushinbr/pam-desktop`';
foreach ($documents as $document) {
    $text = (string) file_get_contents($document);
    $relative = substr($document, strlen($repository) + 1);
    preg_match_all('~pushinbr/pam-desktop-[a-z0-9-]+~', $text, $names);
    $mentionsIncluded = false;
    foreach (array_unique($names[0]) as $name) {
        $assert(
            isset($included[$name]) || isset($plugins[$name]),
            "{$relative} names {$name}, which is neither a package under packages/* nor a plugin the core points to.",
        );
        $mentionsIncluded = $mentionsIncluded || isset($included[$name]);
    }
    $assert(
        preg_match('~composer\s+require\b[^\n`]*pushinbr/pam-desktop-~', $text) !== 1,
        "{$relative} tells readers to require a pushinbr/pam-desktop-* package; it ships inside pushinbr/pam-desktop.",
    );
    $assert(
        !$mentionsIncluded || str_contains($text, $shipsInside),
        "{$relative} names an included package without saying it {$shipsInside}.",
    );
}

foreach ($included as $name => [$directory, $missing]) {
    $readme = $repository.'/packages/'.$directory.'/README.md';
    if (!is_file($readme)) {
        continue;
    }
    $text = (string) file_get_contents($readme);
    $assert(str_contains($text, $shipsInside), "packages/{$directory}/README.md must say that {$name} {$shipsInside}.");
    foreach ($missing as $requirement) {
        $assert(
            str_contains($text, 'composer require '.$requirement),
            "packages/{$directory}/README.md must tell readers to require {$requirement}, which pushinbr/pam-desktop only suggests.",
        );
    }
}
