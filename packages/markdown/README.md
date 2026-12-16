# PAM Desktop Markdown

`Pam\Desktop\Markdown`: Markdown rendered as native elements, with no web view. Paragraphs and headings are selectable rich text with links you can press; lists, quotes, code blocks and tables are boxes.

It ships inside `pushinbr/pam-desktop`; there is no separate Composer package.

```php
use Pam\Desktop\Markdown\Markdown;

Markdown::render("**Deploy** is done, see [the log](https://ci.example.com/42).");
```

The supported syntax, links and `MarkdownTheme`: [docs/markdown.md](../../docs/markdown.md).
