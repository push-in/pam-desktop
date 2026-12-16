# PAM Desktop Canvas

`Pam\Desktop\Canvas`: vector drawing painted by the backend's native canvas (Cairo on GTK, Core Graphics on AppKit, Direct2D on Win32). `Canvas` builds rectangles, rounded rectangles, circles, sectors, polygons, lines, arcs, dashed lines, paths with solid or gradient fills and single-line text; `CanvasView` shows the scene and reports pointer down, move and up. [Charts](../charts) draws with it.

It ships inside `pushinbr/pam-desktop`; `pushinbr/pam-desktop-canvas` in `composer.json` names it inside this repository and is not published on its own.

```php
use Pam\Desktop\Canvas\Canvas;
use Pam\Desktop\Canvas\CanvasView;

$canvas = (new Canvas())
    ->fillRect(0, 0, 100, 100, '#ffffff')
    ->roundRect(2, 2, 10, 10, 2, '#12345680')
    ->circle(5, 5, 2, '#ff0000')
    ->line(0, 1, 10, 1, '#000000');

return CanvasView::make($canvas->scene())->toElement();
```

The drawing calls: [docs/charts.md](../../docs/charts.md#the-canvas-library). The `Canvas` and `DrawingCanvas` elements: [docs/media-and-web.md](../../docs/media-and-web.md).
