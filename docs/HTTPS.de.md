# HTTPS für das Dashboard

[English](HTTPS.md) | **Deutsch**

Das Dashboard läuft über reines HTTP auf Port 8363, ausgeliefert vom nginx im urfd-Container oder, ohne Docker, von der mitgelieferten nginx-Konfiguration. Für HTTPS kommt ein TLS-Proxy davor. Er hält das Zertifikat und reicht alles an `http://127.0.0.1:8363` weiter. Ohne HTTPS geht das Admin-Passwort unverschlüsselt übers Netz.

Der Proxy muss:

- `/ws` als WebSocket weiterreichen (Header `Upgrade` und `Connection`). Das Dashboard holt alle Daten von dort, und über HTTPS verbindet sich der Browser von selbst mit `wss://`;
- die Adresse des Browsers als `X-Real-IP` mitschicken, damit ein falsches Admin-Passwort nur die Anmeldungen dieses Browsers pausiert und nicht die aller anderen;
- `X-Forwarded-Proto` mitschicken, das braucht der Transcoder-Monitor unter `/tcd/`.

Nötig sind ein DNS-Name, der auf den Server zeigt (z. B. `urf123.example.com`), und offene Ports 80 und 443/tcp. Let's Encrypt prüft den Namen über Port 80.

## Caddy

Caddy holt und erneuert das Let's-Encrypt-Zertifikat selbst und reicht WebSockets und `X-Forwarded-Proto` ohne weitere Einstellungen durch. Die richtige Wahl, wenn auf den Ports 80 und 443 sonst nichts läuft.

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

## Danach

- `DashboardUrl` in `[Names]` der `urfd.ini` auf die neue Adresse setzen (`https://urf123.example.com`). Das XLX-Verzeichnis verlinkt darauf. Danach urfd neu starten.
- Prüfen: Das Dashboard öffnet sich über `https://` und zeigt Live-Daten. Lädt die Seite, bleibt aber leer, reicht der Proxy `/ws` nicht als WebSocket weiter.
- Sobald HTTPS läuft, kann Port 8363 in der Firewall nach außen zu. Der Proxy erreicht ihn über `127.0.0.1`.
