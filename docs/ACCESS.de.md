# Zugang: wer hören und sprechen darf

[English](ACCESS.md) | **Deutsch**

Ohne einen Abschnitt `[Access]` darf jeder hören und sprechen, soweit
[White- und Blacklist](CONFIGURATION.de.md#white--und-blacklist) und
[`Protocols<M>`](CONFIGURATION.de.md#modulzugang-je-protokoll) es zulassen. Mit ihm entscheiden Regeln,
für eine Person, eine Betriebsart, ein Modul und eine Zeit. Sie stehen in der `urfd.ini` oder in einer
Datenbank, oder ein Programm entscheidet.

- [Regeln in der urfd.ini](#regeln-in-der-urfdini), [welche Regel gilt](#welche-regel-gilt), [was ein Nein bewirkt](#was-ein-nein-bewirkt)
- [Regeln aus einer Datenbank](#regeln-aus-einer-datenbank)
- [Ein Programm entscheidet](#ein-programm-entscheidet)
- [Nur mit Login](#nur-mit-login), auch für D-Star, YSF und M17
- [Was es kann und was nicht](#was-es-kann-und-was-nicht), [Log und Admin-Seite](#log-und-admin-seite), [alle Einstellungen](#alle-einstellungen)

## Regeln in der urfd.ini

Ein Modul S für eine geschlossene Gruppe, der Rest offen:

```ini
[Access]
Default = allow
Rule1 = *; modules=S; listen=no
Rule2 = N0CALL; modules=S
Rule3 = 1234567; modules=S; until=2030-01-10T18:00
```

Auf A dürfen alle hören, aber nur zwei sprechen:

```ini
[Access]
Rule1 = *; modules=A; talk=no
Rule2 = N0CALL; modules=A
Rule3 = 1234567; modules=A
```

Niemand kommt herein außer den Genannten:

```ini
[Access]
Default = deny
Rule1 = N0CALL
Rule2 = 1234567
Rule3 = 12345*; mode=MMDVM; modules=ABC-; talk=no
```

Eine Regel sagt zuerst, für wen sie ist, dann, was gilt, mit `;` dazwischen:

| Teil | Fehlt er | Bedeutung |
|---|---|---|
| wer | Pflicht | eine DMR-ID, ein Rufzeichen ohne Zusatz, ein Anfang mit `*` (`N0*`, `12345*`), `*` für alle oder [`link`](#verbindungen-zu-anderen-netzen) |
| `ip=` | alle | die Adresse der Verbindung: eine (`192.0.2.7`, `2001:db8::7`) oder ein Netz (`192.0.2.0/24`, `2001:db8:1:2::/64`) |
| `mode=` | alle | ein Protokoll oder mehrere, wie `DCS,DExtra,DPlus`, mit den Namen aus [Protokolle sperren](CONFIGURATION.de.md#protokolle-sperren) (`MMDVM`, `M17`, `SVX`, `DCS` ...) |
| `modules=` | alle | Modulbuchstaben; `-` steht für private Rufe und Texte |
| `listen=` | `yes` | hören: `yes`, `no`, [`ask`](#ein-programm-entscheidet) oder [`login`](#nur-mit-login) |
| `talk=` | `yes` | sprechen, ebenso, oder `login`; bei `listen=no` ist es auch `no`, bei `listen=login` auch `login` |
| `from=`, `until=` | immer | UTC, `2030-01-10` oder `2030-01-10T18:00`; ab `until` gilt die Regel nicht mehr |

`Default` gilt, wenn keine Regel passt: `allow` (alles), `listen` (nur hören) oder `deny` (nichts).

**`Default = deny` und `listen` halten auch private Rufe und Texte auf,** an andere Stationen, an
[Dienste](SERVICES.de.md) und an die Nummern von `[APRS]`. Wer sie benutzen soll, braucht eine Regel, die
`-` einschließt: eine ohne `modules=` oder eine damit, wie `modules=ABC-`.

**Ein Modul nur für einige Protokolle** schließt man besser mit
[`Protocols<M>`](CONFIGURATION.de.md#modulzugang-je-protokoll): Dann öffnet es keine Regel für ein Rufzeichen, und
es gilt auch für Verbindungen zu anderen Netzen. Die Regeln kommen erst danach.

## Verbindungen zu anderen Netzen

Die Verbindungen von urfd zu anderen Reflektoren und Netzen sind keine Station. Für sie gilt nur eine Regel
für `link`; ohne eine dürfen sie alles, auch bei `Default = deny`:

```ini
[Access]
Rule1 = link; mode=MMDVMClient; modules=A; talk=no
Rule2 = link; modules=P; listen=no
```

Die MMDVMClient-Verbindungen bekommen, was auf A läuft, und bringen nichts herein. Von P bekommt keine
Verbindung etwas, und keine bringt dort etwas herein.

- `listen` ist, was zur Verbindung hinausgeht, `talk`, was von ihr hereinkommt. `listen=no` schließt beides.
- Verbindungen sind: `MMDVMClient`, `OpenBridge`, `DCSClient`, `DExtraClient`, `DPlusClient`, `YSFClient`,
  `SvxReflector`, `USRP`, `URF`, `XLXPeer` und die mit `M17` oder `DCS` gekoppelten Reflektoren.
- `mode=`, `modules=` mit `-` für private Rufe und Texte, `from=` und `until=` gelten wie oben; `ip=`, `ask` und
  `login` gehen nicht. Eine einzelne von mehreren MMDVMClient-Verbindungen lässt sich nicht nennen.
- Die Verbindung bleibt bestehen, sie überträgt dort nur nichts. Was zu ihr hinausgeht, ändert sich mit dem
  nächsten Durchgang.

## Welche Regel gilt

Es gilt immer nur eine Regel, die genaueste. Die Reihenfolge der Zeilen ist sonst egal.

1. **Wer**: zuerst eine Regel für die DMR-ID selbst oder für das Rufzeichen, dann eine für eine andere ID
   desselben Rufzeichens, dann der längste Anfang (`1234*` vor `12*`), dann `*`.
2. Unter diesen eine Regel mit `ip=` vor einer ohne, das kleinere Netz zuerst.
3. Dann eine mit `mode=` vor einer ohne.
4. Dann eine mit `modules=` vor einer ohne.
5. Ist es dann noch gleich: eine in der `urfd.ini` vor einer in der Datenbank, dann die frühere.

Eine Regel, deren Zeit noch nicht begonnen hat oder vorbei ist, zählt nicht mit.

```ini
[Access]
Rule1 = N0CALL; talk=no
Rule2 = N0CALL; mode=M17; modules=ST; talk=yes; until=2030-01-10T18:00
```

N0CALL darf bis dahin mit M17 auf S und T sprechen und sonst nirgends.

**Eine Person mit mehreren IDs.** Viele haben zwei oder drei DMR-IDs zu einem Rufzeichen. Eine Regel für
eine davon gilt auch für die anderen, und für die Person mit M17 oder D-Star, wo es keine IDs gibt: urfd
sucht das Rufzeichen in der ID-Datenbank. Eine Regel für das Rufzeichen oder die benutzte ID geht vor. So
lässt sich jemand zulassen und eine seiner IDs trotzdem ablehnen:

```ini
[Access]
Default = deny
Rule1 = 1234568; talk=no
Rule2 = N0CALL
```

Zur ID 1234568 passen beide Regeln gleich genau, darum gilt die frühere. Die Ausnahme gehört also nach
vorn, oder sie wird mit `mode=` oder `modules=` genauer.

In einer anderen Betriebsart als DMR wirkt eine Regel für eine ID nur, wenn die Station in der
ID-Datenbank steht.

## Was ein Nein bewirkt

- Nach dem **Hören** wird für den Client gefragt, der sich verbindet: die Anmeldung des Hotspots, das
  Rufzeichen des M17- oder D-Star-Clients. Nach dem **Sprechen** wird für die Station gefragt, die sendet;
  auch ihr Hotspot muss hören dürfen.
- M17-, DCS-, DExtra- und DMR+-Clients werden abgewiesen oder getrennt. Ein DMR-Hotspot bleibt angemeldet und
  bekommt nur dieses Modul nicht. YSF-, NXDN-, P25- und SvxLink-Clients bleiben verbunden und hören
  nichts. Eine DPlus-Anmeldung nennt kein Modul: Sie wird abgewiesen, wenn der Client auf keinem hören
  darf, sonst bekommt er die, auf denen er es darf.
- Ein nicht erlaubter Durchgang wird verworfen, niemand hört ihn.
- Eine geänderte Regel gilt innerhalb einer Sekunde, auch für den, der schon verbunden ist oder spricht.
- Whitelist, Blacklist, Passwörter und `Protocols<M>` kommen zuerst. Was sie ablehnen, kann keine Regel
  erlauben.
- **Wer über eine Verbindung** zu einem anderen Reflektor oder Netz kommt, wurde am anderen Ende
  hereingelassen: Keine Regel für ein Rufzeichen gilt, nur eine für [`link`](#verbindungen-zu-anderen-netzen).
  Bei den Durchsagen eines Dienstes wird nicht gefragt.

## Nur mit Login

DCS, DExtra, DPlus, G3, YSF, NXDN, P25 und M17 schicken ein Rufzeichen und kein Passwort. Mit `login` in einer Regel
holt sich urfd den Nachweis neben dem Protokoll, am Hotspot ändert sich nichts:

```ini
[Access]
Rule1 = *; modules=S; talk=login
Rule2 = N0CALL; modules=S
```

| Regel | Ohne Login |
|---|---|
| `*; modules=S; talk=login` | hört S, kann dort nicht sprechen |
| `*; modules=S; listen=login` | hört S nicht und kann dort nicht sprechen |
| `*; listen=login` | dasselbe auf allen Modulen, dazu keine eigenen privaten Rufe und Texte |

N0CALL ist hier eine Ausnahme und braucht keinen Login. Eine Verbindung ohne Login bleibt bestehen, mit
`listen=login` ist sie stumm und im Dashboard steht „login needed“. Sobald der Login da ist, hört und sendet sie, ohne neu zu verbinden.

Als angemeldet gilt eine Verbindung, wenn eines davon zutrifft:

- **Sie hat selbst ein Passwort**: ein MMDVM-Hotspot, ein SvxLink-Knoten, das Funkgerät eines Plugins mit
  einem Konto.
- **Dasselbe Rufzeichen hat einen solchen Login vom selben Internetanschluss.** Ein Hotspot, der auch mit
  DMR verbunden ist, braucht nichts weiter. Das gilt noch 10 Minuten, nachdem dieser Login weg ist, damit
  ein neuer Verbindungsaufbau nicht stört.
- **Sie wurde auf der Login-Seite erlaubt.** Sobald eine Regel `login` verlangt, hat das
  Dashboard eine Seite „Hotspot
  login“. Dort meldet man sich mit DMR-ID und Passwort aus `[MMDVM]` oder der
  [Zugangsdatenbank](CREDENTIALS.de.md) an, sieht die Verbindungen des eigenen Rufzeichens und wählt die
  eigene aus. Der Browser darf an einem anderen Anschluss sein. Es gilt `LoginDays` Tage oder bis sich die
  Adresse der Verbindung ändert und lässt sich dort zurücknehmen. Angemeldet bleibt man bis eine Stunde nach dem
  letzten Klick oder bis „Sign out“.

Gut zu wissen:

- **Ein leeres Passwort zählt nicht**, ebenso wenig ein Login mit `RequireAuth = false`: Da wurde nichts geprüft.
- **Die Seite braucht HTTPS** ([HTTPS.de.md](HTTPS.de.md)); über einfaches HTTP nimmt sie kein Passwort an.
- **Derselbe Anschluss** heißt: dieselbe Adresse, und bei IPv6, wo jedes Gerät eine eigene hat, dasselbe
  /64-Netz. `LoginNet` sagt vollständig, was neben derselben Adresse zählt: `ipv6/64`, der Standard, ist jedes
  IPv6-Netz dieser Größe; `192.168.1.0/24` ist dieses eine Netz, für Hotspots im eigenen Netz des Betreibers;
  `none` ist nichts. `LoginNet = 192.168.1.0/24, ipv6/64` ist beides, ohne `ipv6/64` wird IPv6 nicht mehr nach
  Netzen verglichen. Was auf der Seite für ein herausgenommenes Netz erlaubt war, muss neu erlaubt werden.
- **Das Rufzeichen muss auch passen**: Hinter einer Adresse eines Mobilfunknetzes können viele sein.
- **Nachgewiesen ist der Hotspot, nicht wer spricht.** Wer über einen angemeldeten Hotspot spricht, kann jedes
  Rufzeichen einstellen, wie bei DMR.
- **Eine Ausnahme** wie die für N0CALL gilt für das Rufzeichen, das spricht, und das kann jeder einstellen.
  Also sparsam damit umgehen.
- **Eine Ausnahme mit Adresse** ist sicherer, für Repeater und Gateways mit fester Adresse:
  `Rule3 = *; ip=192.0.2.7; modules=S`. Eine Regel mit einem Rufzeichen geht ihr vor.
- **Ein Repeater des Repeater-Plugins** hat kein eigenes Passwort. Dafür die Betriebsart ausnehmen, zum
  Beispiel `Rule3 = *; mode=IPSC; modules=S`.
- **Eine Erlaubnis entziehen**: Eine auf der Seite erlaubte Verbindung bleibt es bis zum Ablauf, auch wenn das
  Passwort gelöscht wird. Eine Regel `N0CALL; talk=no` beendet sie sofort.
- **Gespeichert** werden Rufzeichen, Adresse und Ende jeder auf der Seite erlaubten Verbindung, in `logins.dat`
  neben der `urfd.ini`, bis sie abgelaufen ist. Einen Verlauf gibt es nicht.

## Regeln aus einer Datenbank

Eine Webseite oder eine Mitgliederliste kann die Regeln in eine Tabelle schreiben. SQLite, MySQL/MariaDB
und PostgreSQL gehen, wie bei der [Zugangsdatenbank](CREDENTIALS.de.md):

```ini
[Access]
Default = listen
Rule1 = N0CALL
Backend = sqlite
Path = /usr/local/etc/urfd/credentials.db
```

Die Regeln in der `urfd.ini` gelten weiter. Fehlen `Path`, `Host`, `Port`, `Database`, `User`, `Password`
oder `Timeout`, kommen sie aus `[Credentials]`. So kann eine Datenbank beide Tabellen haben:
`urfd_credentials` mit denen, die sich anmelden können, `urfd_access` mit dem, was sie dürfen.

urfd liest die Tabelle alle `Refresh` Sekunden (Standard 60), bei einem Neuladen sofort. Es legt sie an,
wenn der Datenbankbenutzer das darf. Sonst selbst anlegen; zum Lesen genügt `SELECT`:

```sql
-- SQLite
CREATE TABLE urfd_access (
  id          INTEGER PRIMARY KEY,
  who         TEXT    NOT NULL,
  mode        TEXT    NOT NULL DEFAULT '*',
  modules     TEXT    NOT NULL DEFAULT '*',
  listen      TEXT    NOT NULL DEFAULT 'yes',
  talk        TEXT    NOT NULL DEFAULT 'yes',
  valid_from  TEXT,
  valid_until TEXT,
  ip          TEXT,
  enabled     INTEGER NOT NULL DEFAULT 1
);
```

```sql
-- MySQL / MariaDB
CREATE TABLE urfd_access (
  id          INT         NOT NULL AUTO_INCREMENT PRIMARY KEY,
  who         VARCHAR(16) NOT NULL,
  mode        VARCHAR(255) NOT NULL DEFAULT '*',
  modules     VARCHAR(32) NOT NULL DEFAULT '*',
  listen      VARCHAR(8)  NOT NULL DEFAULT 'yes',
  talk        VARCHAR(8)  NOT NULL DEFAULT 'yes',
  valid_from  VARCHAR(32) NULL,
  valid_until VARCHAR(32) NULL,
  ip          VARCHAR(64) NULL,
  enabled     SMALLINT    NOT NULL DEFAULT 1
) DEFAULT CHARSET = utf8mb4;

-- PostgreSQL: dasselbe ohne "DEFAULT CHARSET = utf8mb4", und
--   id INTEGER GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY
```

Die Spalten bedeuten dasselbe wie die Teile einer Regel; `*` steht für alle, und eine Zeile mit `enabled` 0
zählt nicht. Die zwei Regeln von oben als Zeilen:

```sql
INSERT INTO urfd_access (who, talk) VALUES ('N0CALL', 'no');
INSERT INTO urfd_access (who, mode, modules, valid_until) VALUES ('N0CALL', 'M17', 'ST', '2030-01-10T18:00');
```

- **Eine Tabelle von vor 4.50.10** hat 32 Zeichen für `mode`. Für eine längere Liste die Spalte verbreitern, in
  MySQL mit `ALTER TABLE urfd_access MODIFY mode VARCHAR(255) NOT NULL DEFAULT '*';`, in PostgreSQL mit
  `ALTER TABLE urfd_access ALTER COLUMN mode TYPE VARCHAR(255);`.
- **Eine Tabelle ohne die Spalte `ip`** geht, ihre Zeilen gelten dann für jede Adresse. Wer sie nutzen will,
  ergänzt sie: `ALTER TABLE urfd_access ADD COLUMN ip VARCHAR(64);`. urfd liest sie beim nächsten Mal mit.
- **Eine Zeile mit einem Fehler** bleibt weg, die anderen gelten. Das Log nennt einmal ihre `id`, die
  Admin-Seite zeigt, wie viele es sind und warum.
- **Höchstens 10.000 Zeilen** zählen, die ersten nach `id`.
- **Datenbank nicht erreichbar**: Die zuletzt gelesenen Regeln bleiben. Gleich nach einem Start gibt es noch
  keine, dann gelten nur die in der `urfd.ini` und `Default`. Der eigenen Station dort eine Regel geben.

## Ein Programm entscheidet

Ein [Dienst](SERVICES.de.md) mit `Allow = access` kann im laufenden Betrieb entscheiden, zum Beispiel indem
er den Betreiber mit einem Text auf dessen Funkgerät fragt. Das macht `gate.py` in
[docs/examples](examples/README.de.md).

```ini
[Private]
Enable = true

[Service.gate]
Token = 0123456789abcdef0123456789abcdef
Allow = access,text
Numbers = 9990101

[Access]
Backend = api
Service = gate
Rule1 = N0CALL
```

Mit `Backend = api` wird das Programm nach allem gefragt, was keine Regel in der `urfd.ini` regelt.
`Default` zählt dann nicht. **Der eigenen Station eine Regel geben:** Nach einem Neustart von urfd ohne das
Programm kommt sonst niemand herein.

Soll es nur in manchen Fällen gefragt werden, bleibt `Backend`, wie es ist, und die Regel sagt `ask`:

```ini
[Access]
Service = gate
Rule1 = *; modules=S; talk=ask
Rule2 = N0CALL
```

### Frage und Antwort

```json
{"type": "access", "ref": 81, "ask": "talk", "module": "S",
 "from": {"id": 1234567, "call": "N0CALL", "mode": "MMDVM", "via": "hotspot", "auth": "login"}}
```

```json
{"type": "access_result", "ref": 81, "decision": "allow", "ttl": 86400}
```

| Feld | Bedeutung |
|---|---|
| `ask` | `listen` (hören) oder `talk` (sprechen) |
| `module` | das Modul, `-` für private Rufe und Texte |
| `from` | die Station wie bei einem [Text](SERVICES.de.md#texte); `mode` ist das Protokoll wie in einer Regel |
| `decision` | `allow`, `deny` oder `wait`, wenn erst ein Mensch entscheiden muss |
| `ttl` | wie viele Sekunden die Antwort gilt, 10 bis 86400 (Standard) |

**Eine Antwort gilt** für diese Station in dieser Betriebsart, auf diesem Modul, für diese Frage und mit
diesem `auth`. Ein Ja für jemanden mit Passwort lässt also niemanden herein, der nur dieselbe ID benutzt.
Was `auth` bedeutet, steht unter
[Was eine Identität wert ist](SERVICES.de.md#wer-ist-das-was-eine-identität-wert-ist).

**Bis eine Antwort kommt,** wird niemand neu hereingelassen, und ein Durchgang wird bis zu seinem Ende
verworfen, nicht mittendrin aufgenommen. Wer schon verbunden ist oder spricht, macht für die Dauer von
`AskTimeout` weiter.

| | Wer zum ersten Mal kommt | Wer verbunden ist oder spricht |
|---|---|---|
| noch keine Antwort | bleibt draußen | macht weiter |
| `wait` | bleibt draußen | wird beendet, bis entschieden ist |
| nichts innerhalb von `AskTimeout` (1000 ms), oder kein Programm | `OnTimeout` | `OnTimeout` |

Nach `wait` bleibt die Frage 10 Minuten offen, sonst 60 Sekunden. Danach wird wieder gefragt, wenn die
Station das nächste Mal kommt.

**`OnTimeout`**: `last` (Standard) nimmt die letzte Antwort, auch eine abgelaufene, und ohne eine `deny`;
`deny` und `allow` sagen es für alle.

**`revoke`** nimmt Antworten zurück, mit `who` wie in einer Regel und ohne `module` für alle Module:

```json
{"type": "revoke", "who": "N0CALL", "module": "S"}
```

**Eine lange `ttl` mit `revoke` ist besser als eine kurze.** Läuft eine Antwort ab, wird neu gefragt, und
was die Station bis zur Antwort sagt, kann verloren gehen. Die Antwort also einen Tag gelten lassen und
zurücknehmen, wenn sich etwas ändert.

Antworten stehen nur im Speicher, nie auf der Platte. Sie überdauern eine getrennte Verbindung zum
Programm, aber keinen Neustart von urfd.

## Was es kann und was nicht

**In einem Funkgerät lässt sich jede DMR-ID einstellen,** und D-Star, YSF und M17 haben kein Passwort. `login`
verlangt einen [Login daneben](#nur-mit-login). Eine
Regel hält Ordnung unter Leuten, die es gut meinen. Bei DMR und SvxLink macht ein eigenes Passwort für
jeden Hotspot und Knoten sie stärker ([Zugangsdaten](CREDENTIALS.de.md)). Für ein Modul, das wirklich
geschlossen sein soll, eine Regel mit `Protocols<M>` und Passwörtern verbinden.

Regeln sagen, was jemand darf, nicht, was jemand getan hat. urfd führt keine Liste, wer abgewiesen oder
hereingelassen wurde, von den Zeilen im Log abgesehen.

## Log und Admin-Seite

```
Access: 2 rules from urfd.ini, Default = deny
Access: N0CALL @ 192.0.2.7 may not listen on module S using protocol M17
Access: N0CALL may not talk on module S, rejecting stream from N0CALL
```

Eine abgewiesene Verbindung bekommt höchstens einmal in der Stunde je Adresse und Modul eine Zeile, ein Ja
keine.

Die Admin-Seite hat den Bereich „Access rules“, solange es `[Access]` gibt: woher die Regeln kommen, ob die
Datenbank oder das Programm verbunden ist, wie viele Regeln es sind, wann sie gelesen wurden und welche
Zeilen aus welchem Grund wegblieben. Um wen es geht, steht dort nicht. Für Scripte heißt es
`access_status`, siehe [WEBSOCKET.md](WEBSOCKET.md#requests) (englisch).

## Alle Einstellungen

| Schlüssel | Standard | Bedeutung |
|---|---|---|
| `Default` | `allow` | wenn keine Regel passt: `allow`, `listen`, `deny`; nicht mit `Backend = api` |
| `Rule<n>` | | eine Regel, beliebig nummeriert |
| `Backend` | `ini` | `ini` (keine Datenbank), `sqlite`, `mysql`, `postgresql`, `api` |
| `Table` | `urfd_access` | Buchstaben, Ziffern und `_` |
| `Refresh` | `60` | Sekunden zwischen zwei Lesungen der Tabelle (5 bis 3600) |
| `Path`, `Host`, `Port`, `Database`, `User`, `Password`, `Timeout` | aus `[Credentials]` | die Datenbank |
| `Service` | | der Dienst, der entscheidet, mit `Allow = access` |
| `AskTimeout` | `1000` | Millisekunden, die eine Antwort dauern darf (100 bis 30000) |
| `OnTimeout` | `last` | `last`, `deny` oder `allow` |
| `LoginDays` | `30` | Tage, die eine Verbindung durch die Login-Seite erlaubt bleibt (1 bis 365) |
| `LoginNet` | `ipv6/64` | was neben derselben Adresse als ein Anschluss zählt: `ipv6/64` (48 bis 128), Netze, `none` |

Ein Neuladen übernimmt alles davon. `inicheck` findet eine Regel, die es nicht lesen kann.
