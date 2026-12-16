# PAM Desktop UI

`Pam\DesktopUi`: ready controls written as PAM Desktop templates. It includes selects, multi-selects, autocomplete, a date picker, toasts, checkboxes, a code editor and a few smaller pieces. They are ordinary components made of native views, so they follow the backend they run on and need no host feature of their own.

It ships inside `pushinbr/pam-desktop`; `pushinbr/pam-desktop-ui` in `composer.json` names it inside this repository and is not published on its own.

```php
// index.php, before App::run()
use Pam\DesktopUi\DesktopUI;

DesktopUI::boot(__DIR__.'/.pam-desktop/desktop-ui');
```

`DesktopUI::boot()` registers the controls as template tags. Popups and toasts draw in a `SelectProvider` portal; every control, its options and an example screen: [docs/desktop-ui.md](../../docs/desktop-ui.md).
