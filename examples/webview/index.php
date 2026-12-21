<?php

declare(strict_types=1);

use Pam\Desktop\App;
use Pam\Desktop\Attributes\State;
use Pam\Desktop\Component;
use Pam\Desktop\Style;
use Pam\Desktop\UI\Button;
use Pam\Desktop\UI\Column;
use Pam\Desktop\UI\Row;
use Pam\Desktop\UI\Text;
use Pam\Desktop\UI\WebView;

require __DIR__.'/../../vendor/autoload.php';

/**
 * Exercises the web view: an inline page that talks to PHP through
 * `PamNative.postMessage`, a script injected from state, a remote page and
 * the allowed-host policy.
 *
 * The inline page also holds iframes that try to post to PHP and one on a
 * host outside the allowed list: only the main frame reaches `onMessage`,
 * and the policy holds iframes too (tests/e2e.json checks both).
 */
final class Web extends Component
{
    private const PAGE = <<<'HTML'
        <!doctype html>
        <meta charset="utf-8">
        <style>
          body { font: 16px system-ui, sans-serif; margin: 0; padding: 24px; background: #12161c; color: #e8ecf3; }
          button { font: inherit; padding: 10px 16px; border: 0; border-radius: 10px; background: #2f6bff; color: #fff; cursor: pointer; }
          #count { font-size: 44px; font-weight: 700; margin: 12px 0; }
          iframe { display: none; }
        </style>
        <h2>Inline page</h2>
        <div id="count">0</div>
        <button onclick="PamNative.postMessage('clicked ' + (++window.clicks))">Send a message to PHP</button>
        <iframe src="https://blocked.invalid/"></iframe>
        <script>
          window.clicks = 0;
          window.setCount = function (value) { document.getElementById('count').textContent = value; };
          PamNative.postMessage('page ready');

          // The bridge keeps no secret where the page can read it.
          var hex = /[0-9a-f]{32}/i, leaks = [];
          Object.getOwnPropertyNames(window).forEach(function (name) {
            try { if (typeof window[name] === 'string' && hex.test(window[name])) leaks.push(name); } catch (e) {}
          });
          if (hex.test(document.documentElement.outerHTML)) leaks.push('DOM');
          if (hex.test(String(PamNative.postMessage))) leaks.push('bridge source');
          PamNative.postMessage(leaks.length ? 'bridge secret visible: ' + leaks.join(', ') : 'bridge secret hidden');

          // One event carries the message and its origin in at most 1 MiB of
          // UTF-8: from inline HTML (origin "null") the room is 1048546
          // bytes. The first fits; the second is 2 bytes over, in fewer
          // characters, and reaches onError instead.
          PamNative.postMessage('x'.repeat(1048546));
          PamNative.postMessage('\u00e9'.repeat(524274));

          // Iframes of another origin try every way to post to PHP, then tell
          // this page (window.postMessage) what they tried.
          var probe = '<script>var tried = [];'
            + 'try { window.webkit.messageHandlers.pam.postMessage("from an iframe"); tried.push("webkit"); } catch (e) {}'
            + 'try { window.chrome.webview.postMessage("from an iframe"); tried.push("webview2"); } catch (e) {}'
            + 'try { window.PamNative.postMessage("from an iframe"); tried.push("bridge"); } catch (e) {}'
            + 'try { parent.PamNative.postMessage("from an iframe"); tried.push("parent bridge"); } catch (e) {}'
            + 'parent.postMessage("pam-probe:" + NAME + " " + (tried.join(",") || "none"), "*");<\/script>';
          var reports = [];
          window.addEventListener('message', function (event) {
            if (typeof event.data !== 'string' || event.data.indexOf('pam-probe:') !== 0) return;
            reports.push(event.data.slice(10));
            if (reports.length === 2) PamNative.postMessage('iframes tried: ' + reports.sort().join(' / '));
          });
          var sandboxed = document.createElement('iframe');
          sandboxed.setAttribute('sandbox', 'allow-scripts');
          sandboxed.srcdoc = probe.replace('NAME', '"sandboxed"');
          var data = document.createElement('iframe');
          data.src = 'data:text/html,' + encodeURIComponent(probe.replace('NAME', '"data"'));
          document.body.append(sandboxed, data);
        </script>
        HTML;

    #[State]
    public int $count = 0;

    #[State]
    public bool $remote = false;

    /** @var list<string> what the page reported, newest last */
    #[State]
    public array $events = ['Loading…'];

    public function render(): Column
    {
        $view = $this->remote
            ? WebView::make('https://example.com/')
            : WebView::make(self::PAGE)->injectedJavaScript("window.setCount({$this->count});");

        return Column::make(
            Text::make('WebView')->style(new Style(fontSize: 24, fontWeight: 700, textColor: 0xFF12161C)),
            $view
                ->key($this->remote ? 'remote' : 'inline')
                ->allowedHosts('example.com')
                ->onLoad(function (): void {
                    $this->record('Page loaded');
                })
                ->onError(function (string $message): void {
                    $this->record('Error: '.$message);
                })
                ->onMessage(function (string $message, string $origin): void {
                    $text = strlen($message) > 200 ? strlen($message).' bytes' : $message;
                    $this->record("Message: {$text} ({$origin})");
                })
                ->style(new Style(flexGrow: 1, borderRadius: 16, backgroundColor: 0xFF12161C)),
            Row::make(
                Button::make('Count +1 (PHP to page)')->onPress(function (): void { $this->count++; }),
                Button::make($this->remote ? 'Inline page' : 'example.com')->onPress(function (): void {
                    $this->remote = !$this->remote;
                    $this->events = ['Loading…'];
                }),
            )->style(new Style(gap: 8, alignItems: Pam\Desktop\Align::Center)),
            Column::make(...array_map(
                static fn (string $event): Text => Text::make($event)->style(new Style(fontSize: 13, textColor: 0xFF5B6472)),
                $this->events,
            ))->style(new Style(gap: 2)),
        )->style(new Style(flexGrow: 1, padding: 28, gap: 14, backgroundColor: 0xFFF7F8FA));
    }

    private function record(string $event): void
    {
        $this->events = array_slice([...$this->events, $event], -10);
    }
}

App::run(new Web());
