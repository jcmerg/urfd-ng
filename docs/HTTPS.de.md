# HTTPS für das Dashboard

[English](HTTPS.md) | **Deutsch**

Das Dashboard läuft über reines HTTP auf Port 8363, ausgeliefert vom nginx im urfd-Container oder, ohne Docker, von der mitgelieferten nginx-Konfiguration. Für HTTPS kommt ein TLS-Proxy davor. Er hält das Zertifikat und reicht alles an `http://127.0.0.1:8363` weiter. Ohne HTTPS geht das Admin-Passwort unverschlüsselt übers Netz.

Der Proxy muss:

- `/ws` als WebSocket weiterreichen (Header `Upgrade` und `Connection`). Das Dashboard holt alle Daten von dort, und über HTTPS verbindet sich der Browser von selbst mit `wss://`;
- die Adresse des Browsers als `X-Real-IP` mitschicken, damit ein falsches Admin-Passwort nur die Anmeldungen dieses Browsers pausiert und nicht die aller anderen;
- `X-Forwarded-Proto` mitschicken, das braucht der Transcoder-Monitor unter `/tcd/`.

Nötig sind ein DNS-Name, der auf den Server zeigt (z. B. `urf123.example.com`), und offene Ports 80 und 443/tcp. Let's Encrypt prüft den Namen über Port 80.

## Mit setup.sh

`setup.sh` richtet das selbst ein, wenn du als Dashboard-Adresse einen Hostnamen angibst (`urf123.example.com`, keine IP-Adresse) und die Ports 80 und 443 auf dem Rechner frei sind. Es fragt, ob das Dashboard über HTTPS laufen soll, und startet bei Ja Caddy in Docker neben urfd (Container `urfd-caddy`), schreibt dessen Konfiguration nach `$URFD_DATA/caddy/Caddyfile` und setzt `DashboardUrl` auf `https://`. Die Zertifikate bleiben in `$URFD_DATA/caddy/data`, und `setup.sh update` hält auch Caddy aktuell. Kommt das Zertifikat nicht sofort, versucht Caddy es weiter (`docker logs urfd-caddy`). Sobald es läuft, kann Port 8363 nach außen zu.

Belegt schon nginx, Apache oder ein anderer Webserver Port 80 oder 443, richtest du es von Hand ein wie unten.

## Caddy

Caddy holt und erneuert das Let's-Encrypt-Zertifikat selbst und reicht WebSockets und `X-Forwarded-Proto` ohne weitere Einstellungen durch. Die richtige Wahl, wenn auf den Ports 80 und 443 sonst nichts läuft. Hier kommt es aus der Distribution; `setup.sh` (oben) nimmt stattdessen das Docker-Image.

```sh
sudo apt install caddy
```

Die ganze `/etc/caddy/Caddyfile`:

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

## nginx mit certbot

Läuft auf dem Rechner schon ein nginx (für andere Seiten oder für das Dashboard ohne Docker), bekommt der Reflektor dort eine eigene Seite, z. B. `/etc/nginx/sites-available/urf123`:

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

Dann einschalten und certbot das Zertifikat, Port 443 und die Umleitung von HTTP auf HTTPS ergänzen lassen:

```sh
sudo ln -s /etc/nginx/sites-available/urf123 /etc/nginx/sites-enabled/
sudo nginx -t && sudo systemctl reload nginx
sudo apt install certbot python3-certbot-nginx
sudo certbot --nginx -d urf123.example.com
```

certbot erneuert das Zertifikat selbst.

## Ein Proxy in einem Docker-Netz

Der nginx im urfd-Container übernimmt `X-Real-IP` nur von einem Proxy auf Loopback (`127.0.0.1`, `::1`). Ein Proxy in einem eigenen Docker-Netz (haproxy, Traefik, nginx Proxy Manager ...) kommt an Port 8363 dagegen mit der Adresse dieses Netzes an, dann haben alle Browser diese eine Adresse. Die Adresse oder das Netz des Proxys gehört dann kommagetrennt in `URFD_TRUSTED_PROXIES`, in der Umgebung von `docker/build.sh` (jedes Mal: es legt den Container neu an):

```sh
URFD_TRUSTED_PROXIES=172.25.0.0/16 docker/build.sh
```

Nur das eigene Netz des Proxys eintragen: Wer Port 8363 von einer vertrauten Adresse aus erreicht, kann als `X-Real-IP` jede Adresse angeben.

## Danach

- `DashboardUrl` in `[Names]` der `urfd.ini` auf die neue Adresse setzen (`https://urf123.example.com`). Das XLX-Verzeichnis verlinkt darauf. Danach urfd neu starten.
- Prüfen: Das Dashboard öffnet sich über `https://` und zeigt Live-Daten. Lädt die Seite, bleibt aber leer, reicht der Proxy `/ws` nicht als WebSocket weiter.
- Sobald HTTPS läuft, kann Port 8363 in der Firewall nach außen zu. Der Proxy erreicht ihn über `127.0.0.1`.
