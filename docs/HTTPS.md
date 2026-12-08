# HTTPS for the dashboard

**English** | [Deutsch](HTTPS.de.md)

The dashboard is served over plain HTTP on port 8363, by the nginx in the urfd container or, without Docker, by the shipped nginx configuration. For HTTPS, put a TLS proxy in front of it. The proxy holds the certificate and passes everything on to `http://127.0.0.1:8363`. Without HTTPS the admin password crosses the network unencrypted.

The proxy has to:

- pass `/ws` on as a WebSocket (`Upgrade` and `Connection` headers). The dashboard gets all its data from there, and over HTTPS the browser connects with `wss://` by itself;
- send the browser's address as `X-Real-IP`, so a wrong admin password pauses only that browser's logins and not everyone's;
- send `X-Forwarded-Proto`, which the transcoder monitor at `/tcd/` needs.

You need a DNS name that points at the server (e.g. `urf123.example.com`) and ports 80 and 443/tcp open. Let's Encrypt checks the name over port 80.

## With setup.sh

`setup.sh` sets this up by itself when you enter a host name as the dashboard address (`urf123.example.com`, not an IP address) and ports 80 and 443 are free on the machine. It asks whether to serve the dashboard over HTTPS, and on yes it runs Caddy in Docker next to urfd (container `urfd-caddy`), writes its configuration to `$URFD_DATA/caddy/Caddyfile` and sets `DashboardUrl` to `https://`. The certificates stay in `$URFD_DATA/caddy/data`, and `setup.sh update` keeps Caddy up to date too. If the certificate does not come at once, Caddy keeps trying (`docker logs urfd-caddy`). Once it works, you can close port 8363 to the outside.

When nginx, Apache or another web server already holds port 80 or 443, set it up by hand as below.

## Caddy

Caddy gets and renews the Let's Encrypt certificate by itself and passes WebSockets and `X-Forwarded-Proto` through without extra settings. Use it when nothing else runs on ports 80 and 443. This installs it from the distribution; `setup.sh` (above) uses the Docker image instead.

```sh
sudo apt install caddy
```

All of `/etc/caddy/Caddyfile`:

```
urf123.example.com {
    reverse_proxy 127.0.0.1:8363 {
        header_up X-Real-IP {remote_host}
    }
}
```

```sh
sudo systemctl reload caddy
```

## nginx with certbot

When nginx already runs on the machine (for other sites, or for the dashboard without Docker), add a site for the reflector there, e.g. `/etc/nginx/sites-available/urf123`:

```nginx
map $http_upgrade $connection_upgrade {
    default upgrade;
    ''      close;
}

server {
    listen 80;
    server_name urf123.example.com;

    location / {
        proxy_pass http://127.0.0.1:8363;
        proxy_http_version 1.1;
        proxy_set_header Host $host;
        proxy_set_header Upgrade $http_upgrade;
        proxy_set_header Connection $connection_upgrade;
        proxy_set_header X-Real-IP $remote_addr;
        proxy_set_header X-Forwarded-Proto $scheme;
        proxy_read_timeout 120s;
    }
}
```

Then enable it and let certbot add the certificate, port 443 and the redirect from HTTP to HTTPS:

```sh
sudo ln -s /etc/nginx/sites-available/urf123 /etc/nginx/sites-enabled/
sudo nginx -t && sudo systemctl reload nginx
sudo apt install certbot python3-certbot-nginx
sudo certbot --nginx -d urf123.example.com
```

certbot renews the certificate by itself.

## A proxy in a Docker network

The nginx in the urfd container takes `X-Real-IP` only from a proxy on loopback (`127.0.0.1`, `::1`). A proxy that runs in a Docker network of its own (haproxy, Traefik, nginx Proxy Manager ...) reaches port 8363 from that network's address instead, so every browser shows up with that one address. Name the proxy's address or network in `URFD_TRUSTED_PROXIES`, comma separated, in the environment of `docker/build.sh` (each time: it creates the container anew):

```sh
URFD_TRUSTED_PROXIES=172.25.0.0/16 docker/build.sh
```

Only name the proxy's own network: whatever can reach port 8363 from a trusted address can give any address as `X-Real-IP`.

## Afterwards

- Set `DashboardUrl` in `[Names]` of `urfd.ini` to the new address (`https://urf123.example.com`). The XLX directory links to it. Then restart urfd.
- Check it: the dashboard opens over `https://` and shows live data. If the page loads but stays empty, `/ws` is not passed on as a WebSocket.
- Once HTTPS works, you can close port 8363 to the outside in the firewall. The proxy reaches it over `127.0.0.1`.
