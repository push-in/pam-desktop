# PAM Desktop Realtime

`Pam\Desktop\Realtime`: private Laravel Reverb (Pusher protocol) channels over the host's native WebSocket. A `ReverbSubscription` authorizes the channel with your API's `/broadcasting/auth`, reconnects after a dropped connection, and lives as long as the component that owns it. It releases the socket and its timers while the app is in the background and opens a new one when it comes back.

It ships inside `pushinbr/pam-desktop`; `pushinbr/pam-desktop-realtime` in `composer.json` names it inside this repository and is not published on its own.

```php
use Pam\Desktop\Http\Http;
use Pam\Desktop\Realtime\ConnectionState;
use Pam\Desktop\Realtime\ReverbConfig;
use Pam\Desktop\Realtime\ReverbSubscription;

$api = Http::create('https://api.example.com/api')->withHeaders(['Authorization' => 'Bearer '.$token]);
$config = new ReverbConfig('https://api.example.com/api', 'wss://realtime.example.com', 'reverb-public-key');

ReverbSubscription::privateChannel(
    $config,
    $api,
    'store.8',                       // subscribes to private-store.8
    ['order.status.updated'],
    function (string $event, array $data): void {
        $this->status = $data['status'] ?? $this->status;
    },
    function (ConnectionState $state): void {
        $this->connection = $state;
    },
    owner: $this,
);
```

`ReverbConfig` accepts only `https://` for the API and `wss://` for the socket (plain `http://` and `ws://` only on loopback), without credentials in the URLs, and sends the authorization request to the API's origin, never to the socket host. Reconnection backs off from 1 to 30 seconds. A `403` from `/broadcasting/auth` leaves the subscription `Rejected`, without retrying the credential.
