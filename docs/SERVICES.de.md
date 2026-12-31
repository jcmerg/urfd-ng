# Dienste: eigene Programme am Reflektor

[English](SERVICES.md) | **Deutsch**

Ein Dienst ist ein eigenes Programm, das sich mit urfd verbindet. Ein Funkgerät schreibt ihm einen
Text oder ruft es an wie eine Station, und es antwortet. Es kann auch einen Rundspruch auf einem
Modul senden oder entscheiden, wer den Reflektor benutzen darf. Das Programm läuft für sich, in jeder
Sprache, die WebSocket und JSON beherrscht. urfd legt nur fest, was es darf.

- [Der erste Dienst in fünf Minuten](#der-erste-dienst-in-fünf-minuten)
- [Einstellungen](#einstellungen), [Verbindung und Anmeldung](#verbindung-und-anmeldung)
- [Texte](#texte), [Anrufe](#anrufe), [Durchsagen](#durchsagen), [Mithören](#mithören), [Positionen](#positionen)
- [Wer ist das? Was eine Identität wert ist](#wer-ist-das-was-eine-identität-wert-ist)
- [Datenschutz und Regeln](#datenschutz-und-regeln), [anderer Rechner, TLS und Proxys](#anderer-rechner-tls-und-proxys), [Grenzen](#grenzen)
- Entscheiden, wer hereindarf: [ACCESS.de.md](ACCESS.de.md); Passwörter aus einem Programm: [CREDENTIALS.de.md](CREDENTIALS.de.md#ein-programm-statt-einer-datenbank)

## Der erste Dienst in fünf Minuten

`docs/examples/echo.py` schickt jeden Text zurück und spielt jeden Anruf wieder ab. In der `urfd.ini`:

```ini
[Private]
Enable = true

[Service.echo]
Token = 0123456789abcdef0123456789abcdef
Allow = text,voice
Numbers = 9990100
Name = TEXTBOT
```

Das Token selbst erzeugen, zum Beispiel mit `openssl rand -hex 16`. Als `Numbers` dient eine DMR-ID,
die keine Station hat. Was `[Private]` für M17-Stationen ändert, steht unter
[Private Rufe](CONFIGURATION.de.md#private-rufe).

urfd neu laden (`sudo ./setup.sh reload`) und das Programm auf demselben Rechner starten:

```bash
cd docs/examples
pip install websockets
URFD_TOKEN=0123456789abcdef0123456789abcdef python3 echo.py ws://127.0.0.1:10102/service echo
```

Ein DMR-Funkgerät an einem Hotspot des Reflektors schickt jetzt den Text `Test 1` als private
Nachricht an 9990100, ein M17-Funkgerät an `TEXTBOT`. Zurück kommt `Echo: Test 1 (N0CALL, DMR)`. Ein
privater Ruf an die Nummer wird nach dem Loslassen der Taste wieder abgespielt; das braucht einen tcd.

Die anderen Beispiele und die kleine Bibliothek, die sie alle benutzen, liegen in
[docs/examples](examples/README.de.md). Damit hat ein eigener Dienst nur ein paar Zeilen:

```python
from urfd_service import Service, main

class Hello(Service):
    def on_text(self, message):
        self.answer(message, "Hallo " + message["from"]["call"])

main(Hello)
```

## Einstellungen

Jeder Dienst hat einen Abschnitt `[Service.<Name>]`. Der Name besteht aus Buchstaben, Ziffern, `-` und
`_`; mit ihm meldet sich das Programm an. Ohne Abschnitt kann sich niemand verbinden.

| Schlüssel | Standard | Bedeutung |
|---|---|---|
| `Token` | Pflicht | das Passwort des Programms, mindestens 16 Zeichen |
| `Allow` | Pflicht | was es darf: Wörter aus der Tabelle unten, durch Komma getrennt |
| `Numbers` | | `text`, `voice`: die DMR-IDs, unter denen es antwortet. Nicht 4000 bis 4026, nicht 9990, keine zugeordnete Sprechgruppe, keine Nummer eines anderen Dienstes oder von `[APRS]` |
| `Name` | | sein Name für M17 und in Listen: 1 bis 7 Buchstaben und Ziffern, nichts, was wie ein Rufzeichen aussieht (`GATE1` tut es), nicht `ALL`, `ECHO` oder `PARROT` |
| `Links` | `false` | `text`, `voice`, `announce`: auch von und zu verbundenen Netzen und Reflektoren |
| `Rate` | `30` | Texte, die es in einer Minute senden darf (1 bis 6000) |
| `Calls` | `2` | Anrufe, die es gleichzeitig führen darf (1 bis 26) |
| `Modules` | | `announce`, `listen`: nur auf diesen Modulen; sie müssen transcodiert sein |
| `Callsign` | | `announce`: wer auf Sendung ist |

| `Allow` | Das Programm darf | Braucht |
|---|---|---|
| `text` | Textnachrichten empfangen und senden | `Numbers`, `[Private] Enable = true` |
| `voice` | private Rufe annehmen und führen | `Numbers`, `[Private] Enable = true`, einen tcd |
| `announce` | auf einem Modul senden | `Modules`, `Callsign`, einen tcd |
| `listen` | die Durchgänge eines Moduls hören | `Modules`, `Callsign` oder `Name`, einen tcd |
| `position` | die Positionen bekommen, die zu APRS-IS gehen | `[APRS] Enable = true` |
| `access` | entscheiden, wer hören und sprechen darf | [`[Access]`](ACCESS.de.md); nur ein Dienst |
| `credentials` | Passwörter prüfen | [`[Credentials]`](CREDENTIALS.de.md#ein-programm-statt-einer-datenbank); nur ein Dienst |

- Jeder Dienst braucht den WebSocket (`[WebSocket] Enable`, im Standard an).
- `inicheck` findet Fehler schon vor dem Neuladen. `Numbers`, `Name`, `Modules` oder `Callsign`,
  mit denen `Allow` nichts anfangen kann, geben eine Warnung und werden übergangen. Ein Token wird nie ausgegeben.
- **Anrufe brauchen Kanäle.** Jeder Anruf, in dem gesprochen wird, belegt einen privaten Kanal des
  Transcoders. `[Private] Channels` (Standard 8) sollte mindestens um eins größer sein als die Zahl
  der gleichzeitigen Anrufe.
- **Ein Modul nur für bestimmte Protokolle** (`Protocols<M>`) muss für `announce` und `listen` auch
  `Service` nennen. So heißen Dienste auch in `BlockProtocols`.
- **Das Rufzeichen einer Durchsage** sollte in der DMR-ID-Datenbank stehen. Sonst hören DMR-Funkgeräte
  sie mit `[MMDVM] FallbackDmrId` oder gar nicht; das Log sagt es, wenn sich das Programm anmeldet.
- **Neu laden** übernimmt alles. Ein Dienst, dessen Abschnitt geändert oder gelöscht wurde, wird
  getrennt, die anderen bleiben verbunden.

## Verbindung und Anmeldung

Das Programm öffnet einen WebSocket auf dem Port von `[WebSocket]` (10102) mit dem Pfad `/service`. In
den ersten 5 Sekunden sagt es, wer es ist:

```json
{"type": "hello", "version": 1, "service": "echo", "token": "0123456789abcdef0123456789abcdef"}
```

```json
{"type": "welcome", "version": 1, "urfd": "4.50.17", "numbers": [9990100], "allow": ["text", "voice"]}
```

Danach schicken beide Seiten Nachrichten, wenn es etwas zu sagen gibt. Jede ist ein JSON-Objekt mit
einem `type`; Audio ist binär, siehe [Anrufe](#anrufe). Unbekannte Typen und Felder übergehen, urfd
macht es ebenso.

**`ref`** ist ein eigener Wert in einer Anforderung (`send_text`, `call`, `announce_start`). In der
Antwort steht er wieder. Eine Anforderung, die nicht zu verstehen oder nicht erlaubt ist, bekommt

```json
{"type": "error", "ref": 1, "reason": "to: a DMR ID or a callsign"}
```

Meldet sich das Programm ein zweites Mal an, wird die ältere Verbindung geschlossen. Diese Gründe
nennt urfd, wenn es eine Verbindung schließt:

| Code | Grund | Bedeutung |
|---|---|---|
| 1008 | `login refused` | falscher Name (Groß- und Kleinschreibung zählt) oder falsches Token; das Log sagt, welches von beiden |
| 1008 | `too many attempts, try again later` | eine Pause nach falschem Namen oder Token: 2 s, verdoppelt bis 5 Minuten, für diese Adresse und diesen Dienst; ein Neuladen beendet sie |
| 1008 | `no hello`, `hello comes first` | 5 s lang nichts, oder zuerst etwas anderes |
| 1008 | `replaced by another login` | derselbe Dienst hat sich noch einmal angemeldet |
| 1008 | `the service was changed` | ein Neuladen hat seinen Abschnitt geändert oder gelöscht |
| 1008 | `too slow` | 512 Nachrichten warten darauf, dass das Programm sie liest |
| 1008 | `too fast` | 512 Nachrichten des Programms warten auf ihre Bearbeitung |
| 1008 | `credentials need a direct connection from this host` | ein Dienst mit `credentials` läuft auf demselben Rechner und verbindet sich direkt |
| 1007 | `no JSON object with a type`, `binary message of a wrong length` | nicht in diesem Format |
| 1009 | `message too long` | JSON mit mehr als 16 KiB oder eine Binärnachricht mit mehr als 324 Byte |

**Das Log** sagt dem Betreiber dasselbe: warum eine Anmeldung oder Verbindung abgelehnt wurde, jeden
`error`, den das Programm bekam, warum eine Durchsage nicht begann oder vorzeitig endete, und
Nachrichten eines Typs, den urfd nicht kennt. Dasselbe steht bei einem Programm einmal in der Stunde
da und nach seiner nächsten Anmeldung wieder; nie ein Token, ein Text oder eine Position:

```
Service login refused from 127.0.0.1: no section [Service.bulletin]
Service echo login refused from 127.0.0.1: wrong token
Service echo connected from 127.0.0.1 (text, voice)
Service echo: error: not allowed (Allow = announce)
```

Ein Programm sollte sich von selbst neu verbinden, urfd startet ab und zu neu. `urfd_service.py` tut
das.

## Texte

Eine Station hat geschrieben:

```json
{"type": "text", "to": 9990100, "text": "Test 1",
 "from": {"id": 1234567, "call": "N0CALL", "mode": "DMR", "via": "hotspot", "auth": "login"}}
```

| Feld | Bedeutung |
|---|---|
| `to` | die eigene Nummer, an die er ging, oder der `Name` |
| `text` | der Text |
| `from.id` | die DMR-ID, 0, wenn sie nicht bekannt ist |
| `from.call` | das Rufzeichen, leer, wenn es nicht bekannt ist |
| `from.mode` | `DMR` oder `M17` |
| `from.via` | `hotspot`, `m17`, `link` für ein verbundenes Netz oder der Name eines Plugins |
| `from.auth` | was die Identität wert ist, siehe [unten](#wer-ist-das-was-eine-identität-wert-ist) |

Das Programm schreibt:

```json
{"type": "send_text", "ref": 1, "from": 9990100, "to": 1234567, "text": "Hallo"}
```

`from` ist eine der eigenen Nummern oder der `Name`, `to` eine DMR-ID oder ein Rufzeichen. urfd findet
die Station wie bei einer [privaten Nachricht](CONFIGURATION.de.md#private-rufe) und bringt den Text in
das Format, das ihr Funkgerät liest. Zu M17 geht er immer unter dem `Name` hinaus; ein Dienst ohne
Namen kann dorthin nicht schreiben.

Auf jedes `send_text` folgt genau eine Antwort, ein `error` oder ein Ergebnis:

```json
{"type": "text_result", "ref": 1, "result": "confirmed"}
```

| `result` | Bedeutung |
|---|---|
| `confirmed` | das Funkgerät hat ihn bestätigt |
| `delivered` | übergeben; M17 und Netze bestätigen nichts |
| `unconfirmed` | dreimal gesendet, vom Funkgerät nicht bestätigt; mit `reason` |
| `failed` | nicht gesendet; `reason` sagt, warum, zum Beispiel `not reachable`, `busy for 60 s` (so lange wartet ein Text auf einen freien Zeitschlitz), `the station may not talk (Access)` |

Gut zu wissen:

- **Wiederholungen.** Derselbe Text desselben Funkgeräts innerhalb von 30 Sekunden gilt als
  Wiederholung und kommt nur einmal an. Wer zweimal kurz hintereinander `status` schickt, bekommt eine
  Antwort.
- **Mehrere auf einmal.** Mehr als 8 Texte im selben Moment an Stationen eines Protokolls können mit
  `too many messages wait` scheitern. Den nächsten erst schicken, wenn ein Ergebnis da ist.
- **`Rate`** zählt jedes `send_text`, auch ein fehlerhaftes. Darüber ist die Antwort der Fehler `rate`.
- **Nicht verbunden.** Solange das Programm weg ist, wird nichts aufgehoben. Der Text wird verworfen,
  im Log steht `service echo is not connected`.
- Ein Dienst kann einem anderen weder schreiben noch ihn anrufen.

## Anrufe

Audio sieht in beiden Richtungen gleich aus: 8000 Abtastwerte in der Sekunde, 16 Bit, Little Endian,
mono, in Stücken von 20 ms. Eine Binärnachricht hat 324 Byte: die Nummer des Anrufs (4 Byte, Little
Endian), dann 160 Abtastwerte. tcd bringt es auf die Lautstärke der anderen Gespräche und lässt es
sonst, wie es ist: ohne die Rauschunterdrückung für FM. Sein Monitor zeigt die Quelle als `PCM`.

**Eine Station ruft an.** `call_start` kommt, wenn sie schon spricht, dann ihr Audio, dann `talk_end`,
wenn sie die Taste loslässt:

```json
{"type": "call_start", "call": 7, "to": 9990100, "from": {"id": 1234567, "call": "N0CALL", "mode": "DMR", "via": "hotspot", "auth": "login"}}
{"type": "talk_end", "call": 7}
```

Jetzt darf das Programm sprechen: `talk_start`, sein Audio, `talk_end`. Dann ist wieder die Station
dran, und so weiter:

```json
{"type": "talk_start", "call": 7}
{"type": "talk_end", "call": 7}
{"type": "hangup", "call": 7}
```

**Das Programm ruft eine Station an:**

```json
{"type": "call", "ref": 2, "from": 9990100, "to": 1234567}
{"type": "call_state", "ref": 2, "state": "up", "call": 8}
```

`state` ist `up`, oder `busy` oder `unreachable` mit einem `reason`. **`up` heißt nicht, dass jemand
abgenommen hat.** Bei DMR und M17 klingelt nichts. Es heißt, dass die Station erreichbar und ihr
Zeitschlitz in diesem Moment frei ist. Vor dem eigenen `talk_start` geht nichts auf Sendung, und nichts
ist reserviert. Ist der Zeitschlitz dann belegt, kommt der Fehler `busy`; der Anruf bleibt, später noch
einmal versuchen.

Ein Plugin, dessen Funkgeräte einen Ruf selbst annehmen, kann mehr sagen: `{"type": "call_state",
"call": 8, "state": "answered"}`, sobald das Funkgerät ihn angenommen hat, und `call_end` mit `hangup`,
wenn sein Benutzer auflegt. Nicht auf `answered` warten, die meisten Stationen schicken es nie.

| Von urfd | Felder | Bedeutung |
|---|---|---|
| `call_start` | `call`, `to`, `from` | eine Station ruft an und spricht |
| `talk_start` | `call` | die Station spricht wieder |
| `talk_end` | `call` | sie hat die Taste losgelassen |
| `call_state` | `ref`, `state`, `call` oder `reason` | die Antwort auf `call` |
| `call_end` | `call`, `reason` | der Anruf ist zu Ende |
| `error` | `call`, `reason` | etwas zu diesem Anruf, siehe unten |

| Vom Programm | Felder | Bedeutung |
|---|---|---|
| `call` | `ref`, `from`, `to` | eine Station anrufen |
| `talk_start`, `talk_end` | `call` | anfangen und aufhören zu sprechen |
| `hangup` | `call` | den Anruf beenden |
| `reject` | `call` | dasselbe bei einem Anruf, den man nicht will |

**Es spricht immer nur einer, und die Station hat Vorrang.** Drückt sie die Taste, während das Programm
spricht, ist dessen Durchgang zu Ende: Es bekommt `talk_start`, und sein weiteres Audio wird bis zu
seinem nächsten `talk_start` verworfen.

**Audio senden.** Im Tempo der Sprache senden. urfd hält bis zu 2 Sekunden vor; ein kleiner Vorsprung
ist also möglich, und kurze Verzögerungen im Netz stören nicht. Nach `talk_end` wird der Rest
abgespielt.

| `error` eines Anrufs | Bedeutung |
|---|---|
| `busy` | der Zeitschlitz der Station ist gerade belegt |
| `too fast` | mehr als 2 Sekunden Vorsprung, was zu viel ist, wird verworfen |
| `no audio` | 2 Sekunden nichts gekommen: der Durchgang ist zu Ende |
| `maxtx` | `[Private] MaxTx` ist erreicht: der Durchgang ist zu Ende |
| `cut` | der Durchgang wurde beendet |
| `no transcoder channel free` | kein Kanal im tcd frei, oder kein tcd |

Nach jedem davon geht der Anruf selbst weiter.

| `reason` von `call_end` | Bedeutung |
|---|---|
| `timeout` | 20 Sekunden lang hat niemand gesprochen |
| `hangup`, `rejected` | das Programm hat ihn beendet; `hangup` auch, wenn die Station aufgelegt hat |
| `gone` | der Hotspot oder Client der Station ist weg |
| `operator` | der Betreiber hat auf der Admin-Seite Stop gedrückt |

DMR und M17 kennen kein Auflegen. Ein Anruf, den niemand fortsetzt, endet nach 20 Sekunden von selbst.

## Durchsagen

Ein Programm mit `announce` sendet auf einem Modul wie eine Station: mit seinem `Callsign`, in der
Last-Heard-Liste, für alle auf dem Modul in jeder Betriebsart.

```json
{"type": "module_free", "module": "A", "free": true}
{"type": "announce_start", "ref": 3, "module": "A"}
{"type": "announce_state", "ref": 3, "module": "A", "state": "up", "call": 9}
{"type": "announce_end", "call": 9}
{"type": "announce_state", "call": 9, "module": "A", "state": "ended"}
```

Die zweite und die vierte kommen vom Programm. Dazwischen geht das Audio wie bei einem Anruf, mit der
Nummer aus `announce_state`.

- **Sie spricht nie jemandem hinein.** Ein Modul ist 5 Sekunden nach dem letzten Durchgang frei, auch
  nach dem eigenen. `module_free` sagt es nach der Anmeldung und bei jeder Änderung. Sonst ist die
  Antwort auf `announce_start` `"state": "busy"`.
- **Lücken lassen.** In einen Durchgang kann keine Station hinein. Einen langen Rundspruch in Stücken
  senden und weitermachen, wenn das Modul wieder frei ist. So arbeitet `bulletin.py`.
- **Ein FM-Mitschnitt** mit Rauschen in den Pausen: `"analog": true` in `announce_start`. tcd behandelt
  ihn dann wie SvxLink und USRP, mit Rauschunterdrückung, und sein Monitor zeigt `USRP`.
- Je Dienst eine Durchsage zur Zeit.
- `[Modules] MaxTx` gilt für sie wie für eine Station.
- `ended` hat einen `reason`, wenn das Programm sie nicht selbst beendet hat: `maxtx`, `no audio`
  (2 Sekunden ohne), `cut` oder `operator`.
- **Stop.** Der Betreiber kann sie auf der Admin-Seite beenden. `operator` kommt auch zwischen zwei
  Stücken, dann mit `"call": 0` und ohne Modul: das nächste Stück nicht mehr senden.
- White- und Blacklist gelten für das Rufzeichen, [`[Access]`](ACCESS.de.md) nicht.
- Das Echo-Modul spielt einen Dienst nicht zurück.

**Wie weit sie geht.** Mit `Links = false` bleibt eine Durchsage auf diesem Reflektor. Sie geht nicht in
DMR-Netze (`[MMDVMClient]`, `[OpenBridge]`), nicht zum SvxReflector-Client, zu den Client-Anbindungen
für D-Star und YSF, zu gekoppelten Reflektoren (URF, XLX, DCS, M17) und zu AllStar (`[USRP]`). Mit
`Links = true` geht sie überallhin, wohin auch die Sprache einer Station geht. Vorher die Betreiber der
anderen Netze fragen.

Eine Lücke bleibt: Ein Reflektor, der sich wie eine gewöhnliche Station verbindet, ist von einer nicht
zu unterscheiden und bekommt die Durchsage. Dasselbe gilt für ein Plugin, das anderswohin verbindet,
ohne es zu sagen.

Bei Texten und Anrufen heißt `Links = false`: nur Stationen an diesem Reflektor, weder von noch zu einem
verbundenen DMR-Netz.

## Mithören

Ein Programm mit `listen` bekommt jeden Durchgang auf seinen `Modules`, live, außer seinen eigenen:

```json
{"type": "module_start", "module": "A", "stream": 21, "from": {"callsign": "N0CALL", "mode": "MMDVM"}}
{"type": "module_end", "module": "A", "stream": 21}
```

Dazwischen kommt das Audio, mit der Nummer aus `stream`. `mode` ist das Protokoll, zum Beispiel
`MMDVM`, `M17` oder `YSF DN`. `from` fehlt, wo `HideUnlisted` die Station verbirgt. Ein Durchgang, der
vor der Anmeldung begonnen hat, kommt nicht.

**Jeder kann es sehen.** Das Dashboard zeigt den Dienst auf der Seite Links, auf jedem seiner Module,
solange er verbunden ist. urfd bewahrt nichts vom Gesprochenen auf. Was das Programm damit macht, hat
sein Betreiber zu verantworten, siehe [Datenschutz](#datenschutz-und-regeln).

## Positionen

Ein Programm mit `position` bekommt eine Nachricht, wenn urfd die Position einer Station an
[APRS-IS](CONFIGURATION.de.md#aprs-is) schickt:

```json
{"type": "position", "from": {"id": 1234567, "call": "N0CALL-9"}, "lat": 12.3456, "lon": -45.6789, "precision": 0}
```

Es ist genau das, was dort öffentlich wird, ebenso gerundet (`precision` 0 ist genau, 4 ein Grad). Was
nicht zu APRS-IS geht, kommt auch hier nicht an. `id` fehlt, wenn sie nicht bekannt ist. Eine Position
oder die letzte abfragen kann man nicht: urfd bewahrt keine auf.

## Wer ist das? Was eine Identität wert ist

**In einem Funkgerät lässt sich jede DMR-ID einstellen.** D-Star, YSF und M17 haben gar kein Passwort.
Ein Rufzeichen in einer Nachricht ist also eine Behauptung. Wie viel sie wert ist, sagt `from.auth`:

| `auth` | Bedeutung |
|---|---|
| `login` | die ID ist die eines Hotspots oder des Funkgeräts eines Plugins, der oder das sich mit einem eigenen Passwort angemeldet hat |
| `shared` | dieser Hotspot hat ein Passwort, das auch andere haben, oder ein beliebiges |
| `none` | nichts bekannt: eine andere ID als die des Hotspots, M17, ein verbundenes Netz, Anmeldungen ohne Prüfung |

Nur bei `login` sollte ein Text etwas bewirken: eine Tür öffnen, eine Einstellung ändern, in jemandes
Namen eine Mail schicken. Auch dann sagt es nur, über welchen Hotspot er kam, nicht, wer das Funkgerät
in der Hand hatte.

## Datenschutz und Regeln

- **urfd zeichnet nichts auf.** Es bewahrt keine Sprache, keine Texte und keine Liste auf, wer einem
  Dienst geschrieben hat. Das Log nennt beide Seiten eines Anrufs oder Textes, wie bei jedem
  [privaten Ruf](CONFIGURATION.de.md#private-rufe), nie den Inhalt.
- **Wer aufnimmt, sagt es.** Ein Dienst, der Anrufe aufnimmt oder verschriftlicht, sagt es dem Anrufer,
  bevor er damit beginnt; einer, der es mit einem Modul tut, sagt es dessen Nutzern. Nichts länger
  aufbewahren als nötig und keine Aufzeichnungen über einzelne Personen anlegen.
- **Ein Anrufbeantworter** kündigt die Aufnahme an, spielt eine Nachricht nur dem vor, für den sie ist,
  und löscht, was abgehört wurde.
- **Eine Brücke ins Telefonnetz**: ein paar feste Kurznummern anbieten und keine freie Wahl, denn eine
  ID lässt sich fälschen. Nie Notrufnummern verbinden. Vorher klären, ob Amateurfunk am eigenen Ort mit
  dem Telefonnetz verbunden werden darf.
- Was das Programm speichert und wie lange, ist eine Frage an seinen Betreiber und an das Recht seines
  Landes, nicht an urfd.

## Anderer Rechner, TLS und Proxys

Der WebSocket ist im Standard nur auf diesem Rechner erreichbar, und dorthin gehört auch das Programm.
Token und Texte gehen unverschlüsselt über die Verbindung. Von einem anderen Rechner aus ein VPN
benutzen oder einen TLS-Proxy mit `wss://`. Port 10102 nie zum Internet öffnen.

Das nginx des Dashboards reicht `/service` nicht weiter. Eine Location für einen eigenen TLS-Proxy auf
demselben Rechner:

```nginx
location = /service {
    proxy_pass http://127.0.0.1:10102;
    proxy_http_version 1.1;
    proxy_set_header Upgrade $http_upgrade;
    proxy_set_header Connection "upgrade";
    proxy_set_header X-Forwarded-For $remote_addr;
    proxy_read_timeout 120s;
}
```

- **`X-Forwarded-For` muss sein.** Sonst sieht urfd nur den Proxy: Ein Programm mit falschem Token hält
  dann die Anmeldungen aller mit demselben Dienstnamen auf, und Fremde gelten als dieser Rechner.
- **Freie Plätze.** urfd hält so viele Verbindungen, wie es Dienste gibt, und 16 mehr. Hinter einem
  Proxy, den jeder erreicht, können Fremde die freien für je 5 Sekunden belegen. Nur bekannte Adressen
  durchlassen (`allow` und `deny` in nginx).
- **`credentials` geht nur vom selben Rechner aus,** direkt und nicht über einen Proxy: Passwörter
  reisen nicht.

## Grenzen

| Was | Grenze |
|---|---|
| JSON-Nachricht | 16 KiB |
| Binärnachricht | genau 324 Byte |
| Wartende Nachrichten, je Richtung | 512 |
| Texte | `Rate` in der Minute; etwa 8 auf einmal an ein Protokoll |
| Anrufe | `Calls` je Dienst, `[Private] Channels` für alle |
| Vorsprung beim Audio | 2 Sekunden |
| Durchsagen | 1 zur Zeit je Dienst |
| Verbindungen | die Zahl der Dienste und 16 |

Durchsagen auf einem Modul, einen Rundspruch zum Beispiel, hören Stationen aller Betriebsarten. Einem
Dienst schreiben und ihn privat anrufen geht dagegen nicht mit D-Star, YSF, NXDN und P25: Diese
Betriebsarten haben in urfd keine privaten Rufe und Texte.

Die Admin-Seite führt die Dienste mit ihrer Verbindung und dem, was sie dürfen, auf und hat für
diejenigen, die sprechen, einen Stop-Knopf. Für Scripte gibt es `services_status` und `service_stop`,
siehe [WEBSOCKET.md](WEBSOCKET.md#requests) (englisch).
