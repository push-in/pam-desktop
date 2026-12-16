# PAM Desktop Code

`Pam\Desktop\Code`: syntax colouring for source code (`Highlighter`, `CodeTheme`) and a client for language servers (`Lsp`). The `vscode` example's editor and the `CodeEditor` control of [DesktopUI](../desktop-ui) use it.

It ships inside `pushinbr/pam-desktop`; there is no separate Composer package.

```php
use Pam\Desktop\Code\Highlighter;

$language = Highlighter::language($path);            // 'php', 'rust', … or null
$lines = Highlighter::lines($source, $language);     // one list of [text, ARGB colour] per line
```

Languages, themes and the language server client: [docs/code.md](../../docs/code.md).
