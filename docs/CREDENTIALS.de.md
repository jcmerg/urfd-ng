# Zugangsdatenbank

[English](CREDENTIALS.md) | **Deutsch**

Die Anmeldungen seiner Server für Hotspots und Funkgeräte hat urfd in der `urfd.ini`: `[MMDVM]`
(DMR-ID = Passwort) und `[SVXServer]` (Rufzeichen = Passwort); ein Plugin kann eigene haben. Sie können
auch aus einer Datenbank kommen, damit ein anderes Programm sie verwaltet (eine Anmeldeseite, die
Mitgliederliste eines Vereins). SQLite, MySQL/MariaDB und PostgreSQL gehen. Oder ein eigenes Programm
antwortet bei jeder Anmeldung, siehe
[Ein Programm statt einer Datenbank](#ein-programm-statt-einer-datenbank).

Eine Anmeldung sagt, wer jemand ist. Was er dann darf, auf welchem Modul und bis wann, sagen die
[Zugangsregeln](ACCESS.de.md). Beide Tabellen können in derselben Datenbank liegen.

## Wie es funktioniert

- **Die urfd.ini zuerst.** Wer in der `urfd.ini` steht, meldet sich mit dem Passwort von dort an, auch wenn
  die Datenbank ihn ebenfalls hat. Nur wer dort nicht steht, wird in der Datenbank gesucht.
- **Zwischenspeicher.** Eine Anmeldung aus der Datenbank bleibt `CacheTTL` Sekunden im Speicher (Standard
  300), ein unbekannter Benutzer `NegativeTTL` Sekunden (Standard 60). Ein Hotspot, der es mit einer
  falschen ID immer wieder versucht, fragt die Datenbank also nicht jedes Mal. Höchstens `CacheSize`
  Anmeldungen (Standard 1000) bleiben, die am längsten unbenutzten gehen zuerst. Ein in der Datenbank
  geändertes Passwort gilt spätestens nach `CacheTTL` Sekunden, oder sofort nach dem Leeren (siehe unten).
- **Datenbank nicht erreichbar.** Eine Abfrage wartet höchstens `Timeout` Sekunden (Standard 3), doppelt so
  lange, wenn die Verbindung abgerissen war, weil sie dann einmal wiederholt wird. Nach einem Fehler lässt
  urfd die Datenbank 10 Sekunden in Ruhe. In dieser Zeit, und bis sie wieder antwortet, gelten Anmeldungen
  aus dem Zwischenspeicher weiter, auch abgelaufene; alle anderen aus der Datenbank werden abgelehnt.
  Benutzer in der `urfd.ini` sind nicht betroffen. urfd startet auch ohne die Datenbank und verbindet sich
  später.
- **Warten.** Die Abfrage läuft im Thread des Protokolls, über das die Anmeldung kam (MMDVM, SVXServer, ein
  Plugin), nicht in einem eigenen. Solange sie auf die Datenbank wartet, warten auch Audio und Keepalives
  dieses Protokolls. Mit erreichbarer Datenbank dauert das Millisekunden; ohne sie kann alle 10 Sekunden ein
  Verbindungsversuch das Protokoll bis zu `Timeout` Sekunden aufhalten. Bei einer Datenbank auf einem anderen
  Rechner `Timeout` klein halten (1 oder 2). Benutzer in der `urfd.ini` und zwischengespeicherte warten nie.
- **Untätige Verbindungen.** MySQL und PostgreSQL schließen untätige Verbindungen; eine Abfrage, die auf
  einer alten scheitert, wird einmal auf einer neuen wiederholt.
- **Admin-Seite.** Mit einer Datenbank legt die Admin-Seite neue Benutzer in der Datenbank an. Wer in der
  `urfd.ini` steht, bleibt dort (ein neues Passwort kommt in die `urfd.ini`). Entfernen löscht einen Benutzer
  aus beiden. Die Benutzerlisten zeigen beide, die API kennzeichnet jeden mit `"source": "ini"` oder `"db"`.
- **Passwörter im Klartext.** Die Protokolle melden sich mit Challenge und Response an (SHA-256 bei MMDVM,
  HMAC-SHA1 beim SVXServer), darum braucht urfd das Passwort selbst, wie in der `urfd.ini`. Ein Hash wie
  bcrypt geht nicht. Die Datenbank ebenso schützen wie die `urfd.ini`.

## Konfiguration

```ini
[Credentials]
Backend = sqlite           # ini (keine Datenbank, Standard), sqlite, mysql, postgresql oder api (ein Programm)
Path = /usr/local/etc/urfd/credentials.db   # sqlite, Standard: neben der urfd.ini
# Host = localhost         # mysql, postgresql
# Port = 3306              # Standard: 3306 (mysql), 5432 (postgresql)
# Database = urfd
# User = urfd
# Password = changeme
# Table = urfd_credentials # Buchstaben, Ziffern und '_'
# Timeout = 3              # Sekunden für die Verbindung und eine Abfrage (1 bis 30)
# CacheTTL = 300           # Sekunden, 0 = kein Zwischenspeicher
# NegativeTTL = 60         # Sekunden, 0 = unbekannte Benutzer werden nicht gemerkt
# CacheSize = 1000
# Service = gate           # bei api: der Dienst, der antwortet
```

Mit einer Datenbank oder einem Programm startet `[SVXServer]` auch ohne Benutzer in der `urfd.ini`. Änderungen an
`[Credentials]` brauchen einen Neustart; ein Neuladen (SIGHUP) leert den Zwischenspeicher.

Mit Docker ist `/usr/local/etc/urfd` das Konfigurationsverzeichnis (`/opt/urfd/config` auf dem Host), und
die SQLite-Datei liegt neben der `urfd.ini`, wenn `Path` nichts anderes sagt. Eine neue Datei legt urfd so
an, dass nur ihr Eigentümer sie lesen kann, denn sie enthält die Passwörter. Der Container benutzt das Netz
des Hosts, ein MySQL- oder PostgreSQL-Server auf demselben Rechner ist also `localhost` (bei PostgreSQL
`127.0.0.1` schreiben, damit TCP benutzt wird und nicht sein Socket, den der Container nicht hat).

## Ein Programm statt einer Datenbank

Mit `Backend = api` hat ein [Dienst](SERVICES.de.md) die Passwörter, zum Beispiel weil sie in einer
Mitgliederverwaltung stehen, die urfd nicht lesen soll:

```ini
[Service.gate]
Token = 0123456789abcdef0123456789abcdef
Allow = credentials

[Credentials]
Backend = api
Service = gate
```

urfd fragt, wenn sich jemand anmeldet, der nicht in der `urfd.ini` steht:

```json
{"type": "credential", "ref": 5, "service": "mmdvm", "user": "1234567"}
```

```json
{"type": "credential_result", "ref": 5, "found": true, "password": "changeme"}
{"type": "credential_result", "ref": 5, "found": false}
```

Eine der beiden Zeilen ist die Antwort. `service` und `user` bedeuten dasselbe wie die Spalten `service` und
`username` [der Tabelle](#die-tabelle), ebenso `password`: Klartext, und bei MMDVM heißt ein leeres: jedes
Passwort. Ein `callsign` kann dazu, für Plugins, die eines anzeigen. Zu einem SvxLink-Knoten (`svx`) kann
urfd zweimal fragen, nach dem Rufzeichen, wie der Knoten es sendet, und nach dem Grundrufzeichen. `gate.py`
in [docs/examples](examples/README.de.md) antwortet aus einer Datei.

- **Die erste Anmeldung braucht vielleicht einen zweiten Versuch.** urfd wartet nicht auf das Programm. Zu
  einem Hotspot wird gefragt, sobald seine Anmeldung beginnt; ist die Antwort rechtzeitig da, kommt er gleich
  hinein. Ein SvxLink-Knoten und der Benutzer eines Plugins werden beim ersten Mal immer abgelehnt. Der
  Knoten versucht es von selbst noch einmal, und dann ist die Antwort da.
- **Nichts hält auf.** Anders als bei einer Datenbank wartet kein Audio auf das Programm.
- **Zwischenspeicher.** Wie bei einer Datenbank, aber `CacheTTL` und `NegativeTTL` sind mindestens 60 Sekunden
  und `CacheSize` mindestens 100. Ein geändertes Passwort gilt nach `CacheTTL`, oder sofort nach dem Leeren.
- **Programm weg.** Anmeldungen im Zwischenspeicher gelten weiter, auch abgelaufene. Alle anderen werden
  abgelehnt, im Log steht `the program is not connected`. Den eigenen Hotspot in die `urfd.ini` schreiben.
- **Nur auf demselben Rechner.** Das Programm verbindet sich direkt mit Port 10102, nicht von einem anderen
  Rechner und nicht über einen Proxy.
- **Das Programm verwaltet die Benutzer.** Die Admin-Seite zeigt und ändert nur die in der `urfd.ini` und
  sagt, welcher Dienst die anderen hat.

## Bauen

Das Docker-Image (`docker/Dockerfile`) und `reflector/build.sh` installieren die drei Client-Bibliotheken. Für
einen eigenen Build hat `config/urfd.mk` einen Schalter je Datenbank:

```make
CRED_SQLITE = auto    # libsqlite3-dev
CRED_MYSQL = auto     # libmariadb-dev (oder libmysqlclient-dev)
CRED_PGSQL = auto     # libpq-dev
```

`auto` baut eine Datenbank ein, wenn `pkg-config` ihre Bibliothek findet, `true` verlangt sie, `false` lässt
sie weg. Ein urfd ohne die in `Backend` genannte Datenbank startet nicht und sagt es. Der Admin-Befehl
`credentials_status` nennt, was der laufende Build kann.

## Die Tabelle

urfd legt die Tabelle bei der ersten Verbindung an, wenn der Datenbankbenutzer das darf
(`CREATE TABLE IF NOT EXISTS`). Sonst selbst anlegen:

```sql
-- MySQL / MariaDB
CREATE TABLE urfd_credentials (
  service  VARCHAR(16)  NOT NULL,   -- 'mmdvm', 'svx' oder der eines Plugins
  username VARCHAR(64)  NOT NULL,
  password VARCHAR(128) NOT NULL,
  callsign VARCHAR(16)  NULL,
  enabled  SMALLINT     NOT NULL DEFAULT 1,
  PRIMARY KEY (service, username)
) DEFAULT CHARSET = utf8mb4;

-- PostgreSQL: dasselbe ohne "DEFAULT CHARSET = utf8mb4"
-- SQLite: TEXT für die Zeichenketten, INTEGER für enabled
```

| Spalte | Bedeutung |
|---|---|
| `service` | `mmdvm`, `svx` oder der Dienstname eines Plugins (Kleinbuchstaben und Ziffern) |
| `username` | MMDVM: die 7-stellige DMR-ID (sie gilt auch für die 9-stelligen Hotspot-IDs, wie in der `urfd.ini`; ein Rufzeichen geht hier nicht). SVXServer: das Rufzeichen, wie der Knoten es sendet, oder sein Grundrufzeichen (`N0CALL-HS`, dann `N0CALL`). Ein Plugin: was es vorgibt |
| `password` | Klartext. MMDVM: leer = jedes Passwort, wie in der `urfd.ini`. SVXServer: leer = die Anmeldung wird abgelehnt |
| `callsign` | für Plugins, die zu einer Anmeldung ein Rufzeichen anzeigen; sonst NULL |
| `enabled` | `0` lehnt die Anmeldung ab und nimmt den Benutzer aus den Listen |

urfd liest, ergänzt, ändert und löscht nur Zeilen seiner eigenen Tabelle. Der Datenbankbenutzer braucht darauf
`SELECT`, `INSERT`, `UPDATE` und `DELETE` (`CREATE` einmal, wenn urfd sie anlegen soll). Nur lesen genügt, wenn
die Admin-Seite keine Benutzer verwaltet.

Beispielzeilen:

```sql
INSERT INTO urfd_credentials (service, username, password) VALUES ('mmdvm', '1234567', 'changeme');
INSERT INTO urfd_credentials (service, username, password) VALUES ('svx', 'N0CALL', 'changeme');
```

## Admin-Befehle

```json
{"cmd": "credentials_status", "token": "..."}
{"cmd": "credentials_flush", "token": "..."}
{"cmd": "credentials_flush", "token": "...", "service": "mmdvm", "user": "1234567"}
```

Die Admin-Seite des Dashboards zeigt den Zustand in der Karte „Credential database“ mit dem Knopf „Flush
cache“.

`credentials_status` nennt das Backend, ob es verbunden ist, die Zahl der zwischengespeicherten Anmeldungen,
Treffer und Fehlgriffe des Zwischenspeichers, Fehler und die eingebauten Datenbanken; mit `Backend = api` auch
den `service`. `credentials_flush` vergisst alle zwischengespeicherten Anmeldungen, oder eine mit `service` und
`user`, damit eine Änderung schon bei der nächsten Anmeldung gilt.
