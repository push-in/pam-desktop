# PAM Desktop Charts

`Pam\Desktop\Charts`: line, area, bar and donut charts, sparklines and progress rings. A chart is an immutable value turned into vector commands and painted by the backend's native canvas ([Canvas](../canvas)): Cairo on GTK, Core Graphics on AppKit, Direct2D on Win32. Nothing is rasterized in PHP and no web view is involved.

It ships inside `pushinbr/pam-desktop`; `pushinbr/pam-desktop-charts` in `composer.json` names it inside this repository and is not published on its own.

```php
// index.php, before App::run()
use Pam\Desktop\Charts\Charts;

Charts::register();
```

The chart types, their data, themes and interaction: [docs/charts.md](../../docs/charts.md).
