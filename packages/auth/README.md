# PAM Desktop Auth

`Pam\Desktop\Auth`: OAuth 2.0 and OpenID Connect sign-in for desktop apps, the way RFC 8252 asks of native apps. The system browser opens the provider's page, the provider sends it back to the app's URL scheme, and `OAuthClient` exchanges the code with PKCE. Tokens are kept in the system keychain and refreshed before they expire.

It ships inside `pushinbr/pam-desktop`; there is no separate Composer package.

```php
use Pam\Desktop\Auth\OAuthClient;
use Pam\Desktop\Auth\Tokens;

$this->auth = new OAuthClient(
    authorizeUrl: 'https://accounts.example.com/oauth/authorize',
    tokenUrl: 'https://accounts.example.com/oauth/token',
    clientId: 'desktop-app',
    redirectUri: 'myapp://oauth/callback',
    scopes: ['openid', 'profile', 'email', 'offline_access'],
);

$this->auth->signIn(function (Tokens $tokens): void {
    $this->user = $tokens->claims()['name'] ?? null;
}, function (string $error): void {
    $this->error = $error;
});
```

The URL scheme, refresh, sign-out and the keychain entries: [docs/auth.md](../../docs/auth.md).
