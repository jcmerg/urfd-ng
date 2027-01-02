# Konfiguration

[English](CONFIGURATION.md) | **Deutsch**

Jede Funktion von urfd-ng mit ihren Einstellungen in der `urfd.ini`. [config/urfd.ini](../config/urfd.ini) ist eine kurze für den Anfang, [config/urfd.full.ini](../config/urfd.full.ini) führt jeden Schlüssel zum Herauskopieren auf (`setup.sh` legt sie neben die eigene `urfd.ini`); `inicheck` prüft eine Datei (siehe [README](../README.de.md#inicheck)). Die `tcd.ini` des Transcoders beschreibt [tcd/README.de.md](../tcd/README.de.md).

- [Grundlagen](#grundlagen), [Begrenzung der Sendezeit](#begrenzung-der-sendezeit)
- [XLX-Verzeichnis (CallingHome)](#xlx-verzeichnis-callinghome), [Ham-DHT](#ham-dht), [APRS-IS](#aprs-is)
- DMR: [MMDVM-Server](#mmdvm-server), [MMDVMClient](#mmdvmclient), [OpenBridge](#openbridge), [DMR+](#dmr), [dynamische Sprechgruppen](#dynamische-sprechgruppen)
- D-Star: [Client-Anbindungen](#d-star-client-anbindungen-dcs-dextra-dplus), [Slow Data](#d-star-slow-data-für-transcodierte-streams), [G3](#g3)
- [YSF](#ysf), [M17](#m17), [NXDN](#nxdn), [P25](#p25)
- SvxLink: [SvxReflector-Client](#svxreflector-client), [SVXServer](#svxserver); [USRP (AllStar)](#usrp-allstar)
- [Private Rufe](#private-rufe), [Dienste](#dienste), [Zugangsregeln](#zugangsregeln), [Protokolle sperren](#protokolle-sperren), [Reflektor-Kopplung](#reflektor-kopplung), [Echo-Modul](#echo-modul), [Plugins](#plugins)
- [Admin-Schnittstelle](#admin-schnittstelle), [Zugangsdatenbank](#zugangsdatenbank), [WebSocket](#websocket), [Dashboard](#dashboard)
- [Konfiguration per SIGHUP neu laden](#konfiguration-per-sighup-neu-laden)

## Grundlagen

Die `urfd.ini` braucht nur `[Names]` mit `Callsign` und `DashboardUrl` und `[Modules]` mit `Modules`. Alles andere hat einen Standard: die üblichen Ports, die Listen und ID-Datenbanken neben der `urfd.ini`, die Protokolle wie unter [Eingeschaltete Protokolle](#eingeschaltete-protokolle).

- Eine Zeile ist `Schlüssel = Wert`; bei Abschnitten und Schlüsseln zählt Groß- und Kleinschreibung. Ein Modul ist ein Buchstabe, eine Modulliste Buchstaben ohne Trennzeichen.
- **Kommentare**: `#` oder `;` am Zeilenanfang, oder hinter einem Wert `#` mit einem Leerzeichen davor oder danach. Ein `#` im Wert gehört dazu (`Password = ab#cd`); ein Wert kann nicht damit anfangen. Anführungszeichen gibt es nicht.
- **Schalter**: `true`, `yes`, `on` oder `1`, und `false`, `no`, `off` oder `0`. Im Abschnitt eines Plugins gelten `yes` und `on` nur bei `Enable`.
- **Prüfung**: `inicheck -q urfd.ini` und urfd beim Start nennen die Zeile, in der etwas nicht stimmt. Fehler halten urfd an, Warnungen nicht, etwa ein unbekannter Schlüssel, ein doppelter Schlüssel oder Abschnitt (der letzte Wert zählt; eine benannte Verbindung, ein Dienst oder eine Zugangsregel doppelt ist ein Fehler), zwei Protokolle auf einem Port oder das `changeme` der Beispiele als Passwort. In `[MMDVM]` und `[SVXServer]` gilt ein unbekannter Schlüssel als Benutzer, ein Tippfehler gibt dort also keine Warnung.

### Namen und Module

```ini
[Names]
Callsign = URF999              # URF and three letters/digits (required)
SysopEmail = me@example.com    # shown in the dashboard's footer
Country = DE
Sponsor = My Club
DashboardUrl = https://my-reflector.example.com   # required
Bootstrap = xrf757.openquad.net  # a nearby reflector to join the DHT, default this one

[Modules]
Modules = ADFRSZ               # up to 26 modules, A-Z
DescriptionA = All Modes       # shown in the dashboard, default Module A
TGD = 262                      # module talkgroups, see below
TGF = 26363
```

**Modul-Sprechgruppen**: `TG<M> = <Nummer>` gibt einem Modul einmal seine Sprechgruppe (jede Nummer auf einem Modul). Die DMR-Verbindungen nehmen sie von dort: `TS1 = <Module>` / `TS2 = <Module>` in einer MMDVMClient-Verbindung oder im MMDVM-Server, `TGs = auto` im MMDVM-Server, bei OpenBridge und im SVXServer, und Plugins (`CConfigure::GetModuleTG`). `TS1 = F` ist dasselbe wie `TG26363 = F,TS1` mit `TGF = 26363`. TG-Zeilen gehen daneben weiter und haben Vorrang (z.B. eine zweite, nur empfangende TG auf einem Modul). Der SVXServer nimmt auch die Module ohne Sprechgruppe, mit der Nummer, die einen DMR-Hotspot mit ihnen verbindet: 4001 für A bis 4026 für Z.

### Transcoder

```ini
[Transcoder]
Port = 10100                   # default; 0, or no [Transcoder] at all = no transcoder
BindingAddress = 127.0.0.1     # 0.0.0.0 for a tcd on another host
Modules = auto                 # default; or the letters of the transcoded modules
# Password =                   # the same as Password in tcd.ini, for a tcd on another host
```

Mit `Modules = auto` wird ein Modul transcodiert, solange ein tcd dafür verbunden ist; die Liste steht damit nur in der `tcd.ini`, und ein dort neues Modul braucht weder eine Änderung noch einen Neustart von urfd. Ein Stream auf einem Modul ohne tcd läuft wie auf einem Modul ohne Transcodierung: Er geht nur an die Protokolle seines eigenen Codecs (D-Star an D-Star; AMBE+2 an DMR, NXDN und YSF; IMBE an P25 und YSF; Codec2 an M17; SVX- und USRP-Audio an SVX und USRP). Interlinks bekommen jeden Stream, Plugins die Streams des Codecs, den sie angeben, oder ohne Angabe jeden Stream ([PLUGINS.md](PLUGINS.md#codec)).

Ein tcd auf einem anderen Rechner meldet sich mit `Password` an, so kann der Port zum Internet offen sein; `setup.sh` erzeugt eines. Ein zweiter tcd kann für Module bereitstehen (`StandbyModules` in seiner `tcd.ini`): Er übernimmt sie, solange ihr tcd weg ist, etwa ein Software-tcd in Docker neben urfd für den mit den AMBE-Sticks. Ein tcd, der 20 s nicht antwortet oder ein Senden oder Empfangen 10 s blockiert, wird getrennt, damit ein Bereitschafts-tcd übernehmen kann; siehe [tcd/README.de.md](../tcd/README.de.md).

Ein tcd kann auch für mehrere Reflektoren transcodieren, jeder mit einer `Reflector`-Zeile in seiner `tcd.ini`; siehe [Mehrere Reflektoren](../tcd/README.de.md#mehrere-reflektoren). Der andere Reflektor braucht hier `BindingAddress = 0.0.0.0` und ein langes `Password`.

### Eingeschaltete Protokolle

Jedes Protokoll lässt sich ein- und ausschalten. Ohne `Enable` sind DCS, DExtra, DPlus, DMRPlus, M17, YSF und URF an (NXDN und P25, wenn sie einen `Port` haben), alles andere ist aus; ein Abschnitt mit Einstellungen, aber ohne `Enable = true` bekommt einen Hinweis im Log. `Port` darf fehlen, der Standard ist der in [config/urfd.full.ini](../config/urfd.full.ini).

```ini
[DPlus]
Enable = false
Port = 20001
```

### Externe Adresse

Clients und Verzeichnisse brauchen die Adresse, unter der urfd im Internet erreichbar ist, und die ist hinter NAT nicht die gebundene. `IPv4External` / `IPv6External` setzen sie von Hand; eine öffentliche IPv6-Adresse in `IPv6Binding` gilt als `IPv6External` (IPv6 kennt kein NAT). Ohne sie fragt urfd die Dienste in `IPCheckUrl` (standardmäßig icanhazip.com, ifconfig.me, ipify.org und ident.me; die erste gültige Antwort gilt), beim Start und alle `IPCheckInterval` Sekunden (Standard 300, mindestens 30, 0 = nur beim Start). Eine geänderte Adresse, etwa nach dem Wechsel auf eine Ersatzleitung, gilt, wenn eine zweite Prüfung 10 s später sie bestätigt; sie wird protokolliert, geht sofort an das XLX-Verzeichnis und in die DHT, und G3 und die Plugins nennen sie ihren Clients. Eine Prüfung ohne Antwort ändert nichts. Antwortet beim Start kein Dienst (z.B. direkt nach dem Booten noch kein DNS), startet urfd mit einer Warnung und fragt alle 10 s, bis einer antwortet (mit `IPCheckInterval = 0` startet es nicht).

```ini
[IP Addresses]
IPv4Binding = 0.0.0.0
# IPv6Binding = ::                # dual-stack
# IPv4External = 203.0.113.10     # fixed: not detected
IPCheckInterval = 60              # check every minute
```

### IPv6

Mit `IPv6Binding` lauscht urfd auch auf IPv6: D-Star (DExtra, DPlus, DCS), DMR (MMDVM, DMRPlus, XLXPeer), YSF, NXDN, P25, M17, URF, USRP und SVXServer (TCP und UDP). G3 bleibt bei IPv4, das Protokoll eines Plugins sagt selbst, was es nimmt. Die Anbindungen an andere Systeme (die DCS-, DExtra-, DPlus- und YSF-Clients, MMDVMClient, OpenBridge, SvxReflector und die Interlinks) nehmen die IPv4-Adresse eines Ziels, wenn es eine hat, und IPv6, wenn es nur eine IPv6-Adresse hat oder als solche angegeben ist; ein Interlink-Partner mit beiden darf über jede rufen.

`IPv6Binding = ::` nimmt alle Adressen des Hosts, und urfd antwortet jeder Station von der Adresse, die sie gerufen hat, auch auf einem Host mit SLAAC- oder Privacy-Adressen neben der, auf die der Name des Reflektors zeigt (ebenso bei mehreren IPv4-Adressen mit `IPv4Binding = 0.0.0.0`). Verbindungen, die urfd selbst aufbaut, gehen von `IPv6External` aus, wenn es gesetzt ist. Eine einzelne Adresse in `IPv6Binding` nimmt nur diese, und eine öffentliche ist zugleich die externe Adresse. Über `IPCheckUrl` erkannt ist die IPv6-Adresse die, die der Kernel für die Anfrage wählt, auf einem Host mit SLAAC- oder Privacy-Adressen oft nicht die, auf die der Name zeigt: mit `::` `IPv6External` setzen.

```ini
[IP Addresses]
IPv4Binding = 0.0.0.0
IPv6Binding = ::
IPv6External = 2001:db8::10       # der AAAA-Eintrag des Reflektor-Namens
```

Der Port des Transcoders folgt allein `[Transcoder] BindingAddress`: `0.0.0.0` hält ihn auf IPv4, `::` nimmt tcd über IPv4 und IPv6.

### ID-Datenbanken

Die DMR-ID-, NXDN-ID- und YSF-TX/RX-Datenbanken liefern Rufzeichen, Namen und Frequenzen.

```ini
[DMR ID DB]
Mode = both                    # http, file or both (default)
FilePath = /usr/local/etc/urfd/dmrid.dat
# comma separated: the first is primary, the rest are tried in order
URL = https://radioid.net/static/user.csv, http://www.pistar.uk/downloads/DMRIds.dat, http://xlxapi.rlx.lu/api/exportdmr.php
```

- **Mehrere Quellen**: der Reihe nach versucht, bis eine antwortet; eine Ausweichquelle wird protokolliert. Eine Ausweichquelle ergänzt die Datenbank, die urfd hat, und lässt den Zwischenspeicher in Ruhe: Ein Spiegel hinkt der ersten Quelle hinterher, so bleiben die IDs, die nur sie hat, bis sie wieder antwortet.
- **Formate**: Felder dürfen durch `;`, `,` oder Tab getrennt sein, so gehen radioid.net-CSV, Pi-Star-`DMRIds.dat` und xlxapi; Zeilen, die nicht mit einer ID beginnen (ein CSV-Kopf), werden übersprungen. xlxapi hat keine Namen und steht deshalb zuletzt.
- **Zwischenspeicher**: Jeder vollständige Download wird als `<FilePath>.cache` aufbewahrt. Beim Start wird zuerst der Zwischenspeicher geladen und durch einen vollständigen Download ersetzt; antwortet keine Quelle, bleibt er, so ist die Datenbank nie leer, nur weil ein Verzeichnis langsam ist oder ausfällt. Mit `Mode = both` enthält `FilePath` eigene zusätzliche Einträge und wird nie überschrieben.
- Für die YSF-TX/RX-Daten ist keine zweite Quelle bekannt, dort ist der Zwischenspeicher der einzige Ersatz; fehlende YSF-Frequenzen betreffen nur die Wires-X-Frequenzangabe.
- NXDN-IDs, die nicht in der NXDN-Datenbank stehen, werden in der DMR-Datenbank gesucht (viele nutzen ihre DMR-ID auch für NXDN).

### Dateien

```ini
[Files]
PidPath = /var/run/xlxd.pid
WhitelistPath = /usr/local/etc/urfd/urfd.whitelist
BlacklistPath = /usr/local/etc/urfd/urfd.blacklist
InterlinkPath = /usr/local/etc/urfd/urfd.interlink
G3TerminalPath = /usr/local/etc/urfd/urfd.terminal
```

Wo urfd seine PID ablegt und seine Listen findet; ohne Pfad liegen die Listen neben der `urfd.ini`. White-, Blacklist und Interlink werden per SIGHUP und spätestens 30 s nach einer Änderung der Datei neu gelesen, die G3-Terminaldatei, wenn sie sich ändert. Eine gelöschte Datei behält ihre Liste bis zum Neustart. Ein neuer Pfad dieser drei gilt per SIGHUP, sobald seine Datei da ist, die Pfade für PID und G3-Terminaldatei brauchen einen Neustart.

### White- und Blacklist

- Ein Rufzeichen pro Zeile, ohne Suffix (`N0CALL`, nicht `N0CALL-1`); ein `*` am Ende passt auf jedes Rufzeichen, das mit dem Teil davor beginnt (`DL*`). Text nach dem Rufzeichen ist eine Notiz.
- **Blacklist**: ein gelistetes Rufzeichen darf weder verbinden noch senden.
- **Whitelist**: leer, sind alle zugelassen; mit Einträgen nur die gelisteten Rufzeichen (ein Eintrag, der mit `*` beginnt, lässt alle zu).
- Geprüft werden die mit diesem Reflektor und über seine D-Star- und YSF-Verbindungen verbundenen Stationen und der Absender jeder Aussendung über einen URF- oder XLX-Interlink. MMDVMClient, OpenBridge und SvxReflector werden nicht geprüft.
- Eine Änderung gilt sofort für neue Verbindungen und jede Aussendung. Schon verbundene Stationen bleiben verbunden; M17 trennt sie beim nächsten Keepalive.
- Die Admin-Seite zeigt und ändert beide (**Access lists**); urfd braucht Schreibrecht auf ihr Verzeichnis, eine einzeln gemountete Datei lässt sich dort nicht ändern. Eine Änderung in einer Datei zeigt die Seite nach ihrem Refresh.
- Eine Liste, die beim Start da, aber nicht lesbar ist, wird als Fehler gemeldet: eine Whitelist lässt dann niemanden zu, eine Blacklist sperrt niemanden, bis sie lesbar ist.

### Modulzugang je Protokoll

`[Modules] Protocols<M> = <Protokolle>` öffnet Modul M für die genannten Protokolle und schließt es für alle anderen, etwa ein Modul abseits des Amateurfunknetzes, das nur die Protokolle einer geschlossenen Benutzergruppe nutzen. Ein Modul ohne die Zeile ist für jedes Protokoll offen.

DPlus hat im Login kein Modul: Das Gateway verlinkt ein Modul nur bei sich und sucht sich seine Streams selbst aus, deshalb schickt urfd jeden Stream jedes für DPlus offenen Moduls an jeden DPlus-Client. Auf einem Reflektor mit vielen Modulen und vielen DPlus-Clients ist das der Großteil dessen, was er sendet; wer die Module, die DPlus nicht brauchen, für DPlus schließt (`DPlus` in ihrem `Protocols<M>` weglassen), nimmt ihre Streams von jedem DPlus-Client.

```ini
[Modules]
Modules = ADP
DescriptionP = Closed group
ProtocolsP = MMDVM,M17     # module P: these protocols only
HideUnlisted = P           # talkers without an ID database entry stay off the dashboard
```

- **Namen**: wie bei [BlockProtocols](#protokolle-sperren), durch Komma oder Leerzeichen getrennt. `MMDVMClient` meint alle seine Verbindungen, eine einzelne lässt sich hier nicht nennen. Ein unbekannter Name hält urfd an wie ein Fehler in der `urfd.ini`.
- **Verbinden**: Eine DExtra-, DCS-, M17- oder G3-Verbindung zum Modul, ein Wires-X-Connect und ein MMDVM-Modulwechsel per TG werden abgelehnt (`Module P is closed to DCS, link refused`).
- **Senden**: Ein Stream von einem gesperrten Protokoll wird nicht angenommen, egal wie er adressiert war (TG, DG-ID, Anbindung); die Station erscheint nicht in Last heard.
- **Empfangen**: Die Streams des Moduls gehen nur an die offenen Protokolle; Interlinks bekommen nichts, außer `URF` oder `XLXPeer` steht in der Liste.
- **Anbindungen**: Eine Client-Anbindung oder ein Autolink auf einem gesperrten Modul bleibt verbunden, trägt aber nichts; ihr Protokoll in die Liste aufnehmen, um sie dort zu nutzen.
- **Neu laden**: SIGHUP liest die Zeilen neu; eine vorher verbundene Station bleibt verbunden, hört und sendet auf einem jetzt gesperrten Modul aber nichts.

`HideUnlisted = <Module>` hält die Sprecher auf diesen Modulen, die in keiner ID-Datenbank (DMR, NXDN) stehen, vom Dashboard fern: kein Last-Heard-Eintrag, kein „auf Sendung“, keine Position, im WebSocket wie in den Admin-Daten, als wäre das Modul still. Gelistete Sprecher werden gezeigt. Ein Partner, der das Modul offen hat (`URF`, `XLXPeer`), bekommt die Streams und zeigt sie auf seinem eigenen Dashboard, also Interlinks von so einem Modul fernhalten. Die Admin-Seite zeigt weiter, wer spricht.

## Begrenzung der Sendezeit

```ini
[Modules]
MaxTx = 300                # jedes Modul: ein Durchgang endet nach 5 Minuten
MaxTxD = 180               # Modul D: nach 3 Minuten
```

`MaxTx = <Sekunden>` begrenzt, wie lange ein Durchgang dauern darf, `MaxTx<M>` legt es für Modul M fest und geht `MaxTx` vor; 0, die Voreinstellung, heißt keine Grenze (1 bis 3600). Ist die Zeit um, beendet urfd den Stream für alle Hörer, als wäre sein Ende verloren gegangen, und schreibt `Stream of <Rufzeichen> on module <M> cut after <Sekunden> s (MaxTx)` ins Log. Was eine hier verbundene Station von diesem Durchgang noch sendet, geht nirgendwohin; hat sie 1,6 s lang nicht gesendet (PTT losgelassen), wird ihr nächster Durchgang wie gewohnt angenommen. Ein Stream von einem verbundenen Reflektor oder einer Client-Anbindung (MMDVMClient, OpenBridge, die D-Star- und YSF-Anbindungen, SvxReflector), die auch andere Stationen tragen, wird nur beendet. Das gilt für jedes Protokoll; die Wiedergabe des Echos hat keine Grenze. Ein SIGHUP setzt neue Werte ab dem nächsten Durchgang ein.

## XLX-Verzeichnis (CallingHome)

Der Reflektor trägt sich selbst im XLX-Verzeichnis ein, über das ihn Pi-Star, WPSD und andere Hotspot-Software anbieten. Das Dashboard ist dafür nicht nötig.

```ini
[CallingHome]
Enable = true
Country = Germany              # country name as shown in the directory
Comment = My URF Reflector     # max 100 characters
# Hash =                       # letters and digits; blank = made at first start
# OverrideIP =                 # blank = the directory uses the address it sees
# PushDelay = 300              # seconds between updates (60-86400)
# Server = http://xlxapi.rlx.lu/api.php   # the directory
# Timeout = 5                  # seconds before giving up on it (1-60)
```

Gesendet werden der Name `XLXnnn`, Laufzeit, `DashboardUrl` aus `[Names]`, Land, Kommentar, Version und Interlinks. Ohne `Enable = true` wird nichts gesendet. Die Einstellungen werden beim Start gelesen.

Der Hash weist den Reflektor im Verzeichnis aus, und das Verzeichnis bindet `XLXnnn` an den ersten Hash, den es sieht. Das Verzeichnis vergibt keine Hashes: Mit leerem `Hash` erzeugt der Reflektor beim ersten Start einen und speichert ihn als `Hash = ...` in `[CallingHome]` seiner `urfd.ini`, die einzige Zeile, die er dort von sich aus schreibt (auf der Admin-Seite angelegte Benutzer landen ebenfalls dort). Kann er die `urfd.ini` nicht schreiben (etwa schreibgeschützt eingebunden), trägt er sich nicht ein und sagt das im Log. Den Hash ab dann behalten.

### Einen schon eingetragenen Reflektor umziehen

Ein Reflektor, der schon eingetragen war, durch ein XLX-Dashboard oder einen anderen urfd, muss seinen Hash behalten; einen neuen für denselben Namen nähme das Verzeichnis nicht an. Ihn vor dem ersten Start mit `Enable = true` setzen.

1. Prüfen, ob der Name im Verzeichnis steht (hier `XLX999`, die Nummer deines `URFnnn`):
   ```bash
   curl -s 'http://xlxapi.rlx.lu/api.php?do=GetReflectorList' | grep -A6 '<name>XLX999</name>'
   # ohne curl:
   wget -qO- 'http://xlxapi.rlx.lu/api.php?do=GetReflectorList' | grep -A6 '<name>XLX999</name>'
   ```
   Nicht eingetragen: nichts zu tun, der Reflektor erzeugt seinen Hash selbst. Ist der eingetragene Reflektor nicht deiner, eine andere Nummer wählen.
2. Eingetragen und deiner: den Hash vom alten Server kopieren. Die Datei ist `$CallingHome['HashFile']` in der `config.inc.php` des alten Dashboards:
   ```bash
   grep '\$Hash' /path/to/callinghome.php
   ```
   Lesbar ist er nur dort, nicht über das Web: Das Dashboard führt die Datei als PHP aus und sendet nichts.
3. In die `urfd.ini` eintragen und starten:
   ```ini
   [CallingHome]
   Enable = true
   Hash = Ab3dE4fG5hIj6K7L
   ```
   `docker logs urfd | grep CallingHome` zeigt dann `registered as XLXnnn`.

## Ham-DHT

Der Reflektor legt sein eigenes Dokument (Rufzeichen, Adresse, Module, Ports, Version) in der Ham-DHT ab, wo URF-Reflektoren, mrefds und QuadNet Live es finden, und holt die Dokumente der Interlink-Partner, die dort ohne Adresse eingetragen sind. Sie ist standardmäßig an; ein Reflektor, der dort nicht auftauchen soll, schaltet sie ab:

```ini
[DHT]
Enable = false                 # default true; a change needs a restart
```

Aus betreibt urfd keinen DHT-Knoten (kein Port 17171/udp), und `Bootstrap` in `[Names]` wird nicht gebraucht. Die beiden Verzeichnisse sind getrennte Schalter:

| | läuft über | mit `[DHT] Enable = false` |
|---|---|---|
| XLX-Verzeichnis (Pi-Star, WPSD und andere Hotspot-Listen) | `[CallingHome]`, HTTP | nicht betroffen, `[CallingHome] Enable` schaltet es |
| QuadNet Live | DHT | der Reflektor wird nicht gelistet |
| Interlinks mit Adresse in der `urfd.interlink` | direkt | gehen wie bisher |
| Interlinks nur mit Modulen (`URF123 ABC`, `M17-QQQ A`) | DHT | werden mit einem Hinweis im Log übersprungen; die Adresse eintragen, um sie zu behalten (ändert die Gegenseite ihre Adresse, muss die Zeile dann angepasst werden) |
| Das Dashboard dieses Reflektors | sein WebSocket | nicht betroffen |

`inicheck` warnt bei abgeschalteter DHT vor jeder Interlink-Zeile ohne Adresse. Ein urfd ohne DHT gebaut (`DHT = false` in `urfd.mk`) hat sie aus, egal was `Enable` sagt.

## APRS-IS

urfd lädt die Positionen der Stationen, die auf ausgewählten Modulen sprechen, und die, die DMR-Funkgeräte [an eine Nummer senden](#positionen-von-dmr-funkgeräten), zu APRS-IS hoch, wo aprs.fi und andere APRS-Karten sie zeigen. Es sendet, und von dem, was zurückkommt, nimmt es nur die Textnachrichten an Funkgeräte (mit `Numbers` und `Messages`). Aus, solange es nicht eingeschaltet ist:

```ini
[APRS]
Enable = true
Callsign = N0CALL-10           # Anmeldung und Absender des Objekts; Pflicht
Passcode = 12345               # der APRS-IS-Passcode von Callsign; Pflicht
# Server = rotate.aprs2.net:14580   # host:port, [IPv6]:port
Modules = AB                   # die Module, deren Stationen gemeldet werden
# Sources = YSF,M17            # auch YSF und M17 (D-Star und DMR melden immer)
# SourcesB = YSF               # für Modul B, vor Sources
# Precision = 3                # 0 (genau) bis 4 (1 Grad), siehe unten
# PrecisionB = 0               # für Modul B, vor Precision
# Ssid = 10                    # SSID im Paket einer Station, 0 bis 15 (0: keine)
# Latitude = 48.8583           # mit Longitude: der Reflektor als Objekt
# Longitude = 2.295
# Numbers = 262999             # DMR-IDs, die Positionen annehmen, braucht [Private]; siehe „Positionen von DMR-Funkgeräten“
```

**Der Passcode** ist eine Zahl, die sich aus dem Rufzeichen ohne SSID errechnet: `N0CALL` und `N0CALL-10` haben denselben. Beantragen muss man ihn nicht; wer APRS-IS schon benutzt, im Hotspot oder mit einem APRS-Programm, nimmt den von dort. Sonst hier das eigene Rufzeichen statt `N0CALL` einsetzen (das ergibt 13023):

```bash
python3 -c 'c = "N0CALL"; h = 0x73e2
for i, x in enumerate(c.upper()): h ^= ord(x) << (0 if i % 2 else 8)
print(h & 0x7fff)'
```

Er ist nur für Funkamateure und ihr eigenes Rufzeichen gedacht. Ist er falsch, steht im Log `the server did not verify N0CALL-10, check [APRS] Passcode`, und keine Position geht hinaus.

`Callsign` (Buchstaben und Ziffern, mit einer SSID von 0 bis 15 oder ohne, insgesamt höchstens 9 Zeichen: `N0CALL-10`) und `Passcode` (0 bis 32767) sind mit `Enable = true` Pflicht; ein Fehler hält urfd beim Start an, `inicheck` zeigt ihn vorher. Ohne `Modules` und `Numbers` wird nichts gemeldet, mit einer Warnung. Ein Schlüssel für ein Modul, das urfd nicht hat, wird mit einer Warnung gelöscht. urfd meldet sich als `Callsign` mit seiner Version an, verbindet sich nach 5 s neu, verdoppelt bis 5 Minuten, und schreibt jede Änderung der Verbindung einmal ins Log. Eine Station, die gehört wird, während keine Verbindung besteht, wird verworfen, nicht gestaut. Sprache wartet nie auf APRS-IS: Ein eigener Thread erledigt das Netz.

**Quellen.** Auf einem Modul aus `Modules` gehen die Positionen von D-Star (DPRS) und von DMR-Geräten (GPS, von Hotspots, DMR+, MMDVMClient, OpenBridge und Plugins, die DMR-GPS lesen) immer hinaus. YSF- und M17-Positionen nur, wo `Sources<M>` (ohne es `Sources`) sie nennt: Deren Hotspot-Gateways laden sie oft schon hoch, und APRS-IS zeigte die Station dann doppelt. Ein anderer Name als `YSF` und `M17` ist dort ein Fehler. Nie hochgeladen werden:

- Positionen, die über eine Reflektor-Kopplung kommen (URF- und XLX-Peers, ein DCS- oder M17-Reflektor aus der Interlink-Datei): Der Reflektor, auf dem die Station spricht, meldet sie
- Stationen ohne gültiges Rufzeichen: eine DMR-ID, die die ID-Datenbank nicht kennt, ein Rufzeichen mit mehr als 6 Zeichen vor seiner SSID

Stationen, die über einen Connector auf ein Modul kommen (DCSClient, DExtraClient, DPlusClient, YSFClient, MMDVMClient, OpenBridge), sind keine Kopplung: Sie werden wie lokale gemeldet, mit denselben Quellen, derselben Genauigkeit und demselben Takt.

**Rufzeichen im Paket.** Eine Station geht mit ihrem Rufzeichen und `Ssid` hinaus (`N0CALL-10`; 10 ist die APRS-SSID für ein Internet-Gateway, so bleibt die Heimposition der Station, wie sie ist); ein D-Star-Suffix (`N0CALL B`) wird keine SSID. Der Kommentar ist `via <[Names] Callsign> <Modul>`. D-Star sendet in seinen Slow Data ein fertiges APRS-Paket (GPS-A). urfd reicht es so durch, wie das Funkgerät es gesendet hat (nur der Pfad wird `TCPIP*`), auf einem Modul mit Precision 0 und nur, wenn der Absender des Pakets das eigene Rufzeichen der Station aus dem D-Star-Header ist; APRS-IS verwirft es dann als Doppel dessen, was das Hotspot-Gateway der Station schickt. Jede andere D-Star-Position (gerundetes Modul, NMEA, ein anderer Absender im Paket) wird aus dem Rufzeichen des Headers mit `Ssid` neu gebaut.

**Genauigkeit.** `Precision<M>` (sonst `Precision`) blendet die letzten Stellen der Position aus (APRS Position Ambiguity); aprs.fi zeigt dann eine Fläche:

| Precision | Gerundet auf | Etwa |
|---|---|---|
| 0 | genau | |
| 1 | 0,1 Minuten | 185 m |
| 2 | 1 Minute | 1,8 km |
| 3 (Standard) | 10 Minuten | 18 km |
| 4 | 1 Grad | 110 km |

Der Standard 3 ist gröber als der Locator, den das Dashboard zeigt (6 Stellen, 5 × 2,5 Minuten); Stufe 2 wäre feiner. Eine genaue Position geht nur auf einem Modul mit 0 hinaus.

**Takt.** Eine Station wird höchstens alle 60 s gesendet. Danach geht sie erst wieder hinaus, wenn sie das Feld ihrer Genauigkeit verlassen hat (100 m bei Precision 0); eine Station, die sich nicht bewegt, wird höchstens alle 30 Minuten wiederholt, solange sie spricht. Auf zwei Modulen gehört, hat jedes Paket die Genauigkeit des Moduls, auf dem es gehört wurde.

**Der Reflektor als Objekt.** Mit `Latitude` und `Longitude` (Dezimalgrad, beide oder keins) ist der Reflektor ein APRS-Objekt namens `[Names] Callsign`, von `Callsign`, an dieser Position (immer genau, es ist die eigene des Betreibers), mit dem Kommentar `Modules AB <DashboardUrl>`; die URL nur, wenn sie ganz in die 43 Zeichen eines APRS-Kommentars passt, sie wird nie abgeschnitten. Es geht nach jeder Anmeldung und alle 30 Minuten hinaus.

**Neu laden.** Ein SIGHUP liest `[APRS]` neu: `Enable = false` oder kein Abschnitt schließt die Verbindung; ein neues `Callsign`, `Passcode` oder `Server` verbindet sofort neu; ein geändertes Objekt geht sofort wieder hinaus. Der Takt der Stationen bleibt.

Der Passcode erscheint nie im Log, im Admin-Status oder im Dashboard. Der Admin-Status (`status`) hat `aprs`: `enabled`, `connected`, `server`, `sent` (Pakete seit dem Start) und `last_sent` (Unix-Zeit oder `null`). Das Dashboard markiert die meldenden Module auf der Seite Modules mit **APRS** (nach einem Neuladen in Dashboards, die sich danach verbinden).

### Positionen von DMR-Funkgeräten

Ein DMR-Funkgerät mit GPS kann seine Position von selbst senden, ohne dass jemand spricht: als Daten an eine Nummer, wie bei BrandMeister an die 262999. Mit `Numbers` nimmt urfd diese Positionen an und schickt sie zu APRS-IS.

```ini
[Private]
Enable = true

[APRS]
Enable = true
Callsign = N0CALL-10
Passcode = 12345
Numbers = 262999
# Default = on                 # on: bis die Station APRS OFF schickt; off: erst nach APRS ON
# Interval = 300               # Sekunden zwischen zwei Meldungen, um die das Funkgerät gebeten wird (60-3600)
# Messages = true              # Textnachrichten zwischen den Funkgeräten und Stationen auf APRS
# Id1 = 1234567; interval=600; ssid=9; text=Unterwegs
# Id2 = 1234568; off
```

**Die Position ist genau und öffentlich.** Jeder sieht sie auf den APRS-Karten, und in deren Archiven bleibt sie. Es ist von Haus aus an: Ein Funkgerät, das auf eine der `Numbers` eingestellt ist, wird ohne Nachfrage gesendet. Mit `Default = off` gehen nur die hinaus, die es selbst einschalten oder die der Betreiber einschaltet. Den Nutzern sagen, was davon gilt.

**Im Funkgerät**: die Nummer als Ziel für GPS und für die Anmeldung (ARS) eintragen; der Hotspot muss mit diesem Reflektor verbunden sein. urfd beantwortet die Anmeldung und bittet das Funkgerät alle `Interval` Sekunden um eine Meldung. Hinaus geht eine Station trotzdem höchstens einmal in der Minute, und eine, die sich nicht bewegt, alle 30 Minuten. Es zählen nur Funkgeräte an eigenen Hotspots, Repeatern und Plugins dieses Reflektors, nicht die eines verbundenen Netzes, und die ID muss in der DMR-ID-Datenbank stehen.

**Per Text.** Eine Station ändert ihre Einstellungen mit einem Text an die Nummer:

| Text | Wirkung |
|---|---|
| `APRS` | antwortet mit den Einstellungen: `APRS on, every 5 min, N0CALL-10, via URF999` |
| `APRS ON`, `APRS OFF` | die Position senden oder nicht |
| `APRS INT 10` | alle 10 Minuten eine Meldung (1 bis 60) |
| `APRS SSID 9` | die SSID hinter dem Rufzeichen (0 bis 15, 0 für keine) |
| `APRS TXT Unterwegs` | der Kommentar, bis zu 27 Zeichen; ohne Text wieder der Standard |
| `APRS RESET` | löscht, was die Station per Text eingestellt hat |

**Nachrichten an Stationen auf APRS.** Beginnt ein Text an die Nummer mit einem Rufzeichen, geht er an diese Station, wie bei BrandMeister: `N0CALL-9 Hallo`. Dienste gehen auch, ein Name ohne Ziffer in Großbuchstaben: `WXBOT rain`. Schreibt eine Station auf APRS an deine (mit derselben SSID), kommt das auf dem Funkgerät als `N0CALL-9: Hallo` an.

- Das Funkgerät bekommt Nachrichten, solange es an diesem Reflektor ist: ab seiner Anmeldung, einer Position oder dem ersten Text an die Nummer, bis sein Hotspot geht. Mit `APRS OFF` geht nichts hinaus und kommt nichts an.
- Eine Nachricht hat bis zu 67 Zeichen; ein längerer Text geht in bis zu drei. Umlaute werden zu `ae`, `oe`, `ue`, `ss`, andere Zeichen außerhalb von ASCII zu `?`.
- urfd sendet sie innerhalb von vier Minuten bis zu viermal, bis die Gegenstation sie bestätigt. Eine Nachricht an das Funkgerät bestätigt urfd, wenn das Funkgerät sie bestätigt hat. Sie wartet bis zu 10 Minuten auf einen freien Zeitschlitz und kommt, wenn das Funkgerät sie nicht bestätigt, im Abstand von einer Minute noch bis zu zweimal.
- **Nachrichten auf APRS sind öffentlich**, jeder kann sie lesen. Im Log stehen die Stationen und die Länge, nie der Text.
- Der Server muss einer mit Filter-Port sein (14580), wie der Standard.
- Hat BrandMeister vorher dasselbe Rufzeichen mit derselben SSID gemeldet, kann eine Nachricht auch von dort kommen.
- `Messages = false` schaltet es ab: Solche Texte gehen dann weiter an das Netz.

**Welche Einstellung gilt**: die spätere aus dem Text der Station und der Admin-Seite (Edit und Delete dort ersetzen, was die Station eingestellt hat), dann `Id<n>`, dann der Standard (der von der Admin-Seite vor `Default` und `Interval`). **Ein `APRS OFF` kann der Betreiber nicht aufheben**, auch nicht mit Edit oder Delete, nur ein Text von derselben ID. Ist eine ID abgeschaltet, auch vom Betreiber, geht auch von den Modulen nichts mehr mit diesem Rufzeichen hinaus. SSID und Kommentar gelten auch für die Meldungen von den Modulen.

**In einem Funkgerät lässt sich eine fremde DMR-ID einstellen,** und damit kann jemand für sie eine Position senden oder ihre Einstellungen ändern, auch ihr `APRS OFF` aufheben. urfd merkt es nicht.

- `Id<n> = <DMR-ID>; on; interval=600; ssid=9; text=...`: davon, was gebraucht wird, `on` oder `off` ohne Schlüssel. Der Kommentar hat bis zu 27 druckbare ASCII-Zeichen ohne `|` und `~`.
- Für `Numbers` gehen die IDs, die auch ein [Dienst](SERVICES.de.md#einstellungen) haben könnte: keine zugeordnete Sprechgruppe, nicht 4000 bis 4026, nicht 9990, keine Nummer eines Dienstes. Es braucht `[Private] Enable = true` und `Messages`.
- **BrandMeister und andere Netze**: Anmeldungen und Positionen an eine der `Numbers` bleiben hier, sie erreichen das Netz nicht mehr. Texte, die weder ein Befehl noch eine Nachricht an eine Station auf APRS sind, gehen wie sonst dorthin; ist es nicht erreichbar, antwortet urfd mit der Liste der Befehle. Ein verschlüsselter Text ist nicht zu lesen und geht nicht weiter. Ein Ruf an die Nummer wird verworfen.
- [`[Access]`](ACCESS.de.md) gilt wie bei einem Text (Modul `-`).
- Im Log steht, was ein Funkgerät an der Nummer tut: angemeldet, abgemeldet, meldet alle so viele Sekunden, hat noch keine Position, hat noch einen früheren Auftrag (urfd stoppt ihn und fragt von selbst neu), lehnt ab, antwortet nicht. Zu jeder Station steht darin, wann ihre Position hinausgeht und woher sie kam, und einmal, wenn sie nicht hinausgeht, mit Quelle und Alter der letzten (siehe Takt). Zwei Funkgeräte mit demselben Rufzeichen und derselben SSID sind auf APRS eine Station. Positionen stehen nie darin.
- Die Einstellungen der Stationen und der Admin-Seite stehen in `aprs.dat` neben der `urfd.ini`, ohne Positionen und Zeiten. Ist die Datei nicht lesbar, geht von niemandem eine Position hinaus, bis sie repariert und urfd neu geladen ist. Positionen stehen weder im Log noch auf dem Dashboard oder der Admin-Seite.

Die Admin-Seite hat einen Bereich „APRS“ mit dem Standard und den Stationen, die eigene Einstellungen haben.

## MMDVM-Server

Hotspots und Repeater verbinden sich direkt (HomeBrew-DMR-Protokoll, RPTL→RPTK→RPTC→RPTO), BrandMeister ist nicht nötig. Reines DMR geht ohne Transcoder; für andere Betriebsarten braucht es transcodierte Module. Jeder Zeitschlitz verbindet sich mit seinem eigenen Modul, ein Hotspot kann also auf zwei Modulen zugleich sein.

```ini
[MMDVM]
Enable = true
Port = 62030
# FallbackDmrId = 0                # DMR ID for talkers without one, to the hotspots, DMR+ and P25 (0 or omit = drop)
# RequireAuth = true               # false = accept all connections without login
# DynamicTimeout = 5               # minutes until a slot's dynamic module unlinks without a call of the hotspot on it (0 = never)
# BlockProtocols = SVXServer,USRP  # block protocols bidirectionally
#
# TG mapping: TG<number> = <Module>[,TS<1|2>]
# First TG per module = primary (TX/RX). Additional = secondary (RX only). Default TS2.
# From the module talkgroups ([Modules] TG<M>): TS1 / TS2 = <modules> maps them on that
# timeslot, TGs = auto every other module with a talkgroup (on TS2, or TGs = auto,TS1); TG lines win.
# TS1 = F
# TGs = auto
TG9 = A,TS2                        # common hotspot default
# TG26363 = F,TS1                  # local TG -> module F on TS1
#
# Users: <BASE-DMRID> or <CALLSIGN> = <password>
# No users configured = all logins rejected (unless RequireAuth = false).
# 1234567 = changeme               # 7-digit base DMR ID, covers 123456700-99
# N0CALL = changeme                # callsign (resolved to DMR ID at startup)
# 1234568 =                        # empty password: any password is accepted
```

**Benutzer**: Ein Benutzer meldet sich mit DMR-ID oder Rufzeichen an (beim Start über die DMR-ID-Datenbank aufgelöst). Hotspots nach BrandMeister-Art hängen an die 7-stellige ID zwei Ziffern an (`123456701`); ein Eintrag mit der Basis-ID deckt alle ab. Ein leeres Passwort nimmt jedes Passwort an (für Hotspots mit festem Passwort). `RequireAuth = false` nimmt jeden Hotspot an. Benutzer lassen sich im laufenden Betrieb auf der Admin-Seite anlegen oder kommen aus der [Zugangsdatenbank](#zugangsdatenbank).

**Sprecher ohne DMR-ID**: Ein Sprecher, der in keiner ID-Datenbank steht (AllStar, ein D-Star- oder M17-Rufzeichen), erreicht die Hotspots, DMR+ und P25 nur mit `FallbackDmrId`; sonst wird der Stream für sie verworfen, wie für die DMR-Netze und NXDN.

**Sprechgruppen**: Wie bei MMDVMClient ist die erste TG eines Moduls die primäre (Senden/Empfangen), weitere sind sekundär (nur Empfang). Module auf verschiedene Zeitschlitze legen, damit ein Hotspot beide hört (das Dashboard zeigt z.B. „S TS1 D TS2“). Ein Hotspot, der sich von einem anderen Port neu meldet (NAT), behält seine Module, wenn sich sein alter Eintrag 30 Sekunden nicht mehr gemeldet hat. Ist er früher zurück, ohne sich abgemeldet zu haben (Absturz, Stromausfall), ist ein dynamisches Modul weg, bis er wieder darauf sendet, und der alte Eintrag bleibt in der Liste, bis er abläuft (100 Sekunden).

**Mehrere Hotspots eines Nutzers**: Am besten bekommt jeder eine eigene ID, die 7-stellige mit zwei weiteren Ziffern (`123456701`, `123456702`); im XLX-Modus von DMRGateway ist das `Id=123456701` unter `[XLX Network]` in `/etc/dmrgateway`. Auch Hotspots mit derselben ID können gleichzeitig verbunden sein. Ein Login ersetzt einen Eintrag mit seiner ID nur, wenn der sich 30 Sekunden nicht mehr gemeldet hat.

**Statische Sprechgruppen**: Ein Hotspot nennt seine Sprechgruppen in seinen Optionen, wie für BrandMeister oder FreeDMR, und bekommt sie bei jeder Anmeldung, ohne zu tasten: `TS1=26363;TS2=262,2625` verbindet die Module von TG 26363 auf TS1 und von TG 262 und 2625 auf TS2 (`TS1_1=…;TS1_2=…`, wie BrandMeister es schreibt, geht auch; andere Schlüssel wie FreeDMRs `DIAL` bleiben unbeachtet). In MMDVMHost ist die Zeile `Options=` in `[DMR Network]`, in DMRGateway `Options=` im Abschnitt des Netzes. Eine TG ohne Modul, ein für MMDVM gesperrtes Modul oder ein doppelt genanntes Modul wird ausgelassen und protokolliert.

Ein Zeitschlitz kann mehrere Module tragen, einen Ruf zur Zeit: Der erste Ruf belegt den Slot, ein Ruf auf einem anderen seiner Module geht solange nicht hinaus, und nach dem letzten Paket bleibt der Slot 5 s bei diesem Modul, damit die Antwort durchkommt (der eigene Ruf des Hotspots hält seinen Slot genauso). Tasten auf einer anderen TG fügt deren Modul als dynamisches des Slots hinzu (das vorige dynamische geht, die statischen bleiben); TG 4000 trennt das dynamische. Eine TG ohne Modul geht an das Modul, mit dem der Slot gerade belegt ist, sonst an das dynamische, sonst an das erste statische.

**Zeitablauf des dynamischen Moduls**: Wie bei BrandMeister trennt sich das dynamische Modul eines Slots nach `DynamicTimeout` Minuten (Standard 5, 0 = nie) ohne einen Ruf des Hotspots darauf. Nur die eigenen Rufe des Hotspots auf diesem Modul starten die Zeit neu, gezählt ab dem Ende des Rufs; eingehende Rufe nicht. Ein Ruf, der beim Ablauf gerade auf den Slot hinausgeht, endet zuerst. Statische Module laufen nie ab. Die Links des WebSockets und `mmdvm_peer_list` der Admin-Schnittstelle geben `ts1_dynamic` / `ts2_dynamic`, `ts1_expires` / `ts2_expires` (Unix-Zeit) und `ts1_left` / `ts2_left` (Sekunden), das Ereignis `client_updated` folgt den Änderungen; die Seite Links des Dashboards zählt neben dem Modul rückwärts.

**TGs der MMDVMClient-Verbindungen**: Ein Gruppenruf auf einer TG, die der Server nicht zuordnet, geht an das Modul, auf dem eine MMDVMClient-Verbindung sie auf der Admin-Seite als primäre TG gebucht hat (z.B. TG91 → A auf der BrandMeister-Verbindung: Ein Hotspot, der auf TG91 tastet, verbindet A als sein dynamisches Modul und hört es auf TG91). Keine sekundäre TG, nicht die TGs der Verbindungen aus der `urfd.ini` (diese in `[MMDVM]` zuordnen), kein für MMDVM gesperrtes Modul und keine TG, die zwei Verbindungen auf verschiedenen Modulen gebucht haben. Die eigenen TGs des Servers haben Vorrang.

**Talker Alias**: Jeder Ruf erreicht die Hotspots mit einem Talker Alias wie von BrandMeister: Rufzeichen und Vorname aus der DMR-ID-Datenbank (`N0CALL Max`), höchstens 13 Zeichen in UTF-16, das Motorola-Geräte brauchen. Einen Alias, den die DMR-Quelle sendet (BrandMeister, das Funkgerät), reicht urfd weiter, sobald er vollständig ist, neu kodiert in UTF-16. Er geht in jedem zweiten Superframe, so kann MMDVMHost in die anderen seinen Voice-LC für spät einsteigende Geräte legen. Die Service-Optionen im Voice-LC (OVCM, Notruf, Privacy) sind immer 0.

**Positionen**: Die GPS-Position, die ein DMR-Funkgerät in seinen Embedded LCs sendet (GPS Info), erscheint als Locator im Last Heard, wie die Positionen von D-Star, YSF und M17; das gilt für den MMDVM-Server, DMR+, den MMDVMClient und OpenBridge.

**Rufe ohne Sprache**: Manche Geräte tasten nach einem Sprechgruppenwechsel von selbst, mit etwa 3 s Sprachframes, die nur aus Nullen bestehen. Ein Ruf öffnet seinen Stream erst mit dem ersten echten Sprachframe; einer ohne wird verworfen und protokolliert (`call from ... without voice ... ignored`). Der Slot folgt der Sprechgruppe trotzdem, Wechseln durch Tasten geht also.

**Private Rufe**: Ein privater Ruf an die DMR-ID einer anderen Station ist bei eingeschaltetem `[Private]` ein Ruf zwischen den beiden Stationen, siehe [Private Rufe](#private-rufe).

**Hotspot einrichten**: den Hotspot auf die Adresse des Reflektors, Port 62030, richten. In WPSD/Pi-Star „MMDVM_BRIDGE“, den Ein-Netz-Modus oder ein eigenes Netz von DMRGateway nehmen. DMRGateway gibt einem Netz nur, was seine Regeln dorthin schicken: dem Abschnitt des Reflektors `PassAllTG=1`, `PassAllTG=2`, `PassAllPC=1` und `PassAllPC=2` statt Rewrites geben, so wählt das Funkgerät die Sprechgruppen des Reflektors, wie sie sind. Das eigene Netz von WPSD schreibt Rewrites für 9000001-9999999 (das Funkgerät wählt 9000000 + TG); `WPSD_AutoRewrites` abzuschalten lässt diese Zeilen in `/etc/dmrgateway`, sie müssen von Hand ersetzt werden (Configuration → Expert → DMR GW). Ein leeres `Address=` in einem DMRGateway-Netz lässt DMRGateway beim Start enden, und der Hotspot meldet sich beim Reflektor ab.

**XLX-Master-Modus** (WPSD/Pi-Star „XLX Master“ mit Startmodul) geht auch: DMRGateway verbindet das Modul mit einem Privatruf an 4001-4026 und bekommt das Modul auf TS2/TG9, das es auf Slot und TG des Funkgeräts umsetzt (standardmäßig TG6). DMRGateway meldet sich mit dem festen Passwort `passw0rd` aus `[XLX Network]` in `/etc/dmrgateway` an. Entweder dort das urfd-Passwort des Benutzers eintragen (WPSD/Pi-Star: Configuration → Expert → DMR GW; nach dem Speichern der Hauptkonfigurationsseite prüfen, die `passw0rd` zurückschreiben kann) oder dem Benutzer in `[MMDVM]` ein leeres Passwort geben. Sonst protokolliert der Reflektor `auth FAILED`.

**Admin-Befehle**:
```json
{"cmd": "mmdvm_user_add", "token": "...", "dmrid": 1234567, "password": "secret"}
{"cmd": "mmdvm_user_add", "token": "...", "callsign": "N0CALL", "password": "secret"}
{"cmd": "mmdvm_user_add", "token": "...", "dmrid": 1234568}
{"cmd": "mmdvm_user_remove", "token": "...", "dmrid": 1234567}
{"cmd": "mmdvm_user_list", "token": "..."}
{"cmd": "mmdvm_tg_add", "token": "...", "tg": 26363, "module": "F", "ts": 2, "ttl": 900}
{"cmd": "mmdvm_tg_remove", "token": "...", "tg": 26363}
{"cmd": "mmdvm_tg_list", "token": "..."}
{"cmd": "mmdvm_peer_list", "token": "..."}
```

`mmdvm_peer_list` gibt jeden Hotspot mit seinem `module` (dem ersten) und `ts1` / `ts2`: jedes Modul dieses Zeitschlitzes, die statischen zuerst (fehlt, wenn der Slot keines hat).

## MMDVMClient

urfd verbindet sich als Hotspot mit einem DMR-Master (z.B. BrandMeister) und ordnet Sprechgruppen je Zeitschlitz Modulen zu. Dynamische TGs lassen sich im laufenden Betrieb auf der Admin-Seite hinzufügen.

```ini
[MMDVMClient]
Enable = true
MasterAddress = master.example.com  # MMDVM master server IP or DNS hostname
MasterPort = 62031
# LocalPort = 12345                 # fixed local UDP source port (omit = OS-assigned)
DmrId = 1234567                     # your registered DMR/hotspot ID
Password = changeme                 # MMDVM hotspot security password
Callsign = N0CALL                   # callsign (used for DMR-ID lookup on kerchunk)
Latitude = 0.0
Longitude = 0.0
Location = My City
Description = My URF Reflector
URL = https://example.com
RxFreq = 430412500                  # must differ from TxFreq: BrandMeister refuses RX = TX
TxFreq = 439812500
# FallbackDmrId = 1234567           # DMR ID for talkers without one (0 or omit = drop)
# BlockProtocols = SvxReflector,YSF # block protocols bidirectionally
# Network = brandmeister.network    # default: brandmeister.network for BM masters, else the host
# PrivateCalls = false              # private calls and messages to and from the network, needs [Private] Enable (true, false, in)
# PrivateIds = 262993,262???        # these IDs are called through this connection, see below
# BrandMeisterApiKey = eyJ0eXAiOiJKV1Qi...   # optional, see below
#
# TG mapping: TG<number> = <Module>[,TS<1|2>]
# First TG per module = primary (TX/RX). Additional = secondary (RX only). Default TS2.
TG91 = A,TS2                        # Worldwide -> module A (primary)
# TG262 = A,TS2                     # Germany -> module A (secondary, RX only)
# TG26363 = B,TS1                   # local -> module B (primary)
```

**Mehrere TGs je Modul**: Die erste TG eines Moduls ist die primäre und trägt, was auf dem Modul gesprochen wird, zum Master hinaus (Senden). Weitere TGs auf demselben Modul sind sekundär und bringen nur Verkehr herein (Empfang). Auf der Admin-Seite hinzugefügte dynamische TGs sind sekundär, außer das Modul hat noch keine primäre.

**FallbackDmrId**: gilt für einen Sprecher, dessen Rufzeichen keine DMR-ID hat. Ohne sie (oder 0) geht der Stream nicht an den Master.

**PrivateCalls**: `true` trägt [private Rufe und Textnachrichten](#über-ein-dmr-netz) zwischen den Stationen dieses Reflektors und denen des Netzes. Ohne den Schlüssel wird ein privater Ruf vom Master verworfen. `in` ist wie `true`, nur werden Stationen, die urfd nicht kennt, nicht über diese Verbindung gerufen. **PrivateIds** nennt die IDs, die trotzdem darüber gerufen werden, siehe [Über ein DMR-Netz](#über-ein-dmr-netz).

**BrandMeisterApiKey** (optional; BrandMeister SelfCare → Profile → Security → API Keys): Damit gleicht urfd beim Start die statischen TGs ab (entfernt die, die nicht in der Konfiguration stehen, ergänzt fehlende), meldet eine dynamische TG bei BrandMeister als statisch an und entfernt sie dort wieder, wenn sie entfernt wird oder abläuft. Ohne ihn aktiviert urfd eine TG durch eine kurze Aussendung (Kerchunk).

**Mehrere Verbindungen**: bis zu 8 weitere Abschnitte neben `[MMDVMClient]`, 9 Verbindungen insgesamt. Jeder ist ein eigener Hotspot mit zwei Zeitschlitzen und eigener TG-Zuordnung, so können mehr Module zugleich mit BrandMeister sprechen, oder der Reflektor nimmt an anderen Netzen teil (TGIF, FreeDMR, ...). Je Verbindung eine eigene Hotspot-ID nehmen (die DMR-ID mit den Endungen `01`, `02`, ...); ein BrandMeister-Hotspot-Passwort gilt für alle.

```ini
[MMDVMClient]                       # the shared settings of the connections below
Enable = true
MasterAddress = 2622.master.brandmeister.network
MasterPort = 62031
DmrId = 1234567                     # your DMR ID; the connections add their suffix
Password = changeme
Callsign = N0CALL
BrandMeisterApiKey = ...
# no TG here: [MMDVMClient] is no connection of its own then

[MMDVMClient.01]                    # hotspot 123456701
TG262 = D,TS2                       # Germany on module D
TG91 = W,TS1                        # Worldwide on module W

[MMDVMClient.02]                    # hotspot 123456702
TS1 = F                             # the module talkgroup of F ([Modules] TGF)
TS2 = R,S                           # several modules on one timeslot

[MMDVMClient.TGIF]                  # another network: its own master, password and ID
MasterAddress = tgif.network
Password = ...
DmrId = 123456790
TG31665 = T,TS2
```

- **Namen**: `[MMDVMClient.<Name>]`, der Name aus Buchstaben, Ziffern, `-` und `_`. Eine benannte Verbindung nimmt, was sie weglässt, aus `[MMDVMClient]`: Master, Port, Passwort, Rufzeichen, `FallbackDmrId`, `PrivateCalls`, `Software`, `Firmware`, die Orts- und Frequenzschlüssel, `Network` mit dem Master und in diesem Netz `PrivateIds` und den `BrandMeisterApiKey` (er gilt für alle Hotspots des Kontos; BrandMeister ignoriert die TGs der Anmeldeoptionen, nur die API macht sie statisch). `LocalPort`, `BlockProtocols` und `Enable` gelten je Verbindung. Eine `DmrId` mit ein oder zwei Ziffern ist eine Endung zur `DmrId` von `[MMDVMClient]`, eine längere die ganze ID; ohne `DmrId` ist ein Name aus Ziffern die Endung (`[MMDVMClient.50]` ist Hotspot `<DmrId>50`). `[MMDVMClient]` mit eigenen TGs ist ebenfalls eine Verbindung. Die nummerierten `[MMDVMClient2]` bis `[MMDVMClient9]` gehen auch; eine Datei nutzt benannte oder nummerierte Abschnitte, nicht beides. Eine benannte Verbindung ist an, solange sie nicht `Enable = false` hat, eine nummerierte braucht `Enable = true`. Verbindungen hinzufügen, entfernen oder umordnen braucht einen Neustart.
- **Netz**: Jede Verbindung gehört zum Netz in ihrem Schlüssel `Network`. Ohne ihn ist jeder BrandMeister-Master (`*.brandmeister.network`) `brandmeister.network`, jeder andere Master ein eigenes Netz (sein Host). `Network` setzen für zwei Master eines anderen Netzes oder für einen BrandMeister-Master, der per IP-Adresse angegeben ist.
- **Brücken**: Ein Ruf geht nie zurück an die Verbindung, von der er kam, noch an eine andere Verbindung im selben Netz. Zwischen Netzen wird ein Modul, das beide zuordnen, verbunden; `BlockProtocols = MMDVMClient.TGIF` schaltet das für dieses Paar ab.
- **Protokollnamen**: In `BlockProtocols` und den Admin-Befehlen `block`/`unblock` meint `MMDVMClient` jede Verbindung, der Name einer Verbindung (`MMDVMClient.TGIF`, oder `MMDVMClient1` bis `MMDVMClient9` für nummerierte; `MMDVMClient1` ist `[MMDVMClient]`) eine davon.
- **Prüfungen**: `inicheck` lehnt eine TG oder Hotspot-ID ab, die zwei Verbindungen eines Netzes nutzen; die Admin-Seite lehnt so eine dynamische TG ab.
- **Module ohne Transcodierung**: Eine MMDVMClient-TG darf auf einem Modul liegen, das tcd nicht transcodiert. Von dort gehen nur AMBE+2-Streams (DMR, YSF, NXDN) an den Master; D-Star, M17, SVX und die anderen bleiben lokal, sie kämen als Stille im Netz an.
- **Admin**: `tg_add`, `tg_remove`, `reconnect` und `kerchunk` nehmen `"client": 2` oder `"client": "MMDVMClient.50"`; ohne meinen sie `[MMDVMClient]`, bei einer TG die Verbindung, die sie hat, und `reconnect` alle. `tg_list` und `status` führen jede Verbindung mit ihrem Netz auf.

**Echos vom Master**: BrandMeister schickt nach vielen Rufen 0,6 bis 1,2 s später einen zweiten Stream derselben ID mit der letzten Sekunde des Rufs noch einmal. urfd erkennt ihn an seinen Sprachframes und verwirft ihn (`echo of the end of the call from ... dropped`), siehe [docs/AUDIO.de.md](AUDIO.de.md#echo-vom-ende-eines-rufs-vom-master).

## OpenBridge

Verbindet urfd von Server zu Server mit einem DMR-Netz: HBlink3, HBlink4, FreeDMR und BrandMeister (eine Brücke zu BrandMeister braucht ein Ticket und deren Prüfung). Es gibt keine Anmeldung und keinen Zeitschlitz: Jede Sprechgruppe, die die Verbindung zuordnet, läuft gleichzeitig mit den anderen, ein Ruf je Modul, so trägt eine Verbindung so viele Rufe, wie sie Module zuordnet. Beide Seiten richten die Verbindung ein: Die andere Seite braucht urfds Adresse, `LocalPort`, `NetworkId` und die Passphrase. Siehe `[OpenBridge]` in [config/urfd.full.ini](../config/urfd.full.ini).

```ini
[OpenBridge]
Enable = true
TargetAddress = obp.example.net
TargetPort = 62035
NetworkId = 1234567
Passphrase = secret
TGs = auto                     # every module with [Modules] TG<M>
TG26363 = F                    # and more TGs
```

- **Dialekte**: `classic` (Standard) sprechen HBlink3, HBlink4 und BrandMeister: die 53 Bytes eines MMDVM-DMRD-Pakets mit gelöschtem Slot-Bit und `NetworkId` als Repeater-ID, gefolgt von einem HMAC-SHA1 mit der Passphrase. `freedmr` ist FreeDMRs Protokollversion 5, die FreeDMR standardmäßig nutzt und mit der es klassische Pakete ablehnt: DMRE-Pakete mit Zeitstempel, Quellserver und -Repeater und Hop-Zähler, mit BLAKE2b gesichert, dazu Keepalives alle 10 s, die Version alle 60 s, Source Quench und Stun. Eine klassische Verbindung wechselt auf `freedmr` (bis zum Neustart), wenn die andere Seite zeigt, dass sie das spricht; `AutoUpgrade = false` hält sie klassisch. Für eine FreeDMR-Gegenstelle trotzdem `Dialect = freedmr` setzen: Bis zu ihrem ersten Keepalive verwirft FreeDMR klassische Pakete, und ein Ruf in dieser Zeit verliert seinen Anfang.
- **IDs**: `NetworkId` steht in jedem Paket, als die `NETWORK_ID`, die die andere Seite für urfd hat. FreeDMR nimmt sie auch als Quellserver von urfds Rufen (`SourceServer` setzt einen anderen) und prüft sie: eine Server-ID seiner Liste (4 oder 5 Ziffern) oder eine DMR-ID, die es kennt (6 oder 7 Ziffern), sonst verwirft es die Rufe; eine auf dich registrierte DMR-ID nehmen. `PeerId` lässt urfd nur Pakete mit dieser Repeater-ID annehmen (HBlinks `NETWORK_ID`, FreeDMRs `SERVER_ID`). `PreserveSourcePeer = true` (nur classic) setzt stattdessen die ID des Hotspots ein, von dem ein Ruf kommt, wie HBlink4s `preserve_source_peer`; BrandMeister und FreeDMR erwarten `NetworkId`. HBlink4 macht das standardmäßig: Mit `PeerId` für eine HBlink4-Gegenstelle dort `preserve_source_peer = false` setzen, sonst verwirft urfd ihre Rufe.
- **Passphrase**: HBlink3 und FreeDMR nutzen nur ihre ersten 20 Zeichen, HBlink4 alle: höchstens 20 nehmen. urfd warnt bei einer längeren.
- **Sprechgruppen**: `TG<Nummer> = <Modul>`, `TGs = auto` für jedes Modul mit einer Sprechgruppe in `[Modules]` oder `Modules = <Module>` für einige davon; TG-Zeilen haben Vorrang. Eine Sprechgruppe auf einem Modul ohne Transcodierung trägt nur DMR, YSF und NXDN. Sprechgruppen, die die Verbindung nicht zuordnet, werden in beide Richtungen verworfen. FreeDMR verwirft TGs bis 79 und einige Bereiche darüber von sich aus.
- **Private Rufe**: `PrivateCalls = true` trägt [private Rufe und Textnachrichten](#über-ein-dmr-netz) zwischen den Stationen dieses Reflektors und denen des Netzes, wenn `[Private]` an ist. Ob der andere Server private Rufe über OpenBridge überträgt, hängt von ihm ab. Ohne den Schlüssel werden sie in beide Richtungen verworfen.
- **Netz**: Die Verbindung gehört zu einem Netz wie eine MMDVMClient-Verbindung: der Host ihres Ziels, `brandmeister.network` für einen BrandMeister-Host, oder `Network`, das ein per IP-Adresse angegebenes Ziel braucht. Sie teilt keine TG mit einer Verbindung in diesem Netz, und Rufe gehen nie zwischen ihnen; zwischen Netzen wird ein Modul, das beide zuordnen, verbunden, `BlockProtocols` schaltet das ab.
- **Prüfungen**: Pakete kommen nur von der Adresse des Ziels (jeder Port) und müssen ihren HMAC oder BLAKE2b bestehen. FreeDMR-Pakete, die älter als 5 s sind oder mehr als 20 Hops haben, werden verworfen und gequencht: Die Uhren brauchen NTP. Ein von urfd gesendeter Ruf, der zurückkommt, oder ein beendeter Stream wird verworfen. Ein Ziel, das sich nicht auflösen lässt, wird alle 10 s neu nachgeschlagen.
- **Firewall**: Die andere Seite sendet an `LocalPort` (Standard 62035), für UDP öffnen. Nur IPv4.
- **Admin**: Die Admin-Seite listet die TGs der Verbindung (aus der `urfd.ini`, ein SIGHUP lädt sie neu; keine dynamischen), und `status` hat einen Eintrag `openbridge`: Ziel, Netz, Dialekt, wann die andere Seite zuletzt gehört wurde, ob sie die Verbindung gestunnt hat.

## DMR+

DMR+ (DMO-Modus) für Hotspots und Repeater auf UDP 8880. Module erreicht man über TG 4001-4026 (A-Z), auf der Seite Modules des Dashboards als „DMR+ TG“ gezeigt.

```ini
[DMRPlus]
Port = 8880
```

## Dynamische Sprechgruppen

Eine auf der Admin-Seite hinzugefügte TG (MMDVMClient, MMDVM-Server, SvxReflector, SVXServer) läuft nach ihrem Timeout (`ttl`, auf der Admin-Seite „Timeout in s“, Standard 900 s) ohne Aktivität ab. Jeder Sendebeginn auf dem Modul, aus welchem Protokoll auch immer, startet den Timer mit diesem Timeout neu, so hält Aktivität in jeder Betriebsart alle TGs des Moduls. Eine über die BrandMeister-API hinzugefügte MMDVMClient-TG wird beim Ablauf dort wieder entfernt. Das dynamische Modul eines Hotspots ist etwas anderes, siehe `DynamicTimeout` unter [MMDVM-Server](#mmdvm-server).

- **BrandMeister** führt einen eigenen Abo-Timer. Läuft er dort ab, läuft ohne weitere Aktivität auch die Zuordnung in urfd ab. Der Admin-Befehl **kerchunk** verlängert die BrandMeister-Seite ohne Funkgerät.
- **SvxReflector**: Eine abgelaufene TG wird aus den überwachten TGs genommen; war sie gewählt, wird wieder die Heimat-TG gewählt.

## D-Star-Client-Anbindungen (DCS, DExtra, DPlus)

urfd verbindet sich als Client-Knoten mit anderen D-Star-Reflektoren und ordnet ein entferntes Modul einem lokalen zu. Zuordnungen stehen fest in der `urfd.ini` oder werden im laufenden Betrieb auf der Admin-Seite hinzugefügt.

```ini
[DCSClient]
Enable = true
Callsign = N0CALL                         # must be whitelisted on the target reflector
Map1 = dcs002.xreflector.net,30051,A,S   # DCS002 module A -> local module S
Map2 = dcs009.xreflector.net,30051,B,F   # DCS009 module B -> local module F
# BlockProtocols = MMDVMClient,YSF       # optional

[DExtraClient]
Enable = true
Callsign = N0CALL
Map1 = xrf757.openquad.net,30001,A,A     # XRF757 module A -> local module A

[DPlusClient]
Enable = true
Callsign = N0CALL                         # must be registered at dstargateway.org
Map1 = ref001.dstargateway.org,20001,C,A # REF001 module C -> local module A
```

**Format**: `host,port,entferntes_modul,lokales_modul`. Jede Zuordnung ist eine Verbindung zum Modul des entfernten Reflektors.

**Routing**: Die Anbindung spricht den Reflektor an wie ein mit ihm verbundenes Gateway: RPT1 ist `<Callsign> <lokales Modul>`, RPT2 der Reflektor und das entfernte Modul (`DCS002 A`). Das Rufzeichen des Reflektors kommt aus den Streams, die er schickt, bis dahin aus dem Hostnamen (`dcs002.xreflector.net` → `DCS002`). Ein DPlus-Reflektor schickt die Streams aller seiner Module an jeden Client: Nur die des zugeordneten Moduls erreichen das lokale Modul.

**Verbindung halten** (wie ircDDBGateway): Die DCS-Anbindung beantwortet jeden Poll des Reflektors sofort und nennt den Reflektor in ihren Link- und Unlink-Paketen. Eine Verbindung gilt nach 60 s ohne Poll als verloren (DCS, DExtra; DPlus 30 s); die Anbindung versucht es dann nach 5 s erneut, dann nach 10, 20, 40 und alle 60 s. Vor jedem Versuch wird der Host neu nachgeschlagen; scheitert DNS, wird die letzte Adresse genommen und einmal `cannot resolve <host>` protokolliert.

**Rufzeichen**: DPlus-Reflektoren verlangen eine Registrierung bei [dstargateway.org](https://regist.dstargateway.org/). DExtra- und DCS-Reflektoren sind meist offen.

**Admin-Befehle**:
```json
{"cmd": "dcs_map_add", "token": "...", "host": "dcs002.xreflector.net", "port": 30051, "remote_module": "A", "local_module": "S"}
{"cmd": "dcs_map_remove", "token": "...", "local_module": "S"}
{"cmd": "dcs_map_list", "token": "..."}
{"cmd": "dextra_map_add", "token": "...", "host": "xrf757.openquad.net", "port": 30001, "remote_module": "A", "local_module": "A"}
{"cmd": "dplus_map_add", "token": "...", "host": "ref001.dstargateway.org", "port": 20001, "remote_module": "A", "local_module": "Z"}
{"cmd": "reconnect", "token": "...", "protocol": "dcsclient"}
```

## D-Star Slow Data für transcodierte Streams

Streams aus anderen Betriebsarten (DMR, YSF, SVX, M17, P25, USRP, die Client-Anbindungen) erreichen D-Star-Funkgeräte mit richtigen Slow Data:

- **Header**: Rufzeichen des Anrufers (MY), Rufzeichen des Reflektors (RPT1/RPT2). Die Quell-Betriebsart ist das vierstellige Suffix des Anrufers (`N0CALL / DMR`), das D-Star-Geräte anzeigen und in ihrer Anrufliste behalten: `DMR`, `YSF`, `NXDN`, `P25`, `M17`, `USRP`, `SVX` oder der Typ eines Plugins. Nur D-Star bekommt das Suffix; Dashboard, Logs und die anderen Betriebsarten zeigen das Rufzeichen allein.
- **Textnachricht**: der Vorname des Funkers (wenn das Rufzeichen in der DMR- oder NXDN-ID-Datenbank steht) und die Quelle, z.B. `Max TG26363`.

| Quelle | Slow-Data-Text |
|--------|---------------|
| MMDVMClient | `Max TG26363` |
| SvxReflector | `Max TG317424` |
| YSF (Server) | `Max DG28` |
| NXDN | `Max RAN6` |
| YSFClient | `Max DG15` |
| M17, P25, USRP, DMR+ | `Max` (nur der Name) |

YSFClient zeigt die DG-ID, wenn eine eingestellt ist. Ohne Namen und ohne TG, DG-ID oder RAN bleibt der Text leer. D-Star-Quellen, darunter die D-Star-Client-Anbindungen, werden nicht nach D-Star transcodiert: Ihre eigenen Slow Data gehen unverändert durch.

Der Text hat 20 Zeichen. Ist `<Name> <Quelle> TG<n>` länger (z.B. bei einem Anrufer mit eigenem Suffix, bei dem das Protokoll im Text bleibt), wandert die TG in einen zweiten Text, der sich etwa alle 5 Sekunden mit dem ersten abwechselt; ist er dann noch zu lang, wird der Name gekürzt, damit die Quelle ganz bleibt:

```
Max TG262                                      (all fits)
Maximilian TG263112                            (all fits)
Maximilian DMR    <-> DMR TG263112             (own suffix: the TG takes turns)
```

Header und Textnachricht wechseln sich jeden Superframe ab (~420 ms):

```
[Header: N0CALL > URF999 S] → [Max TG262] → [Header] → [Max TG262] → ...
```

**Positionen**: DPRS-Positionen in den Slow Data von D-Star-Geräten (GPS-A, gegen seine CRC geprüft, oder NMEA `RMC`/`GGA`) erscheinen als Locator in Last heard. Das Dashboard bekommt die Mitte des Locator-Feldes (etwa 4,6 × 2,3 km), nicht die genaue Position, die andere D-Star-Stationen auf dem Modul mit den Slow Data weiter bekommen.

## G3

Icom Terminal- und Access-Point-Modus (UDP 12345, 12346, 40000), `[G3] Enable = true`. `urfd.terminal` richtet ihn ein und wird neu geladen, wenn sie sich ändert:

- `address <öffentliche-ip>`: optional; ohne sie bekommt ein Terminal im Internet hinter NAT die externe IPv4 von urfd
- `modules <Buchstaben>`: die Module, die Terminals nutzen dürfen
- `alias <Rufzeichen>`: ein weiteres Reflektor-Rufzeichen, das von Terminals angenommen wird (z.B. sowohl `URFxxx` als auch `XLXxxx`); wiederholbar

## YSF

URF ist ein YSF-Master mit Wires-X-Räumen, einem je Modul. Hotspot-Software (Pi-Star/WPSD) findet URF-Reflektoren über das XLX-Verzeichnis; eine Registrierung bei ysfreflector.de ist nicht nötig.

```ini
[YSF]
Port = 42000
AutoLinkModule = A             # module YSF clients land on at connect
EnableDGID = false             # module switching via DG-ID 10-35 (10 = A, 11 = B, ... 35 = Z)
# DGIDReturn = 10              # minutes until a hotspot switched by DG-ID goes back (0 = never)
# VWModules = AB               # transcoded modules that keep VW (default: none, all DN)
DefaultTxFreq = 446500000
DefaultRxFreq = 446500000
RegistrationID = 12345
RegistrationName = DE URF999   # max 13 characters
RegistrationDescription = URF Reflector  # max 16 characters
```

- **DG-ID**: Mit `EnableDGID = true` wechseln Benutzer das Modul per DG-ID, und der Reflektor sendet jedes Modul mit seiner DG-ID, so hören Geräte, die darauf filtern, das Modul.
- **Zurück nach einem DG-ID-Wechsel**: `DGIDReturn = <Minuten>` (Standard 0, nie; bis 1440) schickt einen Hotspot, den eine DG-ID auf ein anderes Modul gebracht hat, auf das Modul davor zurück, sobald er auf dem neuen so lange nicht gesendet hat; Verkehr anderer hält ihn dort nicht, wie beim dynamischen Modul des [MMDVM-Servers](#mmdvm-server). Ein weiterer Wechsel per DG-ID behält das erste Modul als Ziel; zurück per DG-ID oder eine Modulwahl per Wires-X beendet das Warten. Im Log steht `YSF: DG-ID return of <Rufzeichen> from <Modul> to <Modul>`.
- **Geräte-ID und GPS**: Der Datenkanal eines DN-Sprechers (Geräte-ID, GPS-Position) geht so an die YSF-Hörer, wie das Gerät ihn gesendet hat, so zeigen ihre Geräte, wer von wo spricht; ein Sprecher aus einer anderen Betriebsart bekommt die üblichen Füllwerte.
- **DN und VW**: DN und V/D-Modus 1 werden wie DMRs AMBE+2 angenommen. VW (Voice Wide, IMBE Full Rate) ist der Codec von P25: Der Transcoder macht daraus die anderen Betriebsarten wie aus P25, P25-Hörer bekommen genau diese Frames, YSF-Hörer auf einem transcodierten Modul DN. Auf einem Modul ohne Transcoder geht ein IMBE-Stream (VW oder P25) als VW an YSF. VW-Sprache erreicht die anderen Betriebsarten etwa 85 ms später als DN. Die YSF-Client-Anbindung trägt kein VW.
- **VW auf transcodierten Modulen**: Mit `VWModules = <Module>` (Standard keines) sprechen zwei Stationen auf einem transcodierten Modul in VW und hören sich in VW: die IMBE-Frames des Senders, nicht transcodiert, von tcd im Pegel angeglichen wie P25 → P25 (`P25GainMode`, siehe [docs/AUDIO.de.md](AUDIO.de.md#gleicher-pegel-in-allen-betriebsarten)); Geräte mit AMS folgen der Betriebsart des Senders, und wer in DN antwortet, wird in DN gehört. Die anderen Betriebsarten bekommen weiter den transcodierten Ton. Was YSF-Hörer auf so einem Modul bekommen:

  | Quelle | YSF-Hörer |
  |---|---|
  | YSF VW | VW |
  | alles andere, auch P25 | DN |

  Ein transcodiertes Modul außerhalb von `VWModules` sendet wie bisher DN; ein Modul ohne Transcoder sendet IMBE als VW. Buchstaben von Modulen, die der Reflektor nicht hat, werden mit einer Warnung verworfen; ein Reload gilt ab dem nächsten Stream. Hörer, die kein VW können (Brücken, manche Software-Clients), hören von einer VW-Aussendung auf so einem Modul nichts, darum ist es standardmäßig aus. Eine VW-Aussendung, die über einen URF-Interlink von einem anderen Reflektor kommt, geht als DN hinaus; das Echo gibt eine VW-Aussendung auf so einem Modul als VW wieder, ohne die Radio-ID des Senders. Die YSF-Client-Anbindung bleibt bei DN. Auch die VW-Frames gehen auf so einem Modul durch den Transcoder; ist tcd während einer Aussendung weg, verlieren YSF-Hörer den Rest davon, wie jede andere Betriebsart.
  Die Modulseite des Dashboards kennzeichnet diese Module mit einer Marke `VW` neben der YSF-DG-ID, die in `VWModules` und die ohne Transcoder: VW ist dort zusätzlich aktiv, DN geht wie auf jedem Modul.
- **Positionen**: Die GPS-Position, die Yaesu-Geräte im Datenkanal senden, erscheint als Locator in Last heard, wie D-Star- und M17-Positionen.

### YSF-Client-Anbindung

urfd verbindet sich als Client-Knoten mit anderen YSF-Reflektoren, jede Verbindung auf einem lokalen Modul, wahlweise mit einer DG-ID für Reflektoren, die Räume danach wählen.

```ini
[YSFClient]
Enable = true
Callsign = N0CALL
Map1 = 203.0.113.20,42099,A             # YSF reflector -> local module A
Map2 = 198.51.100.30,42000,F,15          # YSF reflector -> local module F, DG-ID 15
# BlockProtocols = MMDVMClient            # optional
```

**Format**: `host,port,lokales_modul[,dgid]`; DG-ID 0 = keine. Ist sie gesetzt, steht sie im FICH-Header jedes ausgehenden Sprachpakets. Ausgehende Pakete tragen das Rufzeichen des Reflektors (z.B. `URF999`) im Radio-Feld, das YSF-Dashboards als „Radio“ zeigen.

```json
{"cmd": "ysf_map_add", "token": "...", "host": "203.0.113.20", "port": 42099, "local_module": "A", "dgid": 0}
{"cmd": "ysf_map_remove", "token": "...", "local_module": "A"}
{"cmd": "ysf_map_list", "token": "..."}
```

## M17

```ini
[M17]
Port = 17000
# Callsign = M17-XXX        # required for mrefd interlinks, see below
```

- **Modulwahl**: Ein Client wählt sein Modul beim Verbinden: Das `CONN`- (oder `LSTN`-)Paket trägt den Modulbuchstaben. Zum Wechseln mit dem anderen Buchstaben neu verbinden, z.B. `URF999 B` als Reflektor in Pi-Star/WPSD, die Modulwahl in DroidStar oder mvoice, oder `URF999 B` als Ziel an einem M17-Funkgerät. Eine neue Verbindung ersetzt die alte desselben Rufzeichens und derselben IP. Wie bei mrefd geht eine Aussendung an das Modul, auf dem der Client verbunden ist, egal welches Ziel sie hat (`URF999 B`, `M17-XXX B` oder @ALL), außer bei eingeschalteten [privaten Rufen](#private-rufe) und einem Rufzeichen als Ziel; Streams an die Clients sind an @ALL adressiert.
- **Echo**: `PARROT`, `/PARROT` oder `ECHO` als Ziel erreicht das [Echo-Modul](#echo-modul) von jedem verbundenen Modul aus; ein Paket im Packet Mode an sie kommt direkt an den Absender zurück.
- **Nur hören**: `LSTN`-Clients werden auf ihrem Modul angemeldet; so können Überwachungsdienste wie dvref.com den Reflektor prüfen. Ihre Sprache und Daten werden verworfen.
- **Sprache und Daten**: Sprachframes im alten wie im V#3-TYPE-Layout werden angenommen, verschlüsselte Streams verworfen. Packet Mode (`M17P`, z.B. SMS) wird gegen beide CRCs geprüft (eine falsche oder eine falsche Länge verwirft das Paket mit einer Zeile im Log, die den Fehler nennt) und unverändert an die anderen M17-Clients des Moduls weitergegeben; der Absender erscheint in Last heard und der Text einer SMS im Log. Eine Nachricht an das Rufzeichen einer Station ist eine [private Nachricht](#private-rufe), ihr Text wird nicht protokolliert.
- **META**: Text, GNSS und ECD erreichen die anderen M17-Clients mit ihrem TYPE und der CAN der Quelle. Eine GNSS-Position erscheint als Locator in Last heard, mit Link zu OpenStreetMap.
- **Rufzeichen**: Wie bei mrefd müssen ein `CONN`, ein `LSTN` (großzügiger) und die Quelle von Sprache und Packet-Daten wie ein Rufzeichen aussehen, alles andere wird verworfen. Ein Zusatz nach `-`, `/` oder `.` (`N0CALL-P`) wird angenommen; die M17-Clients sehen ihn, die anderen Protokolle bekommen das Rufzeichen ohne ihn. Ein vorangestelltes Präfix (`EA8/N0CALL`) wird nicht angenommen. Ein Client, der nach dem Verbinden auf die Blacklist kommt, bekommt ein `DISC` und wird entfernt.
- **mrefd-Kopplung**: siehe [Reflektor-Kopplung](#reflektor-kopplung).

## NXDN

Module werden über die NXDN-RAN (Radio Access Number) oder über die Ziel-ID gewählt.

```ini
[NXDN]
Port = 41400
AutoLinkModule = S             # module for RAN 0 and RAN 1 (comment out to disable)
ReflectorID = 26363
# FallbackNxdnId = 8970        # NXDN ID for unknown callers (0 or omit = drop)
ModuleDstIdBase = 4000         # dstId 4001-4026 = A-Z (omit to disable)
```

`ReflectorID` ist Pflicht.

**Per RAN**: RAN 1-26 ist Modul A-Z, wobei RAN 1 und die eigene RAN des AutoLinkModule getauscht sind: RAN 1 erreicht immer das AutoLinkModule, und Modul A bekommt dafür dessen RAN. RAN 0 geht ebenfalls an das AutoLinkModule. Mit `AutoLinkModule = S`:

| RAN | Modul | RAN | Modul | RAN | Modul |
|-----|-------|-----|-------|-----|-------|
| 0   | S     | 10  | J     | 19  | **A** |
| 1   | **S** | 11  | K     | 20  | T     |
| 2   | B     | ... | ...   | 26  | Z     |

Den Tausch gibt es, weil die meisten Clients nur RAN 1 senden können: DroidStar hat sie fest eingebaut, und MMDVMHost ersetzt die RAN des Funkgeräts durch die `[NXDN] RAN` des Hotspots (Standard 1) und verwirft HF mit einer anderen. Ein Modulwechsel per RAN vom Funkgerät aus geht deshalb nur bei direkter Verbindung; über einen Hotspot ist die RAN eine Einstellung des Hotspots.

**Per Ziel-ID** (hat Vorrang vor der RAN): Mit gesetztem `ModuleDstIdBase` ist die dstId `base+1` bis `base+26` Modul A-Z, jede andere dstId fällt auf die RAN zurück. Sie wird im Connect-Poll und in jedem Frame gelesen. Mit `ModuleDstIdBase = 4000` decken sich die NXDN-Ziel-IDs mit DMR+ (4001 = A, 4002 = B, …). Für Clients, die keine RAN setzen können, ist das die einzige Modulwahl; DroidStar-Nutzer legen je Modul einen eigenen Host an, die Nummer ist die dstId:

```
NXDN 4001 my.reflector.org 41400     -> Module A
NXDN 4003 my.reflector.org 41400     -> Module C
NXDN 26363 my.reflector.org 41400    -> AutoLinkModule
```

Ausgehende Frames tragen die Ziel-ID, mit der jeder Client gepollt hat: `NXDNGateway` verwirft jeden Frame, dessen dstId von der TG abweicht, mit der der Hotspot verbunden ist.

**IDs**: Eingehende NXDN-IDs werden in der NXDN-ID-Datenbank gesucht, dann in der DMR-Datenbank. Unbekannte IDs werden verworfen, außer `FallbackNxdnId` ist gesetzt. D-Star-Geräte sehen `RAN<n>` im Slow-Data-Text.

**Dashboard**: Die Spalte NXDN RAN erscheint, wenn NXDN eingeschaltet ist, eine Spalte `NXDN DST-ID` daneben, sobald `ModuleDstIdBase` gesetzt ist.

## P25

P25 für P25Gateway auf UDP 41000. `ReflectorID` ist die TG, mit der sich P25Gateway verbindet (Pflicht), `AutoLinkModule` das Modul, auf dem es landet. Sprecher ohne DMR-ID erreichen P25 nur mit `[MMDVM] FallbackDmrId`.

```ini
[P25]
Port = 41000
AutoLinkModule = A
ReflectorID = 12345
```

## SvxReflector-Client

urfd verbindet sich mit SvxLink-SvxReflector-Servern (z.B. FM-Funknetz) und überbrückt FM-Audio in beide Richtungen: TCP für die Signalisierung, UDP für Opus-Audio. Braucht transcodierte Module. Dynamische TGs lassen sich auf der Admin-Seite hinzufügen.

```ini
[SvxReflector]
Enable = true
Host = svxreflector.example.com    # DNS hostname or IP
Port = 5300                        # TCP and UDP port (same)
Callsign = N0CALL-HS               # node callsign as registered on the server
Password = changeme
# BlockProtocols = MMDVMClient,USRP # block protocols bidirectionally
# RxGain = 0                        # incoming audio gain in dB (-40 to +40)
# TxGain = 0                        # outgoing audio gain in dB (-40 to +40)
# Software = urfd                   # software name in the node info, for servers that require a specific one
# UdpHeartbeatInterval = 5          # seconds between UDP heartbeats (1 to 30)
#
# TG mapping: TG<number> = <Module>; several TGs per module allowed
TG26363 = S
```

**Eine TG zur Zeit**: Ein SvxReflector-Knoten hat eine gewählte TG; er bekommt nur deren Audio, und sein Audio geht dorthin. urfd wählt die erste statische TG (die niedrigste Nummer, die Heimat-TG) und überwacht alle zugeordneten TGs (wie SvxLinks `MONITOR_TGS`). Ein Sprecher auf einer überwachten TG wählt diese TG, wenn 3 s kein Verkehr war; Audio von einem Modul, dessen TG nicht gewählt ist, wählt sie, außer auf der gewählten spricht gerade jemand, dann wird diese Aussendung nicht gesendet. Nach 30 s ohne Verkehr kehrt urfd zur Heimat-TG zurück.

**RxGain / TxGain**: feste Verstärkung je Verbindung. RxGain wirkt nach dem Opus-Dekodieren vor dem Transcoder, TxGain nach dem Transcoder vor dem Opus-Kodieren; Samples über Vollaussteuerung werden abgeschnitten. Die AGC von tcd für analoge Quellen stellt den Pegel nach RxGain ein (sie hat eine eigene Schwelle bei -40 dBFS, siehe [tcd/README.de.md](../tcd/README.de.md)), also RxGain nahe 0 lassen; ein stark negatives RxGain drückt leise FM-Sprache unter die Schwelle.

**Software**: der Name, den urfd in seiner Knoteninfo meldet (`sw`), standardmäßig `urfd`. Nur in Absprache mit dem Betreiber des Reflektors setzen.

**UdpHeartbeatInterval**: Sekunden zwischen den UDP-Heartbeats von urfd, 1 bis 30, standardmäßig 5 (bei SvxLink `UDP_HEARTBEAT_INTERVAL`, dort 15). Sie halten die UDP-Verbindung im Router offen, manche Router vergessen sie nach 10 s. Dann kommen die Pakete des Servers nicht mehr an und im Log steht jede Minute `UDP heartbeat timeout`; ein kleinerer Wert hilft.

Fällt die Verbindung, wird wartendes Audio verworfen statt verspätet gesendet, und hinausgehendes Audio endet mit einem Flush, damit der Server den Sprecher nicht festhält.

## SVXServer

urfd ist ein SvxReflector-Server für SvxLink-Knoten (Protokoll 2, HMAC-SHA1-Anmeldung, Opus-Audio). Braucht transcodierte Module. Benutzer und TGs lassen sich im laufenden Betrieb auf der Admin-Seite verwalten.

```ini
[SVXServer]
Enable = true
Port = 5300                         # TCP and UDP port (same)
# BlockProtocols = MMDVMClient,USRP # block protocols bidirectionally
# RxGain = 0                        # incoming audio gain in dB (-40 to +40)
# TxGain = 0                        # outgoing audio gain in dB (-40 to +40)
# UdpHeartbeatInterval = 5          # seconds between UDP heartbeats to a node (1 to 30)
#
# TG mapping: TG<number> = <Module>; several TGs per module allowed
# TGs = auto                        # every module by its [Modules] TG<M>, without one 4001 for A ... 4026 for Z; TG lines win
# TG26363 = A
#
# Users: <Callsign> = <Password>
# N0CALL-HS = changeme
```

**Benutzer**: fest in der `urfd.ini`, auf der Admin-Seite oder aus der [Zugangsdatenbank](#zugangsdatenbank). Jeder Knoten meldet sich mit Rufzeichen und Passwort an (HMAC-SHA1). Ohne Benutzer in der `urfd.ini` und ohne Zugangsdatenbank startet urfd bei eingeschaltetem SVXServer nicht.

**TGs der MMDVMClient-Verbindungen**: Eine TG, die auf der Admin-Seite für eine MMDVMClient-Verbindung als primäre TG eines Moduls eingetragen ist (z.B. TG91 → A bei BrandMeister), wählt dieses Modul auch hier, wie bei einem DMR-Hotspot, solange der Eintrag besteht. Die Knoten darauf und die auf der eigenen TG des Moduls sind zusammen: Sie hören einander und das Modul, jeder auf der TG, die er gewählt hat oder überwacht. Das Modul braucht eine TG in `[SVXServer]`; die eigenen TGs des Servers haben Vorrang, und eine TG, die zwei Verbindungen auf verschiedenen Modulen haben, bleibt außen vor.

**TG-Wahl wie bei SvxReflector**: Ein Knoten hat eine gewählte TG (`MsgSelectTG`) und die TGs, die er überwacht (`MsgTgMonitor`). Eine TG hat einen Sprecher zur Zeit. Die anderen Knoten auf der TG bekommen die Opus-Pakete des Sprechers, wie sie kamen (ohne Transcodierung), auch auf TGs, die keinem Modul zugeordnet sind; zugeordnete TGs gehen außerdem an ihr Modul und kommen von dort. Knoten müssen Protokoll 2.0 sprechen, was SvxLink mit `AUTH_KEY` tut, aktuelle Versionen eingeschlossen. Ein Knoten, der nur für Zertifikate eingerichtet ist, nutzt Protokoll 3 (TLS), das urfd nicht unterstützt: Er wird gebeten, herunterzuschalten, und urfd protokolliert, dass es nicht geht.

**UdpHeartbeatInterval**: urfd schickt jedem Knoten nach so vielen Sekunden ohne UDP-Paket eines, 1 bis 30, standardmäßig 5. Das hält die UDP-Verbindung eines Knotens hinter einem Router offen, der sie nach 10 s vergisst.

**Einen SvxLink-Knoten einrichten**, in `[ReflectorLogic]` (Beispiel für TG26363 auf einem urfd-Modul):
```ini
HOSTS = urf.example.org:5300    # instead of DNS_DOMAIN
CALLSIGN = N0CALL-HS            # the user in [SVXServer]
AUTH_KEY = changeme             # its password
DEFAULT_TG = 26363              # selected on local traffic
MONITOR_TGS = 26363             # heard while idle, and the module urfd links the node on
```
- Mit gesetztem `DEFAULT_TG` schaltet SvxLink die erste Aussendung stumm, nachdem es auf TG 0 zurückgefallen ist (`TG_SELECT_TIMEOUT`, standardmäßig 30 s): `MUTE_FIRST_TX_LOC` ist standardmäßig an und verwirft diese Aussendung, um Testtasten und DTMF-Befehle zu unterdrücken. Die zweite geht durch; `MUTE_FIRST_TX_LOC = 0` sendet auch die erste.
- Pegel: Der Empfänger des Knotens darf nicht übersteuern; `RxGain` auf 0 lassen und die AGC von tcd den Pegel einstellen lassen. Ein Beispiel mit Zahlen steht in [docs/AUDIO.de.md](AUDIO.de.md#fm-pegel-von-svxlink-und-allstar).
- Das FM-Rauschen unter der Sprache klingt nach dem AMBE-Encoder auf DMR roboterhaft; tcd entfernt das meiste davon vor dem Kodieren (`AGCAnalogNoiseFilter`, `AGCAnalogNoiseSuppress`, siehe [tcd/README.de.md](../tcd/README.de.md)).
- Der Knoten erscheint in den Links auf dem Modul seiner gewählten TG, oder solange er keine hat (TG 0) auf dem seiner ersten zugeordneten überwachten TG, mit der Adresse, die urfd sieht: Ein Knoten im eigenen LAN des Reflektors zeigt seine interne IP.

**Admin-Befehle**:
```json
{"cmd": "svxs_user_add", "token": "...", "callsign": "N0CALL-HS", "password": "secret"}
{"cmd": "svxs_user_remove", "token": "...", "callsign": "N0CALL-HS"}
{"cmd": "svxs_user_list", "token": "..."}
{"cmd": "svxs_peer_list", "token": "..."}
```

## USRP (AllStar)

Verbindet einen AllStar-Knoten (USRP-Kanal von app_rpt) mit einem Modul. Braucht ein transcodiertes Modul.

```ini
[USRP]
Enable = true
Callsign = ALLSTAR
IPAddress = 1.2.3.4            # AllStar node IP
RxPort = 34000
TxPort = 32000
Module = A                     # must be a transcoded module
# FilePath = /usr/local/etc/urfd/clients.txt   # optional: listen-only clients
# RxGain = 0                   # incoming audio gain in dB (-40 to +40)
# TxGain = 0                   # outgoing audio gain in dB (-40 to +40)
```

**RxGain / TxGain**: wie bei SVX, je Verbindung; Samples über Vollaussteuerung werden abgeschnitten. tcd schickt AllStar-Audio durch seine AGC für analoge Quellen, die Werte bleiben also normalerweise 0.

**Sprecher**: Ein TEXT-Paket mit einem SET_INFO-TLV vor der Sprache, wie DVSwitch Analog_Bridge es sendet, nennt den Sprecher (Rufzeichen und DMR-ID); urfd sendet dasselbe Paket vor jedem Stream, den es an den Knoten spielt. Ohne läuft der Stream unter `Callsign`, mit dessen DMR-ID aus der Datenbank; sonst bekommen DMR-Hotspots, DMR+ und P25 ihn nur mit `[MMDVM] FallbackDmrId`. Das Unkey beendet den Stream.

## Private Rufe

Zwei Stationen sprechen allein miteinander, außerhalb der Module: Niemand sonst auf dem Reflektor hört den Ruf. Standardmäßig aus.

```ini
[Private]
Enable = true
# Channels = 8                 # tcd-Kanäle für private Rufe (0-26), gelesen, wenn private Rufe zum ersten Mal eingeschaltet werden
# MaxTx = 0                    # Sekunden, die ein Durchgang dauern darf, 0 = keine Grenze (0-3600)
# LocationTimeout = 1440       # Minuten, die eine Station nach dem letzten Hören erreichbar bleibt (1-10080)
# ReplyTimeout = 10            # Minuten, in denen eine Antwort den Weg des Rufs zurückgeht, 0 = immer dahin, wo die Station zuletzt gehört wurde (0-1440)
# Messages = true              # Textnachrichten (false: eine Nachricht an eine Station wird verworfen, nicht aufs Modul gesendet), auch die an eine Sprechgruppe
# MessageFormat = motorola     # eines Textes von M17 an ein Funkgerät, dessen Format nicht bekannt ist: motorola oder standard
# TranslateMessages = true     # ein Text zwischen Funkgeräten mit verschiedenen Formaten in dem des gerufenen (false: immer so, wie er gesendet wurde)
# Format1234567 = motorola     # was das Funkgerät mit dieser ID liest: motorola oder standard
```

**Mit privaten Rufen ist ein M17-Client, dessen Ziel das Rufzeichen einer Station ist, nicht auf seinem Modul zu hören.** Das gilt für fast jedes Ziel mit einer Ziffer darin, `TG262` und `YSF001 A` ebenso wie `N0CALL`: Die Aussendung geht an die Station dieses Namens oder, wenn es keine gibt, nirgendwohin (ebenso eine Textnachricht). Nur `@ALL`, `ECHO`, `PARROT`, Reflektor-Adressen (`URF999 B`, `M17-XXX B`, `XLX999 C`, `DCS001 C`, `XRF001 B`, `REF001C`) und Wörter ohne Ziffer bleiben auf dem Modul. Ein Funkgerät oder eine App, die an den Reflektor als `URF999 B` oder an `@ALL` sendet, ist nicht betroffen. Ein Name aus 8 oder 9 Zeichen ohne Zusatz (`N0CALLAB`) lässt sich von M17 aus nicht rufen und wird verworfen, weil von einem Rufzeichen nur 7 Zeichen behalten werden.

| Anrufer | Gerufen | Sprache | Textnachricht |
|---|---|---|---|
| DMR (`[MMDVM]`) | DMR (`[MMDVM]`) | ja | ja |
| DMR (`[MMDVM]`) | M17 | ja | ja |
| M17 | DMR (`[MMDVM]`) | ja | ja |
| M17 | M17 | ja | ja |
| DMR (`[MMDVM]`), M17 | DMR-Netz (`[MMDVMClient]` oder `[OpenBridge]` mit `PrivateCalls`) | ja | ja |
| DMR-Netz (`[MMDVMClient]` oder `[OpenBridge]` mit `PrivateCalls`) | DMR (`[MMDVM]`), M17 | ja | ja |
| DMR, M17 | ein [Dienst](#dienste), in beide Richtungen | mit `voice` | mit `text` |

Stationen an anderen Protokollen und Anbindungen (D-Star, YSF, Kopplungen, Plugins, die es nicht unterstützen) rufen nicht und werden nicht gerufen. Eine DMR-Station tastet einen privaten Ruf an die ID der anderen Station (Sprechgruppen und die Kommandos 4000 bis 4026 gelten wie sonst); eine M17-Station sendet an ihr Rufzeichen, mit oder ohne Zusatz (`N0CALL` erreicht `N0CALL-P`).

- **Dienste zuerst**: Eine Nummer oder ein Name eines [Dienstes](#dienste) und die `Numbers` von `[APRS]` gehen jeder Station vor, auch einer mit dieser ID.
- **Station finden**: Jede angenommene Aussendung eines Hotspots oder M17-Clients dieses Reflektors (auch ein Gruppenruf oder ein Kommando) merkt sich für `LocationTimeout` Minuten, wo die Station ist. Ein Hotspot, der sich mit der ID (oder der ID und zwei Ziffern mehr; Repeater mit 6-stelliger ID nicht) angemeldet hat, wird auch ohne gehört worden zu sein gefunden. Die Suche geht in dieser Reihenfolge. Eine ID: ein laufendes Gespräch oder wo diese ID zuletzt gehört wurde, dann ein darunter angemeldeter Hotspot, dann der M17-Client, dessen Rufzeichen die ID-Datenbank dazu nennt. Ein Rufzeichen: ein laufendes Gespräch oder wo es zuletzt gehört wurde, dann der M17-Client dieses Namens (sonst dasselbe Rufzeichen mit anderem Zusatz), dann die zuletzt darunter gehörte DMR-ID, dann der Hotspot der ID, die die Datenbank dazu nennt. Eine so nicht gefundene Station wird auf den Verbindungen zu DMR-Netzen mit `PrivateCalls` gesucht, siehe [unten](#über-ein-dmr-netz). Ohne Treffer wird der Ruf verworfen.
- **Anrufer**: DMR zu M17 braucht das Rufzeichen des Anrufers in der ID-Datenbank, M17 zu DMR seine DMR-ID dort. `FallbackDmrId` wird nicht benutzt. Eine Station auf der Blacklist oder ein M17-Client im Nur-Hören-Modus ruft nicht, `BlockProtocols` gilt zwischen den Protokollen.
- **Antworten**: `ReplyTimeout` Minuten nach einem Ruf geht die Antwort der anderen Station den Weg des Rufs zurück (derselbe Client und Slot), egal wo sie seitdem gehört wurden. Weitere Rufe des Anrufers gehen bis `ReplyTimeout` Minuten nach der letzten Antwort der anderen Station (ohne Antwort: nach dem ersten Ruf) an dieselbe Stelle, danach dorthin, wo sie zuletzt gehört wurde.
- **Besetzt**: Ein Zeitschlitz eines Hotspots oder ein M17-Client als Ganzes trägt einen Ruf zur Zeit. Ein Ruf auf einen Slot, auf dem ein anderer Ruf läuft oder vor weniger als 5 s endete, wird verworfen, nicht eingereiht. Die Antwort des Gesprächspartners wartet diese 5 s nicht ab, nur bis das eigene Senden des gerufenen Clients beendet ist. Das eigene Tasten des Anrufers bekommt seinen Slot immer.
- **Audio**: Ein Ruf wird in einem privaten Kanal des Transcoders codiert (`Channels` davon, je einer pro Ruf; [tcd/README.de.md](../tcd/README.de.md#private-rufe)), der ihn auch auf den Pegel aller anderen Rufe bringt. Die Rufe eines Gesprächs behalten den Kanal des ersten bis `ReplyTimeout` Minuten nach dem letzten; ein neues Gespräch nimmt den ersten freien Kanal, den kein anderes behält. Reserviert ist keiner: Sind alle behalten, wird der am längsten unbenutzte genommen, und ein Ruf, dessen eigener Kanal besetzt ist, nimmt einen anderen. Codiert wird nur, was die gerufene Seite braucht; das Log sagt `transcoded DMR to M17`, oder `through tcd, level only`, wenn beide Seiten denselben Codec haben. Ohne tcd oder ohne freien Kanal gehen DMR zu DMR und M17 zu M17 direkt und ohne AGC durch (`without transcoder`), DMR zu M17 und M17 zu DMR werden verworfen. Ein hängender tcd wird nach bis zu 20 s aufgegeben; ein Ruf, der in dieser Zeit beginnt, kann stumm sein. `MaxTx` beendet einen Durchgang wie [`[Modules] MaxTx`](#begrenzung-der-sendezeit).
- **Textnachrichten zwischen DMR-Stationen**: Eine Nachricht geht so an das gerufene Funkgerät, wie sie gesendet wurde (von ihren Präambeln nur die erste, ein Hotspot macht daraus eigene), und ebenso dessen Bestätigung zurück an den Absender; urfd sieht nur nach, welche Art Nachricht es ist, für das Log. Für das Finden der Station, Antworten und besetzte Slots gelten die Regeln eines Rufs; eine wegen besetztem Slot verworfene Nachricht wird nicht aufgehoben, das sendende Funkgerät wiederholt sie oder zeigt sie als nicht zugestellt. Andere Daten zwischen zwei Funkgeräten (etwa Positionen) gehen denselben Weg. Das Log nennt die Art vor der Zahl der Blöcke (`..., position, 2 blocks, delivered`): `text`, `position` (Motorolas Standortdienst, UDP-Port 4001), `registration` (die Anmeldung eines Funkgeräts bei diesem Dienst, Port 4005), `response` (eine Bestätigung), `damaged` (Blöcke fehlen oder eine Prüfsumme stimmt nicht; das Funkgerät sendet sie meist noch einmal) oder `data`. Steuerblöcke nicht, bis auf die Präambel, die das Funkgerät aufweckt: Manche von ihnen sperren ein Funkgerät.
- **Funkgeräte mit verschiedenen Formaten**: Motorolas Format (UDP-Port 4007) und das des DMR-Standards (UDP-Port 5016) liest nicht jedes Funkgerät. Ein Text an ein Funkgerät an diesem Reflektor (Hotspot, Repeater, Plugin), dessen Format bekannt und nicht das des Absenders ist, wird ganz empfangen, übersetzt und wie ein Text von M17 gesendet, siehe unten; das Log sagt `..., text, motorola to standard, delivered, the radio confirmed it`. Das Funkgerät des Absenders bekommt seine Bestätigung von urfd: **Sie heißt, dass der Reflektor die Nachricht angenommen hat, nicht, dass das gerufene Funkgerät sie empfangen hat**. Auch Hyteras eigenes Format (HDAP, nach der Beschreibung des [OK-DMR-Projekts](https://github.com/OK-DMR)) wird gelesen, und geschrieben nur an ein Funkgerät, das es benutzt hat, an die Ports seines Textes: Im Log steht dann `hytera`. Einen beschädigten Text fordert urfd beim Funkgerät noch einmal an. Alles andere geht so weiter, wie es gesendet wurde: an ein Funkgerät mit demselben Format oder wenn eines der beiden nicht bekannt ist (**ein Funkgerät, das noch niemand kennt, bekommt die Nachricht unverändert**, und sein eigener erster Text geht unverändert weiter), an ein DMR-Netz, in einem anderen Format, und alles, was kein Text ist. `TranslateMessages = false` schaltet die Übersetzung ab.
- **Das Format eines Funkgeräts** ist das seines eigenen letzten Textes, gleich an wen er ging. Eines, das noch keinen geschrieben hat, sich aber bei einem Motorola-Dienst anmeldet (UDP-Port 4005), gilt als `motorola`. Das bleibt gemerkt, bis urfd endet, für die 10.000 Funkgeräte, die zuletzt geschrieben oder sich angemeldet haben. `Format<ID> = motorola` oder `standard` legt es für ein Funkgerät fest, gleich was es selbst schreibt, und gilt auch nach einem Neustart und vor seinem ersten Text.
- **Textnachrichten von DMR zu M17**: urfd liest Motorolas Format (UDP-Port 4007), das des DMR-Standards (UDP-Port 5016) und Hyteras eigenes (HDAP, auf jedem Port) und sendet den Text an den M17-Client, einen längeren, als ein M17-Paket fasst (821 Byte), in mehreren. Das Funkgerät auf eines davon einstellen; ein anderes Format wird verworfen, das Log nennt SAP, DPF und Port. Das Funkgerät bekommt die Bestätigungen, die es verlangt, sobald der Text an den M17-Client gegangen ist: **Für den Absender heißt das, dass der Reflektor die Nachricht angenommen hat, nicht, dass die M17-Station sie empfangen oder gelesen hat**, M17 kennt keine Bestätigung. Für eine verworfene Nachricht gibt es keine. Eine beschädigte fordert urfd beim Funkgerät noch einmal an. Derselbe Text an dieselbe Station innerhalb von 30 s wird bestätigt, aber nicht ein zweites Mal zugestellt, das Log vermerkt es.
- **Textnachrichten von M17 zu DMR**: Das Funkgerät bekommt den Text in seinem Format wie oben, und wenn das nicht bekannt ist, in `MessageFormat`: `motorola` oder `standard`. Ein Text von mehr als 140 Zeichen geht in Teilen hinaus. Ein Teil, den das Funkgerät nicht bestätigt, wird dreimal gesendet, im Abstand von 5 s, und die Teile dahinter gehen nicht mehr hinaus. Im Log steht danach `delivered, the radio confirmed it` oder `sent 3 times, the radio did not confirm it`, bei einem Text in Teilen mit dem, bei dem es endete (`part 2 of 3 sent 3 times, ...`); der M17-Absender erfährt es nicht. Der Zeitschlitz ist bis zum Ende belegt, weitere Texte derselben Station an dasselbe Funkgerät warten (bis zu 8), ebenso der einer anderen oder während ein Ruf den Zeitschlitz hat, höchstens 60 s (`dropped: busy for 60 s`). Ein Ruf wird als besetzt verworfen, auch einer derselben Station. Texte eines [Dienstes](SERVICES.de.md) warten genauso. Spricht die gerufene Station selbst, wird der Rest verworfen. Von den Paketen von M17 gehen nur Textnachrichten an ein Funkgerät.
- **Texte an eine Sprechgruppe**: Ein Text, den ein Funkgerät an einem Hotspot an eine Sprechgruppe sendet, geht an jeden anderen Hotspot auf dem Modul, dort auf dessen Zeitschlitz und Sprechgruppe, im Format des Absenders. Er verbindet kein Modul: Der Hotspot muss schon darauf sein. Er wartet bis zu 60 s auf einen freien Zeitschlitz, niemand bestätigt ihn, und ein Sprachruf, der währenddessen beginnt, kommt an diesem Hotspot bis zu 3 s später an. `[Access]` und `BlockProtocols` gelten wie für einen Ruf. Übertragen werden nur Texte, keine Positionen oder anderen Daten, und nichts geht an ein DMR-Netz oder M17 oder kommt von dort. Im Log stehen Absender, Sprechgruppe, Modul und Länge.
- **Verschlüsselung**: Verschlüsselte DMR-Rufe und -Nachrichten werden nicht übertragen. Bei einem Ruf wird es nicht bemerkt, wenn dem Header das Privacy-Bit fehlt und der PI-Header verloren geht; ein Ruf, dessen Header verloren ging, beginnt 60 ms später. Eine verschlüsselte Nachricht wird nicht bemerkt, wenn ihr erster Header den zweiten, in dem es steht, nicht ankündigt: MMDVMHost gibt diesen zweiten Header nicht weiter.
- **Nur im Log zu sehen**: Es nennt beide Stationen jedes privaten Rufs und jeder privaten Nachricht, mit Beginn, Ende, Kanal (`P1`), Protokollen (eine Verbindung zu einem DMR-Netz mit ihrem Namen, `MMDVMClient.<Name>` oder `OpenBridge`), der Art und Länge einer Nachricht und dem Grund eines Verwerfens (`delivered` allein heißt an den Hotspot oder Client übergeben, nicht von der Station gelesen), und zeigt damit jedem mit Zugang zum Log oder zur Admin-Seite, wer wen gerufen hat. Was von einem nicht verbundenen oder angemeldeten Client kommt, bekommt einmal pro Stunde eine Zeile. Der Text einer privaten Nachricht und eine Position stehen nie darin, der Text einer Nachricht an `@ALL` schon. Keine Last-Heard-Liste, kein Dashboard, kein WebSocket und kein Admin-Status zeigt private Rufe und Nachrichten.
- **Neu laden**: Ein SIGHUP setzt alles außer `Channels` ein; das wird gelesen, wenn private Rufe zum ersten Mal eingeschaltet werden (Start oder Reload), und bleibt dann; Ausschalten beendet laufende Rufe und vergisst, wo die Stationen waren, nicht die Formate ihrer Funkgeräte.

### Über ein DMR-Netz

Mit `PrivateCalls = true` trägt eine [`[MMDVMClient]`](#mmdvmclient)-Verbindung oder die [`[OpenBridge]`](#openbridge)-Verbindung private Rufe und Textnachrichten in ihr Netz und von dort. Ein benannter Abschnitt nimmt den Schlüssel aus `[MMDVMClient]`. Ob das Netz private Rufe zu und von einem Hotspot oder über eine OpenBridge-Verbindung weiterleitet, entscheidet das Netz; trägt der andere Server keine, geht ein Ruf hinaus und niemand hört ihn.

- **Hinaus**: Eine Station, die auf diesem Reflektor nicht gefunden wird, wird über die Verbindung gerufen, auf der sie zuletzt gehört wurde (auch in einem Gruppenruf), auf diesem Zeitschlitz. Eine auf keiner gehörte wird über die erste Verbindung gerufen, die steht und `PrivateCalls` hat: die MMDVMClient-Verbindungen in der Reihenfolge der Abschnitte, auf TS2, dann OpenBridge. `PrivateIds` und `PrivateCalls = in` ändern das, siehe unten. Die gerufene Station braucht eine DMR-ID: die gewählte oder die, die die ID-Datenbank zum Rufzeichen nennt. Ob das Netz die Station kennt, kann das Log nicht sagen.
- **Mehrere Netze**: Ein Ruf geht über eine Verbindung hinaus, nie über eine zweite, wenn niemand antwortet. Dienstnummern (BrandMeister: 9990 Papagei; in Deutschland 262993 Textdienste, `help` listet sie auf, 262994 an Pager im DAPNET, 262997 Papagei, 262999 APRS) kennt nur ihr eigenes Netz, und urfd weiß nicht, welches das ist. Zwei Schlüssel in `[MMDVMClient]`, `[MMDVMClient.<Name>]` und `[OpenBridge]` legen es fest:

  ```ini
  [MMDVMClient.50]                    # BrandMeister
  PrivateIds = 262993,262994,9990,262*
  [MMDVMClient.tgif]
  MasterAddress = tgif.example.net
  PrivateCalls = in                   # Rufe von dort und zu Stationen, die dort gehört wurden
  ```

  - `PrivateIds` mit einer ganzen ID: Rufe und Nachrichten an sie gehen immer über diese Verbindung, egal was urfd gehört hat und auch, wenn eine Station hier die ID hat. Steht die Verbindung nicht, werden sie verworfen und gehen in kein anderes Netz. Ist ihr TS2 belegt, gehen sie auf ihrem TS1 hinaus, sonst auf einem Zeitschlitz einer anderen Verbindung zum selben Netz (`Network`), die die ID auch in ihren `PrivateIds` hat; der Zeitschlitz, den die beiden zuletzt hatten, kommt zuerst, wenn er frei ist. Ein Text, der wartet, nimmt den ersten davon, der frei wird.
  - Die 262999 gehört nur ohne `[APRS] Numbers = 262999` als ganze ID in `PrivateIds`. Mit ihr nimmt urfd Anmeldungen und Positionen selbst an, siehe [Positionen von DMR-Funkgeräten](#positionen-von-dmr-funkgeräten); der Eintrag sagt dann nur, wohin die anderen Texte an die Nummer gehen.
  - `PrivateIds` mit einem Muster, `?` für eine Ziffer und `*` am Ende für beliebig viele (`262???` hat sechs Ziffern, `262*` beginnt mit 262): nur für IDs, die nirgends gehört wurden. Sie gehen über diese Verbindung oder, solange sie nicht steht, nirgendwohin.
  - Eine ID in mehreren Verbindungen: Eine ganze ID geht vor einem Muster, dann das Muster mit mehr Ziffern, dann die erste Verbindung, die steht.
  - `PrivateCalls = in`: Eine nirgends bekannte ID geht nicht über diese Verbindung, außer sie steht in deren `PrivateIds`.
  - Eine benannte Verbindung nimmt `PrivateIds` aus `[MMDVMClient]`, wenn sie im selben Netz ist. Beide Schlüssel ändert auch ein Neuladen.
- **Herein**: Ein privater Ruf aus dem Netz geht an eine Station dieses Reflektors, gefunden wie oben, oder nirgendwohin (`not reachable`). Er kommt nie auf ein Modul, egal an welche ID: Die Nummer einer zugeordneten Sprechgruppe und die Kommandos 4000 bis 4026 bewirken nichts. Einer, der nicht übertragen wird, wird auf einer FreeDMR-Verbindung gequencht. Er geht auch nie weiter in ein Netz, auch nicht in ein anderes.
- **Zeitschlitz** (MMDVMClient): Ein hinausgehender Ruf hat seinen Zeitschlitz der Verbindung bis 5 s nach seinem Ende. So lange geht kein Gruppenruf auf diesem Slot hinaus, ein dann noch laufender folgt danach. Während ein Gruppenruf dort hinausgeht und 5 s danach wird ein privater Ruf als besetzt verworfen. Ein Ruf vom Master bekommt seinen Slot jederzeit und beendet den privaten Ruf, der dort hinausgeht; ein privater Ruf vom Master, der verworfen wird (`not reachable`), nicht. OpenBridge hat keine Zeitschlitze: Beliebig viele private Rufe laufen gleichzeitig, neben den Gruppenrufen.
- **Verbindung weg**: Fällt sie aus oder schaltet ein Neuladen `PrivateCalls` ab, enden die Rufe darüber. Jedes Neuladen meldet die MMDVMClient-Verbindungen neu an und beendet damit auch ihre Rufe, die über OpenBridge laufen weiter. Eine FreeDMR-Verbindung ist weg, wenn 60 s nichts kam oder die andere Seite sie gestunnt hat, eine klassische hat kein Lebenszeichen und gilt als stehend. Ein FreeDMR-Server kann einen einzelnen Ruf mit seinem Source Quench beenden.
- **Textnachrichten** gehen nach den Regeln oben über eine solche Verbindung, wenn `[Private] Messages` an ist: zwischen einem Hotspot und dem Netz unverändert (ins Netz mit allen Präambeln, zu einem Hotspot mit einer), eine aus dem Netz an ein hiesiges Funkgerät mit einem anderen Format aber übersetzt wie [oben](#private-rufe), zwischen dem Netz und einer M17-Station als Text, mit den Bestätigungen und bis zu drei Versuchen wie bei einem Funkgerät am Hotspot. `delivered` allein heißt an das Netz übergeben. Auf einer MMDVMClient-Verbindung belegt eine Nachricht den Zeitschlitz wie ein Ruf, und ein Text von M17 oder einem Dienst wartet bis zu 60 s auf einen freien. Während er auf seine Bestätigung wartet, überlässt er den Zeitschlitz 5 s nach jedem Versuch anderen Rufen; hat ihn einer, wenn der nächste Versuch fällig ist, wartet auch der bis zu 60 s. Über OpenBridge laufen beliebig viele Nachrichten gleichzeitig. Eine Nachricht, die nicht übertragen wird, wird auf einer FreeDMR-Verbindung gequencht, und eine, die der FreeDMR-Server quencht, endet mit einer Zeile. Fällt die Verbindung aus, wird eine laufende Nachricht mit einer Zeile verworfen.

## Dienste

Einem eigenen Programm kann man schreiben und es anrufen wie eine Station; es kann Rundsprüche auf einem Modul senden, eines mithören oder entscheiden, wer hereindarf. Es verbindet sich mit urfds [WebSocket](#websocket) und darf, was sein Abschnitt erlaubt:

```ini
[Service.echo]
Token = 0123456789abcdef0123456789abcdef   # mindestens 16 Zeichen
Allow = text,voice             # text, voice, announce, listen, position, access, credentials
Numbers = 9990100              # die DMR-IDs, unter denen es antwortet
Name = TEXTBOT                 # sein Name für M17
```

`text` und `voice` brauchen `[Private] Enable = true`; `Channels` sollte mindestens um eins größer sein als die Zahl der gleichzeitigen Anrufe. Alle Schlüssel, die Nachrichten und der erste Dienst in fünf Minuten: [docs/SERVICES.de.md](SERVICES.de.md). Fertige Beispiele: [docs/examples](examples/README.de.md).

Wer Anrufe oder ein Modul aufnimmt oder verschriftlicht, muss es den Anrufern oder Nutzern sagen.

## Zugangsregeln

Regeln sagen, wer hören und sprechen darf, in welcher Betriebsart, auf welchem Modul und bis wann. Ohne den Abschnitt darf es jeder, soweit Whitelist, Blacklist und `Protocols<M>` es zulassen.

```ini
[Access]
Default = allow                # wenn keine Regel passt: allow, listen (nur hören) oder deny
Rule1 = *; modules=S; listen=no
Rule2 = N0CALL; modules=S; until=2030-01-10T18:00
```

Weitere Regeln können aus einer Datenbank kommen, und ein Dienst kann im laufenden Betrieb entscheiden. In einem Funkgerät lässt sich jede DMR-ID einstellen, und D-Star, YSF und M17 haben kein Passwort: Eine Regel allein macht ein Modul nicht sicher. Alles dazu: [docs/ACCESS.de.md](ACCESS.de.md).

## Protokolle sperren

`BlockProtocols` hält Audio der genannten Protokolle von einer Verbindung fern, in beide Richtungen. Es wirkt bei MMDVM, MMDVMClient, OpenBridge, SvxReflector, SVXServer, DCSClient, DExtraClient, DPlusClient und YSFClient. Eine Client-Anbindung schickt ihr eigenes Audio nie zurück (z.B. schickt MMDVMClient BrandMeisters Audio nie zurück an BrandMeister).

Protokollnamen (durch Komma getrennt): `MMDVM`, `MMDVMClient` (jede Verbindung) oder der Name einer Verbindung (`MMDVMClient.TGIF`, `MMDVMClient1` bis `MMDVMClient9`), `OpenBridge`, `SvxReflector`, `SVX` oder `SVXServer`, `DExtra`, `DExtraClient`, `DPlus`, `DPlusClient`, `DCS`, `DCSClient`, `DMRPlus`, `YSF`, `YSFClient`, `M17`, `NXDN`, `P25`, `USRP`, `URF`, `XLXPeer`, `G3`, `Service` ([Dienste](#dienste)) und der Name eines geladenen [Plugins](#plugins). Die Admin-Seite sperrt und entsperrt Paare im laufenden Betrieb (nicht über einen Neustart behalten; „Reset to Config Default“ stellt die INI-Einstellungen wieder her).

## Reflektor-Kopplung

urfd koppelt sich mit URF-, XLX-, DCS- und M17-Reflektoren (mrefd), die in `urfd.interlink` stehen. Nur die dort genannten Reflektoren dürfen koppeln; beide Seiten müssen einander eintragen. Hostnamen werden beim Laden aufgelöst.

```
# urfd.interlink
# Format: <Callsign> <Address> <Modules> [Port] [Protocol]
URF270 urf270.example.com EF
XLX269 xlx269.example.com A
DCS002 dcs002.xreflector.net S             # native DCS protocol (default)
DCS002 dcs002.xreflector.net S XLX         # XLX protocol instead
M17-QQQ m17-qqq.example.com AB             # mrefd >= 1.0 (port 17000)
M17-QQQL m17-qqq.example.com AB            # legacy mrefd < 1.0
M17-QQQ AB                                 # mrefd, address from the Ham-DHT
```

| Art | Präfix | Standard-Port | Protokoll | Voraussetzung |
|-----|--------|---------------|-----------|---------------|
| URF-Partner | `URF` | 10017 | URF nativ | - |
| XLX-Partner | `XLX` | 10002 | XLX | `[XLXPeer] Enable = true` |
| DCS-Partner | `DCS` | 30051 | DCS nativ | - |
| DCS-Partner (XLX) | `DCS` + `XLX` | 10002 | XLX | `[XLXPeer] Enable = true` |
| M17-Partner (mrefd) | `M17-` | 17000 | M17-Interlink | `[M17] Callsign = M17-XXX` |
| M17-Partner (altes mrefd < 1.0) | `M17-…L` | 17000 | M17-Interlink | `[M17] Callsign = M17-XXX` |

Das Protokollfeld gibt es nur für DCS-Einträge. Mit eingeschalteter [Ham-DHT](#ham-dht) lassen sich URF-Partner auch über sie finden (ohne Adresse).

```ini
# urfd.ini
[XLXPeer]
Enable = true               # required for XLX peers and DCS peers with XLX protocol
Port = 10002
# Callsign = XLX999         # optional: callsign for XLX peering

[DCS]
Port = 30051
# Callsign = DCS999         # optional: callsign for native DCS peering

[M17]
# Callsign = M17-XXX        # required for mrefd peers; unique, it is published in the Ham-DHT

[URF]
# InterlinkVersion = 4      # 4 (default) or 3 for legacy mode
```

**URF-Interlink-Version**: urfd meldet 4 und ergänzt den Stream-Header für Partner, die ebenfalls 4 melden, um META-Typ und CAN von M17, so bleibt GNSS über gekoppelte Reflektoren GNSS; Partner, die 3 melden (andere urfd-Forks), bekommen den alten Header. `InterlinkVersion = 3` meldet 3 und sendet die Erweiterung nie.

**mrefd**: M17-Einträge brauchen dieselben Module auf beiden Seiten und das `[M17] Callsign` dieses Reflektors in der `mrefd.interlink` des mrefd. Ein Eintrag nur mit den Modulen (`M17-XXX AB`) nimmt Adresse, Port und Alt-Status aus dem Ham-DHT-Dokument des mrefd; urfd veröffentlicht sein eigenes dort in mrefds Format, so kann ein mrefd diesen Reflektor genauso eintragen. Einen Bezeichner wählen, den kein anderer M17-Reflektor nutzt. Verbindung, Keepalive, Sprache und Packet-Daten folgen mrefd: Daten an ein mrefd >= 1.0 tragen das Modul als zusätzliches Byte, ein altes wird als `M17-XXX <Modul>` adressiert und bekommt keine Packet-Daten. Ein Stream von einem mrefd wird nicht an ein anderes weitergegeben. Gekoppelte mrefds erscheinen als M17-Partner.

## Echo-Modul

Ein Papagei: Was auf dem Modul gesprochen wird, wird nach 3 Sekunden Stille wiedergegeben.

```ini
[Modules]
Modules = AFSZ

[Echo]
Enable = true
Module = Z
```

M17-Clients erreichen es von jedem Modul aus, indem sie an `PARROT`, `/PARROT` oder `ECHO` senden, siehe [M17](#m17).

## Plugins

Ein Protokoll kann auch aus einer Shared Object kommen, die urfd beim Start lädt, für eines, das nicht zu diesem Repository gehört. `[Plugins]` nennt die Dateien, je eine `Load`-Zeile:

```ini
[Plugins]
Load = /usr/local/lib/urfd/myproto.so
```

Ein Plugin ist C++, gebaut gegen diesen Quellbaum (siehe [reflector/Plugin.h](../reflector/Plugin.h)): Sein Protokoll ist ein `CProtocol` wie die eingebauten und nutzt die Klassen und Globals von urfd, die das Programm `urfd` exportiert. Es passt nur zu dem urfd, für den es gebaut wurde: urfd vergleicht Version, Build-Optionen (`DHT`, `debug`) und die Größe seiner Hauptklassen und lehnt ein aus anderen Quellen gebautes Plugin ab, also die Plugins bei jedem urfd-Update neu bauen.

- **Einstellungen**: Ein Plugin namens `Foo` liest den Abschnitt `[Foo]` der `urfd.ini`, bei jedem Start und Neuladen. `inicheck` vermerkt Plugin-Abschnitte nur.
- **Routing**: `Foo` ist ein Protokollname in jedem `BlockProtocols`, `Protocols<M>` und den Admin-Befehlen `block`/`unblock`; seine Clients gehen durch den Gatekeeper wie die anderen.
- **Admin-Socket**: Seine eigenen Befehle gehen per Name oder als `{"cmd": "plugin", "name": "Foo", "command": "...", ...}`; `status` listet die Plugins mit dem, was sie hinzufügen, `tg_list` ihre Module.
- **Dashboard**: Jedes Plugin beschreibt seine Abschnitte in der Antwort auf `status`, und die Admin-Seite zeichnet sie, siehe [docs/PLUGINS.md](PLUGINS.md).
- **Logins**: Es kann seine Logins unter einem eigenen Dienstnamen in der [Zugangsdatenbank](#zugangsdatenbank) halten.
- **Bauen**: Den Quelltext des Plugins nach `plugins/<Name>/` legen (mit einem `Makefile`, das `URFD=` nimmt), z.B. als `git clone` seines Repositorys; git ignoriert ihn dort. Das Docker-Image baut es mit urfd nach `/usr/local/lib/urfd/`; nativ tun `make plugins` und `sudo make plugins-install` in `reflector/` dasselbe. `setup.sh update` holt jedes Plugin-Verzeichnis, das ein git-Klon ist (auch in `tcd/plugins/`), vor dem Bauen neu. Siehe [plugins/README.md](../plugins/README.md).

## Admin-Schnittstelle

Verwaltung im laufenden Betrieb über die Admin-Seite des Dashboards, die sich über den [WebSocket](#websocket) anmeldet, und über einen JSON-Socket für Scripte. Sie läuft in einem eigenen Thread; jede Socket-Verbindung bekommt einen eigenen Thread mit 5 s Leerlauf-Timeout, so blockiert ein hängender Client nichts.

```ini
[Admin]
Enable = true
Port = 10101
User = admin                      # optional: without it the password alone logs in
Password = yoursecretpassword
# BindingAddress = 127.0.0.1      # default: loopback only
```

Die Admin-Seite (π in der Fußzeile des Dashboards oder `?show=admin`, sichtbar mit `[Admin] Enable = true` und `[Dashboard] Admin = true`; ohne Letzteres ist nur der Socket offen) meldet sich mit `[Admin] User` und `Password` an (ohne `User` mit dem Passwort allein). Die Anmeldung ist ein Token für diesen Browser-Tab, gültig bis eine Stunde nach seinem letzten Befehl; ein Neuladen behält ihn. Ein falscher Benutzer oder ein falsches Passwort pausiert Anmeldungen von dieser Adresse (2 s, verdoppelt bis 5 min). Das Dashboard bewahrt keine Kopie des Passworts auf.

**Was sie kann:**
- **Sprechgruppen**: TGs im laufenden Betrieb mit Timeout hinzufügen und entfernen, auch sekundäre (nur Empfang); mit BrandMeister-API-Schlüssel werden sie bei BrandMeister als statisch angemeldet, ohne aktiviert sie ein **Kerchunk**
- **Protokollsperren**: Protokollpaare im laufenden Betrieb sperren und entsperren (beim Neustart zurückgesetzt)
- **Zugangslisten** (Access lists): Rufzeichen mit optionaler Notiz in White- und Blacklist eintragen oder entfernen (`*` allein nur in der Datei); siehe [White- und Blacklist](#white--und-blacklist)
- **D-Star- und YSF-Verbindungen**: DCS-, DExtra-, DPlus- und YSF-Reflektorverbindungen hinzufügen und entfernen
- **MMDVM-Server und SVXServer**: Benutzer, TG-Zuordnungen und verbundene Knoten (DMR-ID, Frequenzen, Standort, Software)
- **Neu verbinden**: MMDVMClient, SvxReflector und die Client-Anbindungen
- **Dienste** (Services): welche verbunden sind und was sie dürfen; **Stop** beendet Durchsage und Anrufe eines Dienstes
- **Zugangsregeln** (Access rules): woher sie kommen, wie viele es sind, welche Zeilen wegblieben; nicht, um wen es geht
- **APRS**: der Standard und die Einstellungen einzelner Stationen für [Positionen von DMR-Funkgeräten](#positionen-von-dmr-funkgeräten)
- **Transcoder**: Verbindung, Codec, Paketzähler und Laufzeit je Modul
- **Log**: die letzten 2000 Zeilen, die neuen alle 10 s geholt, mit einer Suche, die nur die Zeilen mit ihrem Text zeigt; Zeilen nach Art eingefärbt (Fehler, abgewiesen, Warnungen, Anmeldungen, Abmeldungen, Aussendungen, Admin), die Legende zeigt die Anzahl und filtert nach einer Art; **Last heard leeren**

<img src="images/dashboard-admin-services.png" alt="Die Admin-Seite mit Diensten, Zugangsregeln und APRS">

**Socket-Protokoll**: zeilenweises JSON über TCP. Zuerst anmelden, dann Befehle mit dem zurückgegebenen Token schicken:
```json
{"cmd": "auth", "user": "admin", "password": "..."}
{"cmd": "tg_add", "token": "...", "protocol": "mmdvm", "tg": 26207, "module": "S", "ts": 1, "ttl": 900}
{"cmd": "tg_remove", "token": "...", "protocol": "mmdvm", "tg": 26207}
{"cmd": "tg_list", "token": "..."}
{"cmd": "kerchunk", "token": "...", "tg": 26207}
{"cmd": "tc_stats", "token": "..."}
{"cmd": "reconnect", "token": "...", "protocol": "mmdvm"}
{"cmd": "log", "token": "...", "lines": 50, "since": 1234}   # answer: lines, seq, start (when urfd started); since (optional): the seq of an earlier answer, only the lines after it
{"cmd": "status", "token": "..."}
{"cmd": "block", "token": "...", "a": "SVX", "b": "MMDVM"}
{"cmd": "unblock", "token": "...", "a": "SVX", "b": "MMDVM"}
{"cmd": "block_reset", "token": "..."}
{"cmd": "clear_users", "token": "..."}
{"cmd": "whitelist_list", "token": "..."}
{"cmd": "whitelist_add", "token": "...", "callsign": "DL*", "note": "optional"}
{"cmd": "whitelist_remove", "token": "...", "callsign": "DL*"}
{"cmd": "blacklist_list", "token": "..."}
{"cmd": "blacklist_add", "token": "...", "callsign": "N0CALL", "note": "optional"}
{"cmd": "blacklist_remove", "token": "...", "callsign": "N0CALL"}
```

Die Befehle der D-Star- und YSF-Anbindungen, des MMDVM-Servers und des SVXServers stehen in ihren Abschnitten oben; die Zugangsdatenbank hat `credentials_status` und `credentials_flush`; für Dienste, Zugangsregeln und APRS siehe [docs/WEBSOCKET.md](WEBSOCKET.md#requests) (englisch).

## Zugangsdatenbank

Die Logins von `[MMDVM]` und `[SVXServer]` (und von [Plugins](#plugins), die sie nutzen) können auch aus einer Datenbank kommen, damit ein anderes Programm sie verwalten kann: SQLite, MySQL/MariaDB oder PostgreSQL. Mit `Backend = api` antwortet stattdessen ein [Dienst](#dienste). Benutzer in der `urfd.ini` gelten weiter und haben Vorrang; nur ein Benutzer, der dort nicht steht, wird nachgeschlagen, und die Antwort bleibt in einem Zwischenspeicher (`CacheTTL`, Standard 300 s; unbekannte Benutzer `NegativeTTL`, 60 s). Fällt die Datenbank aus, funktionieren zwischengespeicherte Logins weiter. Die Admin-Seite legt neue Benutzer in der Datenbank an. Passwörter stehen im Klartext, weil die Protokolle sie für ihre Challenge brauchen. Standardmäßig aus:

```ini
[Credentials]
Backend = sqlite           # ini (keine Datenbank), sqlite, mysql, postgresql oder api (ein Dienst)
Path = /usr/local/etc/urfd/credentials.db
# Host = localhost         # mysql, postgresql: Host, Port, Database, User, Password
# Table = urfd_credentials
# CacheTTL = 300
```

Tabelle, Zwischenspeicher, Bauen und die Admin-Befehle: [docs/CREDENTIALS.de.md](CREDENTIALS.de.md).

## WebSocket

Alles, was das Dashboard zeigt, kommt von hier: Clients, Peers und sprechende Stationen (mit dem Namen des Funkers aus der ID-Datenbank), sobald sie sich ändern, die Last-Heard-Liste mit Länge und Klangbericht jedes Durchgangs, die Brücken jedes Moduls (TG-Zuordnungen, Autolinks, Anbindungen) und ihre Änderungen, und der ganze Zustand, wenn sich ein Client verbindet; IP-Adressen nur maskiert, wie `[Dashboard]` es erlaubt. Die Admin-Seite schickt ihre Befehle über dieselbe Verbindung. Er lauscht auf Loopback (`127.0.0.1:10102`), und das nginx des Dashboards reicht `/ws` durch. Immer eingebaut (braucht `libwebsockets-dev`); `[WebSocket]` ist ohne `Enable`-Zeile an (`Enable = false` schaltet es aus, das Dashboard bleibt dann leer); Änderungen brauchen einen Neustart. urfd schreibt keine XML- oder JSON-Statusdatei. Nachrichten, Anfragen und Einrichtung: [docs/WEBSOCKET.md](WEBSOCKET.md) (englisch).

## Dashboard

```ini
[Dashboard]
# Motd = Scheduled maintenance on Sunday 12:00-14:00 UTC   # a banner on every page
# LastHeard = 40               # rows of the last heard list, kept for each module
# LastHeardModule = 10         # of them one module at most without a filter (0: no limit)
# Filter = true                # module keys and callsign filter on Last heard
# Links = 100                  # rows on the Links page
# Peers = 100                  # rows on the Peers page
# LinksIP = HideIP             # (default) or ShowLast1ByteOfIP ... ShowLast3ByteOfIP, ShowFullIP
# PeersIP = HideIP             # IPv6: the last 1, 2 or 3 groups of the /64 prefix
# IPMask = *                   # the character for a hidden byte
# Admin = false                # the admin page, with [Admin] Enable
```

urfd behält die letzten `LastHeard` Durchgänge jedes Moduls, so dass ein belebtes Modul (etwa eine BrandMeister-Sprechgruppe) die anderen nicht aus der Liste drängt. Last heard zeigt davon die neuesten `LastHeard`, von einem Modul höchstens `LastHeardModule`; auf ein Modul (oder ein Rufzeichen) gefiltert zeigt es alles, was urfd davon behält, und die Anzeige jedes Moduls dessen eigenen letzten Durchgang. Die Fußzeile nennt `[Names] SysopEmail` (gegen Bots verschleiert). Das Dashboard hat keine eigene JSON-API (`/json/*` antwortet 410); seine Daten stehen in den Nachrichten des WebSockets. Alte Links (`index.php?show=...`) führen zu denselben Seiten. `?show=users&module=D` öffnet Last Heard gefiltert auf Modul D (mit `Filter = true`); wer dort ein Modul wählt, hat es in der Adresse, und die Modulbuchstaben auf der Modules-Seite verlinken dorthin. Die Reflektorliste kommt aus dem XLX-Verzeichnis über das nginx des Dashboards, das 5 Minuten lang eine Kopie hält und eine ältere ausliefert, solange das Verzeichnis ausfällt; der QuadNet-Feed geht ebenfalls über nginx. Ein offen gelassener Tab lädt sich nach einem Update selbst neu.

## Konfiguration per SIGHUP neu laden

urfd liest einen großen Teil seiner Konfiguration neu, ohne Clients zu trennen:

```bash
sudo ./setup.sh reload

# von Hand, Docker: das Signal muss urfd erreichen, nicht supervisord (PID 1 startet bei SIGHUP alles neu)
docker exec urfd pkill -HUP -x urfd

# ohne Docker
sudo pkill -HUP -x urfd
```

**Per SIGHUP neu geladen:**
- TG-Zuordnungen (MMDVMClient, OpenBridge, SvxReflector, SVXServer); dynamische TGs bleiben, die MMDVMClient-Verbindungen verbinden sich neu
- `[MMDVM] DynamicTimeout`, `[YSF] VWModules`
- Whitelist, Blacklist und Interlink-Datei
- Transcodierte Module (`[Transcoder] Modules`, auch von und zu `auto`); eine tcd-Verbindung für ein nicht mehr genanntes Modul wird geschlossen
- Modulzugang je Protokoll und verborgene Sprecher (`[Modules] Protocols<M>`, `HideUnlisted`)
- `[Private]` außer `Channels`, siehe [Private Rufe](#private-rufe), und `PrivateCalls` und `PrivateIds` der MMDVMClient-Verbindungen und von OpenBridge
- Die Begrenzung der Sendezeit (`[Modules] MaxTx`, `MaxTx<M>`), ab dem nächsten Durchgang
- `[APRS]`, siehe [APRS-IS](#aprs-is)
- `[Service.<Name>]`, siehe [docs/SERVICES.de.md](SERVICES.de.md) (ein geänderter Dienst wird getrennt und meldet sich neu an), und `[Access]`, siehe [docs/ACCESS.de.md](ACCESS.de.md) (seine Tabelle wird sofort gelesen)
- Die Abschnitte der Plugins und in der Zugangsdatenbank geänderte Logins (ihr Zwischenspeicher wird geleert; `[Credentials]` selbst braucht einen Neustart)
- `[Dashboard]`, die Modulnamen (`Description<M>`) und die Metadaten des Reflektors (Sponsor, Land, URLs) für Dashboards, die sich danach verbinden; das XLX-Verzeichnis behält `DashboardUrl` bis zum Neustart

**Braucht einen Neustart:**
- Rufzeichen, Datenbank-Einstellungen (Mode, URL, RefreshMin)
- `[MMDVM]`-Sprechgruppen, -Benutzer, `FallbackDmrId` und `RequireAuth`; `[SVXServer]`-Benutzer (Benutzer lassen sich im laufenden Betrieb auf der Admin-Seite ändern)
- `[Files]` `PidPath` und `G3TerminalPath` (neue Pfade der Listen gelten per SIGHUP)
- Alle übrigen Einstellungen der Protokolle und Verbindungen (Adresse, ID, Passwort, Rufzeichen, Pegel, `BlockProtocols`, `Map`), `[CallingHome]`, `[WebSocket]`, `[DHT]` und `[Credentials]`
- Module hinzufügen oder entfernen
- Protokolle ein- oder ausschalten, Ports
- IP-Bindung
- Einstellungen der Admin-Schnittstelle
- Echo-Modul
- Port, Bindungsadresse und Passwort des Transcoders
- `[Private] Channels`, sobald private Rufe einmal eingeschaltet waren
