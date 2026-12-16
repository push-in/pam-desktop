# Modules

Modules are the services the host offers to PHP: storage, files, the network, databases, timers and a few system dialogs. This page describes each one and what it does when a call fails.

`examples/modules` exercises timers, storage, alerts, the clipboard, device information and the appearance preference.

## How a module call works

Every call is asynchronous. PHP sends a request to the host and returns at once; the result arrives later as a callback, and the component renders again after the callback returns.

```php
Storage::get('launches', function (?string $value): void {
    $this->launches = (int) $value + 1;
});
```

- A request gets exactly one answer: success with a payload, or failure with a message.
- Blocking work (disk, network, SQLite) runs on host threads, never on the UI thread and never in PHP.
- After a hot reload, answers to requests made by the previous worker are dropped.

### Failures

Each API reports a failure in one of three ways. The sections below say which.

| Style | What happens on failure |
| --- | --- |
| Failure closure | An optional `$failure` (or `$onError`) argument receives the message or the exception. Without it, the failure is thrown. |
| Thrown | A `RuntimeException` or a `NativeModuleException` is thrown from the callback. |
| Quiet | The success callback receives `null`, `false` or an empty value. |

An exception thrown from a module callback is reported like any uncaught error: in development the [error overlay](development.md#the-error-overlay) shows it as a module callback error.

## Storage

`Pam\Desktop\Storage\Storage` is a small durable key/value store for strings: preferences, the last opened document, a cached response.

```php
use Pam\Desktop\Storage\Storage;

Storage::set('theme', 'dark');

Storage::get('theme', function (?string $value): void {
    $this->theme = $value ?? 'light';
});
```

- Values live in one JSON file, `storage.json`, in the data directory. Writes are committed atomically, and a `get` after a `set` sees the new value.
- A value holds at most 262,144 bytes. `StorageBudget::encodeList()` and `encodeObject()` trim JSON to fit.
- Keys match `[A-Za-z0-9_.-]{1,128}`. Any other identifier is mapped to one by `Storage::safeKey()`, which `get` and `set` apply for you.

| Call | Success | Failure |
| --- | --- | --- |
| `get($key, $callback, $onError)` | `?string`; `null` when the key has no value | `$onError(NativeModuleException)`, or thrown |
| `set($key, $value, $callback, $onError)` | `$callback()` | `$onError(NativeModuleException)`, or thrown |

## Secure storage

`Pam\Desktop\Storage\SecureStorage` keeps small secrets (tokens, PIN hashes, keys) in the keychain of the system: the Secret Service on Linux, the Keychain on macOS, the Credential Manager on Windows.

```php
use Pam\Desktop\Storage\SecureStorage;

SecureStorage::set('api-token', $token, function (bool $stored): void {
    $this->signedIn = $stored;
});

SecureStorage::get('api-token', function (?string $token): void {
    $this->token = $token; // null means the key is absent
}, function (string $error): void {
    $this->error = 'The system keychain is unavailable.';
});
```

- A key holds 1 to 256 characters and a value at most 65,536 characters; longer arguments throw `InvalidArgumentException` before the call.
- Each secret is one keychain entry of the application. A value too large for a keychain entry is stored in a file under `secure/` in the data directory, encrypted with AES-256-GCM under a random key that is itself the keychain entry.
- Nothing is ever stored in the clear. When no keychain can be reached (a Linux session without a Secret Service, for instance), every call fails.

| Call | Success | Failure |
| --- | --- | --- |
| `get($key, $callback, $failure = null)` | `?string`; `null` when the key has no value | Calls `$failure(string)` when supplied; otherwise `null` for compatibility |
| `set($key, $value, $callback)` | `true` | Quiet: `false` |
| `delete($key, $callback)` | `true` | Quiet: `false` |

Provide the optional failure callback when restoration must distinguish an unavailable keychain from an absent session. Existing two-argument callers continue to receive `null` for both cases.

**Tests.** The keychain entries are named after the `applicationId`, not the data directory: `PAM_DESKTOP_DATA_DIR` (and `PAM_DESKTOP_STATE_DIR`) move the files and the encrypted large values, but a test run with another data directory still reads and writes the real keychain entries of the application. Start the host with `PAM_DESKTOP_SECURE_STORAGE=memory` to keep the secrets in the host process instead: the keychain is never touched and everything is gone when the host exits (it prints a line saying so). In PHP unit tests without a host, use a test transport (`NativeModules::useTransport()`).

## Files

`Pam\Desktop\System\Files` is the application's private file sandbox. Every path is relative to `pam-files/` in the data directory. A path that would leave that directory, including through a symbolic link, is refused.

```php
use Pam\Desktop\FileReference;
use Pam\Desktop\System\Files;

Files::write('notes/today.txt', $this->text, function (): void {
    $this->saved = true;
});

Files::read('notes/today.txt', function (string $contents): void {
    $this->text = $contents;
});

Files::list('notes', function (array $files): void {
    $this->names = array_map(static fn (FileReference $file): string => $file->name, $files);
});
```

File contents cross the bridge only in `read`, `write` and `save`, at most 768,000 bytes (`Files::MAX_CONTENT_BYTES`, 750 KiB). The bytes travel base64-encoded inside a bridge message of one mebibyte, next to the path, so the limit is below 1 MiB. `write` and `save` throw an `InvalidArgumentException` with the limit and the size before anything reaches the host; `read` of a larger file fails with "File contents exceed the bridge limit of 768000 bytes". Everything else (copies, downloads, imports) has no such limit: it moves bytes inside the host and hands PHP a `FileReference` with `path`, `name`, `mimeType` and `size`. `FileReference::uri()` returns a `pam-file:///` URI that `Image` and `MediaPlayer` accept as a source.

| Call | Success | Failure |
| --- | --- | --- |
| `read($path, $callback, $failure)` | `string` | Failure closure; without one, thrown (`RuntimeException`) |
| `write($path, $contents, $callback, $failure)` | `$callback()` | Failure closure; without one, thrown |
| `list($directory, $callback)` | `list<FileReference>` | Thrown |
| `delete($path, $callback)` | `$callback()` | Thrown |
| `exists($path, $callback, $failure)` | `bool`; directories report `false` | Failure closure. Only an invalid path fails. |
| `find($path, $callback, $failure)` | `?FileReference`; `null` when the file is missing | Failure closure |
| `stat($path, $callback, $missing, $failure)` | `FileReference` | A missing file calls `$missing`; other failures go to the failure closure |
| `move($from, $to, $callback, $failure, $overwrite)` | `FileReference` | Failure closure |
| `copy($from, $to, $callback, $failure, $overwrite)` | `FileReference` | Failure closure |
| `makeDirectory($path, $callback, $failure)` | The normalized relative path | Failure closure |
| `sha256($path, $callback, $failure)` | The hexadecimal digest | Failure closure |
| `copyAsset($assetPath, $destination, $callback)` | `FileReference` of the copy of a bundled file | Thrown |
| `open($path, $mimeType, $callback, $failure)` | `$callback()` once the file opened in its default application | Failure closure |

Typical failure messages are "File does not exist", "Destination already exists" and "Source does not exist".

### Saving a file chosen by the user

`Files::save($contents, $defaultName, $completed, $failure, $title)` opens the native save dialog and writes `$contents` (at most `Files::MAX_CONTENT_BYTES`, 768,000 bytes) where the user chose. It is the one call that writes outside the sandbox, and only to the path picked in the dialog.

```php
Files::save($csv, 'report.csv', function (bool $saved): void {
    $this->status = $saved ? 'Saved.' : 'Cancelled.';
}, function (string $error): void {
    $this->status = $error;
});
```

- `$completed(false)` means the user cancelled.
- `$defaultName` is at most 255 bytes, without `/`, `\` or control characters.
- The file is written to a temporary file next to the destination and moved over it, so a failed write never leaves half a file. A destination that is a symbolic link or not a regular file is refused.
- Only one save dialog can be open at a time; a second call throws.
- `$title` is the title of the dialog. Without one it is the localized default ("Save file", "Salvar arquivo", "Guardar archivo"; see [Internationalization](i18n.md)).

### Downloads

```php
use Pam\Desktop\FileDownloadProgress;

Files::downloadWithProgress(
    'https://example.com/report.pdf',
    'downloads/report.pdf',
    function (FileReference $file): void {
        $this->report = $file->path;
    },
    function (FileDownloadProgress $progress): void {
        $this->received = $progress->bytesWritten;
    },
    failure: function (string $message): void {
        $this->error = $message;
    },
);
```

`download()` and `downloadWithProgress()` fetch an HTTPS resource straight into the sandbox. The URL must be absolute, HTTPS and without credentials; the limit is 64 MiB by default and 256 MiB at most. Invalid arguments throw `InvalidArgumentException` before the call. `downloadWithProgress()` returns an id for `Files::cancelDownload()`.

### Pickers

`Files::pick()` and `Files::pickMany()` open the native file dialog and copy what the user chose into the sandbox, off the UI thread. PHP receives references to the copies.

```php
use Pam\Desktop\MediaPickerType;

Files::pick(MediaPickerType::Image, function (?FileReference $file): void {
    if ($file !== null) {
        $this->avatar = $file->uri();
    }
}, failure: function (string $message): void {
    $this->error = $message;
});
```

- `MediaPickerType` is `Image`, `Video`, `Audio`, `Media` or `Any`.
- A cancelled dialog is not a failure: `pick` reports `null` and `pickMany` an empty list.
- A failed import goes to the failure closure, or is thrown without one.

To get the real path of a user's file instead of a private copy, use `Dialog`: see [Desktop shell](desktop-shell.md#file-dialogs).

### Sharing

`Share::text()` and `Share::files()` open the share sheet of the system on macOS (the sharing service picker) and on Windows (the share dialog); neither was run on a real machine.

Linux has no share sheet, so the host opens a menu at the pointer with what a desktop can do with the content:

| Entry | Shown for | Does |
| --- | --- | --- |
| Open link | text that is one `http` or `https` address | opens it in the browser |
| Copy | text, files | puts the text, or the files as a file list, on the clipboard |
| Send by e-mail… | text; files when `xdg-email` is installed | opens a message in the mail application, with the title as subject and the files attached |
| Open with… | one file | asks for the application to open it with |
| Show in folder | files | opens the file manager on the first file |

On every system the call succeeds once the sheet or the menu was shown, also when the user closes it without choosing.

### Not available on desktop

Sharing with one application (`packageName`, `fileToPackage()`) is refused everywhere: the user picks the application in the sheet. `Files::importUri()` fails with "Only content URIs can be imported".

## HTTP

`Pam\Desktop\Http\Http` makes network requests from host threads.

```php
use Pam\Desktop\Http\Http;
use Pam\Desktop\Http\HttpResponse;

Http::get('https://api.example.com/invoices', function (HttpResponse $response): void {
    if ($response->transportFailed()) {
        $this->error = $response->error;
        return;
    }
    if ($response->successful()) {
        $this->invoices = json_decode($response->body, true);
    }
});

Http::json('POST', 'https://api.example.com/invoices', ['total' => 4200], function (HttpResponse $response): void {
    $this->created = $response->statusCode === 201;
});
```

Rules enforced by the host:

- Requests go to `https://` only. Plain `http://` is accepted for loopback hosts, and for any host in `pam-desktop dev`.
- Redirects are never followed: a 3xx response is returned as it is.
- Certificates are verified against the trust store of the system.
- On Linux and macOS requests go through the system's libcurl (`libcurl.so.4` or `libcurl-gnutls.so.4`; `/usr/lib/libcurl.4.dylib` on macOS), loaded the first time a request is made; on Windows through Winsock and SChannel.
- A request body holds at most one mebibyte and a response body at most 900 KiB; a larger response fails. The methods are GET, POST, PUT, PATCH and DELETE. The timeout is 30 seconds by default, from 1 to 120 seconds.

| Call | Notes |
| --- | --- |
| `Http::get($url, $callback)` | |
| `Http::post`, `put`, `patch`, `delete($url, $callback, $headers, $body, $timeoutMs)` | |
| `Http::request($method, $url, $callback, $headers, $body, $timeoutMs)` | |
| `Http::json($method, $url, $data, $callback, $headers, $timeoutMs)` | Encodes `$data` and sets the JSON headers. |
| `Http::upload(...)`, `Http::uploadWithProgress(...)` | PUT a file of the sandbox without reading it into PHP. |
| `Http::multipart($url)` | Starts a multipart form upload. |

**Failure: quiet.** The callback always receives an `HttpResponse`. When no response arrived (offline, DNS, TLS, timeout, refused URL) its `statusCode` is `0`, its `error` holds the message and `transportFailed()` is `true`. An HTTP error status is a normal response: check `successful()` or `statusCode`.

`Http::create($baseUrl, $headers, $timeout, $retry)` returns an `HttpClient` with a base URL, default headers and interceptors. Its requests return a pending response with `then()` and `catch()` instead of taking a callback; a transport failure or a status of 400 and above rejects with an `HttpError`.

## SQLite

`Pam\Desktop\Database\SQLite` gives the application local databases. A database is a file under `pam-databases/` in the data directory, opened on first use. Every call runs on one host thread, so results arrive in call order.

```php
use Pam\Desktop\Database\SQLite;
use Pam\Desktop\Modules\NativeModuleException;

SQLite::execute('app.db', 'CREATE TABLE IF NOT EXISTS notes (id INTEGER PRIMARY KEY, body TEXT NOT NULL)');

SQLite::execute('app.db', 'INSERT INTO notes (body) VALUES (?)', [$this->draft]);

SQLite::query(
    'app.db',
    'SELECT id, body FROM notes ORDER BY id DESC LIMIT ?',
    [50],
    function (array $rows): void {
        $this->notes = $rows;
    },
    function (NativeModuleException $error): void {
        $this->error = $error->getMessage();
    },
);
```

| Call | Meaning |
| --- | --- |
| `execute($database, $sql, $arguments, $callback, $onError)` | One statement. |
| `query($database, $sql, $arguments, $callback, $onError)` | Rows as a list of associative arrays. |
| `executeMany($database, $sql, $argumentSets, $callback, $onError)` | One prepared statement for every argument set, in one transaction. |
| `transaction($database, $statements, $callback, $onError)` | Several statements atomically. |
| `transactionIf($database, $guardSql, $guardArguments, $statements, $callback, $onError)` | Several statements atomically, only when a guard query says so. |

`transactionIf` opens a `BEGIN IMMEDIATE` transaction, runs `$guardSql`, a read-only query that must return one row with one integer column of 0 or 1, and runs `$statements` only when it is 1. `$callback(bool)` receives whether they were applied; with 0 nothing is committed. Because the guard and the writes share the transaction, nothing can change the guarded rows between the two:

```php
SQLite::transactionIf(
    'app.db',
    'SELECT COUNT(*) = 0 FROM payments WHERE order_id = ?',
    [$orderId],
    [
        ['sql' => 'INSERT INTO payments (order_id, amount) VALUES (?, ?)', 'arguments' => [$orderId, $amount]],
        ['sql' => 'UPDATE orders SET paid = 1 WHERE id = ?', 'arguments' => [$orderId]],
    ],
    function (bool $applied): void {
        $this->message = $applied ? 'Paid.' : 'This order was already paid.';
    },
);
```

- A database name matches `[A-Za-z0-9_.-]{1,128}`. Arguments are scalars or `null` and are bound with their types.
- A query returns at most 1000 rows, 256 columns and about one mebibyte. Beyond that the call fails with a message that tells you to paginate. Use `LIMIT` and `OFFSET`.
- A batch holds 1 to 10,000 statements or argument sets.

**Failure: failure closure.** `$onError` receives a `NativeModuleException` whose message is the SQLite error. Without `$onError` the exception is thrown. Invalid arguments throw `InvalidArgumentException` before the call.

SQLite is compiled into the host (vendored in `host/vendor/sqlite`); the module is always available.

### Migrations

`Migrations::run()` brings a database's schema up to date. Each migration has a version from 1 and one statement or a list of them (a string holds one statement). The version lives in the database (`PRAGMA user_version`), so a fresh install runs every migration and an update runs only the new ones:

```php
use Pam\Desktop\Database\Migrations;

Migrations::run('board.db', [
    1 => 'CREATE TABLE boards (id TEXT PRIMARY KEY, title TEXT NOT NULL)',
    2 => [
        'CREATE TABLE cards (id TEXT PRIMARY KEY, board_id TEXT NOT NULL REFERENCES boards(id), title TEXT)',
        'CREATE INDEX cards_board ON cards (board_id)',
    ],
    3 => 'ALTER TABLE cards ADD COLUMN due_at INTEGER',
], function (int $version, array $applied): void {
    $this->load(); // the schema is at $version; $applied lists what ran now
});
```

- Every pending migration and the new version are written in one transaction. When one fails, `onError` receives the error and the database stays at its previous version, as if nothing ran.
- The version is checked again inside the transaction, so two windows starting together never run a migration twice.
- Keep old migrations as they are and add new versions. A database already past the last version (opened by a newer build) is left alone and reported at its version.

## WebSocket

`Pam\Desktop\Network\WebSocket` keeps a text WebSocket open in the host. A native reader waits for messages; PHP does not poll.

```php
use Pam\Desktop\Network\WebSocket;
use Pam\Desktop\Network\WebSocketEvent;

$this->socket = WebSocket::connect(
    'wss://example.com/live',
    function (WebSocketEvent $event, string $text): void {
        match ($event) {
            WebSocketEvent::Open => $this->online = true,
            WebSocketEvent::Text => $this->messages[] = $text,
            WebSocketEvent::Closed, WebSocketEvent::Failed => $this->online = false,
        };
    },
    function (NativeModuleException $error): void {
        $this->error = $error->getMessage();
    },
    owner: $this,
);

$this->socket->send('{"type":"ping"}');
$this->socket->close();
```

| Call | Meaning |
| --- | --- |
| `connect($url, $event, $failed, $owner)` | Opens the connection. With an `$owner` component, the socket is disposed when the component unmounts. |
| `send($text, $queued, $failed)` | Sends a UTF-8 text message of at most 64 KiB. `$queued` means the host queued it, not that the server received it. Throws when the socket is not open. |
| `isOpen()`, `close()`, `dispose()` | State; close the connection; close and release it. |

- Only `wss://` is allowed, except `ws://` to a loopback address or in `pam-desktop dev`. URLs with credentials or a fragment are refused; at most 2048 bytes.
- At most 4 connections at a time. Incoming messages are at most 64 KiB, and at most 32 events or 256 KiB wait for PHP: a client that cannot keep up gets a `Failed` event instead of losing messages silently.
- Text messages only. Reconnection is left to the application.
- TLS goes through the same stack as the HTTP client (libcurl on Linux and macOS, SChannel on Windows), with the root certificates of the system.

## SSH

The `ssh` module keeps SSH sessions in the host: remote commands, SFTP with uploads and downloads, local port forwarding and interactive shells whose output can go straight to a native terminal without PHP. The PHP API, namespace `Pam\DesktopSsh`, ships inside `pushinbr/pam-desktop`: nothing else to require; see its [README](../packages/ssh/README.md). The methods, events, limits and the terminal hub are described in [SSH](ssh.md). It is always built into the host (`host/modules/ssh`).

## Printing

The `printing` module prints text documents through the print dialog of the system (GTK with Cairo and Pango, `NSPrintOperation` on macOS, the Windows print dialog with GDI spooling on a worker thread). The PHP API, namespace `Pam\DesktopPrinting`, ships inside `pushinbr/pam-desktop`: nothing else to require; see its [README](../packages/desktop-printing/README.md). Verified on Linux with Print to File; not run on macOS or Windows, and not tested on a physical printer.

## Timers

`Pam\Desktop\System\Timers` schedules callbacks. The host keeps the deadlines; PHP sleeps until one fires.

```php
use Pam\Desktop\System\TimerHandle;
use Pam\Desktop\System\Timers;

$tick = Timers::every(1000, function (TimerHandle $timer): void {
    $this->seconds++;
});

Timers::timeout(3000, function (): void {
    $this->toastVisible = false;
});

$tick->cancel();
```

| Call | Meaning |
| --- | --- |
| `Timers::timeout($milliseconds, $callback, $failure)` | Runs once. Returns a `TimerHandle`. |
| `Timers::every($milliseconds, $callback, $failure)` | Runs repeatedly; the interval is at least 16 ms. Returns a `TimerHandle`. |
| `Timers::after($milliseconds, $callback, $failure)` | Runs once and cannot be cancelled. |
| `TimerHandle::cancel()`, `Timers::cancel($handle)` | Stops a timer. |

A delay is between 0 and 86,400,000 ms. The host has no interval of its own: after each tick PHP arms the next one, so a repeating timer drifts by the time PHP takes to handle a tick. Do not use a timer to animate; use an [animation](animation-and-gestures.md).

**Failure: failure closure.** `$failure` receives the message; without it a `RuntimeException` is thrown.

## Device information

```php
use Pam\Desktop\System\DeviceInfo;

DeviceInfo::get(function (DeviceInfo $info): void {
    $this->device = sprintf('%s · %s', $info->locale, $info->timeZone);
});
```

| Property | On desktop |
| --- | --- |
| `width`, `height`, `density` | The window's content size and the display scale. |
| `appearance`, `appState` | Light or dark; `AppState::Active` (the main window has the focus), `Inactive` (visible, without the focus) or `Background` (minimized or hidden). |
| `timeZone` | IANA id from `TZ`, `/etc/localtime` or `/etc/timezone`; `UTC` when unknown. |
| `locale` | BCP 47 tag from `LC_ALL`, `LC_NUMERIC` or `LANG`; `en-US` when unknown. |
| `appVersion`, `buildNumber` | `version` and `build` of `pam-desktop.json`. |
| `safeArea*`, `memoryClassMb`, `lowRamDevice`, `powerSaveMode`, `manufacturer`, `model` | Always zero, false or empty. |

**Failure: failure closure.** `DeviceInfo::get($callback, $failure)`.

`Platform::os()` tells the operating system synchronously; see [Desktop shell](desktop-shell.md#platform-checks).

## Device status

`Pam\Desktop\System\DeviceStatus` reports the battery, the kind of network and the power saving mode, once or on every change.

```php
use Pam\Desktop\DeviceStatus as Status;
use Pam\Desktop\NetworkType;
use Pam\Desktop\System\DeviceStatus;

DeviceStatus::read(function (Status $status): void {
    $this->battery = $status->batteryLevel;
});

$watch = DeviceStatus::watch(function (Status $status): void {
    $this->offline = $status->networkType === NetworkType::None;
});

DeviceStatus::unwatch($watch);
```

| Property | Meaning |
| --- | --- |
| `batteryLevel` | Charge from 0 to 1; `-1` when the machine has no battery or the level is unknown. |
| `charging` | The battery is charging, or full. |
| `networkType` | `NetworkType::None`, `Wifi`, `Cellular`, `Ethernet` or `Other`. |
| `expensiveNetwork` | `true` on a cellular network. |
| `lowPowerMode` | The system is saving energy. |

`watch($callback, $intervalMs)` calls back with the current status and then only when something changed. The host samples every `$intervalMs`, 1000 by default, from 250 to 60,000; a watch costs one polling thread, which exits with the last `unwatch()`.

Where the values come from:

| | Linux | macOS | Windows |
| --- | --- | --- | --- |
| Battery | The system battery under `/sys/class/power_supply`; batteries of peripherals are skipped. | `pmset -g batt` | `GetSystemPowerStatus` |
| Network | `/sys/class/net`: a wired interface that is up, else a wireless one, else none. Never `Cellular`. | The interface of the default route (`route`), Wi-Fi or Ethernet according to `networksetup`. Never `Cellular`. | `GetAdaptersAddresses`: the connected adapters that have a gateway. |
| Power saving | The ACPI platform profile is `low-power` or `quiet`. | Low Power Mode in `pmset -g`. | Battery saver is on. |

On macOS the system tools are asked at most every 10 seconds. The macOS and Windows columns are written and type-checked but have not run on a real machine.

**Failure: thrown.** A failed read throws a `RuntimeException` from the callback.

## Linking

`Pam\Desktop\System\Linking` opens URLs in the default application of the system and reports the URL the application was launched with.

```php
use Pam\Desktop\System\Linking;

Linking::open('https://example.com/help', failure: function (string $message): void {
    $this->error = $message;
});

Linking::initial(function (?string $url): void {
    if ($url !== null) {
        $this->route($url);
    }
});
```

| Call | Success | Failure |
| --- | --- | --- |
| `open($url, $opened, $failure)` | `$opened()` | Failure closure. "Unsupported URL scheme" for anything other than `https`, `http`, `mailto`, `tel` and `geo`. |
| `canOpen($url, $callback, $failure)` | `bool`: whether the scheme is one of those | Failure closure |
| `initial($callback, $failure)` | `?string`: the launch URL, once | Failure closure |
| `listen($callback)` | Each URL that arrives while the application runs | Thrown |

The launch URL is the `url` argument of `pam-desktop run` or `dev`, or else the value of `PAM_DESKTOP_LAUNCH_URL` when the host starts. `initial()` reports it once.

`listen()` receives each link that reaches the application while it runs and returns an id for `Linking::unsubscribe()`. Only one `listen()` may be active at a time. Links that arrive while no listener waits are kept, 32 at most, and delivered to the next one; a link longer than 8192 bytes is dropped.

### Deep links

An application is opened by links when its manifest declares `urlSchemes`; the installers register the schemes with the system. With `singleInstance` (the default under `run` for an application that declares schemes) the application runs once, and a later launch hands its link to the running instance. Both keys are described in [Distribution](distribution.md#links-and-single-instance).

How a link reaches an application that already runs:

| System | Mechanism |
| --- | --- |
| Linux | With `singleInstance` the GTK application is unique: the second launch forwards its link to the first, which presents its window, and exits. |
| macOS | The system calls `application:openURLs:` of the running application. The link that launched the application arrives the same way, so `listen()` receives it and `initial()` may be empty. |
| Windows | With `singleInstance` a named mutex tells the second launch that the application runs; it hands its link over with `WM_COPYDATA` and exits. |

A second launch without a link brings the running application to the front on Linux.

`examples/links` claims the `pamlinks` scheme and shows the launch link and every link received later:

```bash
build/pam-desktop run examples/links pamlinks://first
build/pam-desktop run examples/links pamlinks://second
```

The second command hands `pamlinks://second` to the window of the first and returns. The Linux mechanism runs; the macOS and Windows ones are written and type-checked but have not run on a real machine.

## Screen capture protection

`Pam\Desktop\System\Screen` asks the system to keep every window of the application, current and future, out of screenshots and screen recordings.

```php
use Pam\Desktop\System\Screen;

Screen::secure(true, function (bool $enforced): void {
    $this->protected = $enforced;
});

Screen::claim('app-lock');
Screen::release('app-lock');
```

| Call | Meaning |
| --- | --- |
| `Screen::secure($enabled, $callback)` | Turns the protection on or off for the whole application. `$callback` receives whether the system enforces it. |
| `Screen::claim($owner, $callback)`, `Screen::release($owner, $callback)` | A named claim, for independent features. The protection stays on while any claim is held. |
| `Screen::claimed($owner)` | Whether that claim is held. |
| `Screen::isSecure()` | Whether the application asks for protection, by `secure()`, a claim or a route. It does not tell whether the system enforces it. |

A route asks for protection while it is the active route of its navigator: `new ScreenOptions(secure: true)`, or `->secure()` on a route declared with `Route::screen()`.

| System | What happens |
| --- | --- |
| Linux | Not enforced. The GTK backend does not implement it and the callback receives `false`. |
| macOS | The sharing type of every window is set to none. Not run on a real machine. |
| Windows | Every window is excluded from captures; on a system that cannot exclude a window, it is captured as a black rectangle. Not run on a real machine. |

## Text measurement

`Pam\Desktop\System\TextMeasure::width($text, $size, $weight, $family)` returns
a single-line width measured by the host (`text.measure`, the measurer that
sizes text nodes), for code that lays text out in PHP. The first read returns
null and asks the host once; the components that read it render again when
the width arrives. Widths stay in a bounded cache. The charts use it for fonts
they have no built-in metrics for. Hosts round widths up to whole pixels.

## Toasts

`Pam\Desktop\System\Toast` shows a short message over the application. The host draws it; one toast shows at a time and a new one replaces it. Pressing a toast dismisses it, and presses outside it reach the application.

```php
use Pam\Desktop\System\Toast;
use Pam\Desktop\System\ToastPosition;

Toast::show('Copied to the clipboard');
Toast::success('Saved', 'Your changes are safe.');
Toast::error('No connection', 'Trying again in 5 seconds.', ToastPosition::Bottom);
Toast::message('3 new messages', fitContent: true);
```

| Call | Result |
| --- | --- |
| `Toast::show($message, $long)` | A plain capsule near the bottom of the window. |
| `Toast::success`, `error`, `info($title, $message, $position)` | A card with a title, a message and an accent strip, at the top or the bottom. |
| `Toast::message($title, $message, $type, $position, $durationMs, …)` | The card with every option: duration (500 to 60,000 ms), offset, colors, sizes, corner radius, `fitContent`, an icon. |

**Failure:** an empty message or title throws `InvalidArgumentException` before the call. Toasts report nothing back.

## Alerts

`Pam\Desktop\System\Alert` shows a native message dialog.

```php
use Pam\Desktop\System\Alert;
use Pam\Desktop\System\AlertButton;

Alert::choose(
    'Save changes?',
    'Your edits will be lost if you do not save them.',
    [AlertButton::cancel('Cancel'), AlertButton::destructive('Discard'), AlertButton::make('Save')],
    function (int $index): void {
        $this->answer = ['Cancelled', 'Discarded', 'Saved'][$index] ?? 'Dismissed';
    },
);
```

| Call | Success | Failure |
| --- | --- | --- |
| `Alert::show($title, $message, $dismissed)` | `$dismissed()` | Thrown |
| `Alert::choose($title, $message, $buttons, $pressed, $failure)` | The index of the pressed button, or `Alert::DISMISSED` (`-1`) when the dialog closed another way | Failure closure |

`choose()` takes one to three buttons, at most one of them `AlertButton::cancel()`; anything else throws `InvalidArgumentException` before the call.

## Clipboard

`Pam\Desktop\System\Clipboard` is described in [Desktop shell](desktop-shell.md#clipboard). **Failure: quiet.** `setText` reports `false`, `getText` reports `null`, `hasText` reports `false`.

## Updates

Application updates are a host module as well. They have their own page: [Updates](updates.md).

## Capabilities that are not part of PAM Desktop

PAM Desktop shares its component syntax with PAM Native, the mobile sibling. Capabilities that only exist on phones are not included: location, contacts, SMS, sensors, biometrics, push notifications, the camera and media library, audio recording.

Their class names are still known, so that shared code fails with a clear message. Using one, for example `Pam\Desktop\System\Location`, throws a `Pam\Desktop\Plugin\PluginException`:

```text
Pam\Desktop\System\Location is not part of PAM Desktop: it is a mobile capability that PAM Desktop
does not provide, and nothing defines Pam\Desktop\Location\Location.
```

No package adds these capabilities to PAM Desktop. If your application defines the class the
message names (here `Pam\Desktop\Location\Location`), the old name becomes an alias of it.

A few calls of the shared API exist but have nothing to do on a desktop and answer with a fixed value: permission checks report "granted", and haptics and vibration succeed without effect.
