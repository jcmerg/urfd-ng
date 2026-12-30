# Services: your own programs on the reflector

**English** | [Deutsch](SERVICES.de.md)

A service is a program of yours that connects to urfd. A radio writes it a text or calls it like a
station, and it answers. It can also transmit a bulletin on a module, or decide who may use the
reflector. The program runs on its own, in any language that knows WebSocket and JSON. urfd only
says what it may do.

- [A first service in five minutes](#a-first-service-in-five-minutes)
- [Settings](#settings), [connection and login](#connection-and-login)
- [Texts](#texts), [calls](#calls), [announcements](#announcements), [listening](#listening), [positions](#positions)
- [Who is it? What an identity is worth](#who-is-it-what-an-identity-is-worth)
- [Privacy and rules](#privacy-and-rules), [another host, TLS and proxies](#another-host-tls-and-proxies), [limits](#limits)
- Deciding who gets in: [ACCESS.md](ACCESS.md); passwords from a program: [CREDENTIALS.md](CREDENTIALS.md#a-program-instead-of-a-database)

## A first service in five minutes

`docs/examples/echo.py` sends every text back and plays every call back. In `urfd.ini`:

```ini
[Private]
Enable = true

[Service.echo]
Token = 0123456789abcdef0123456789abcdef
Allow = text,voice
Numbers = 9990100
Name = TEXTBOT
```

Make a token of your own, for example with `openssl rand -hex 16`. `Numbers` takes a DMR ID that no
station has. What `[Private]` changes for M17 stations is in
[Private calls](CONFIGURATION.md#private-calls).

Reload urfd (`sudo ./setup.sh reload`) and start the program on the same machine:

```bash
cd docs/examples
pip install websockets
URFD_TOKEN=0123456789abcdef0123456789abcdef python3 echo.py ws://127.0.0.1:10102/service echo
```

A DMR radio at a hotspot of the reflector now sends the text `Test 1` as a private message to
9990100, an M17 radio to `TEXTBOT`. Back comes `Echo: Test 1 (N0CALL, DMR)`. A private call to the
number is played back when you release the key; that needs a tcd.

The other examples and the small library they share are in [docs/examples](examples/README.md). A
service of your own is then a few lines:

```python
from urfd_service import Service, main

class Hello(Service):
    def on_text(self, message):
        self.answer(message, "Hello " + message["from"]["call"])

main(Hello)
```

## Settings

Each service has a section `[Service.<name>]`. The name consists of letters, digits, `-` and `_`;
the program logs in with it. Without a section nobody can connect.

| Key | Default | Meaning |
|---|---|---|
| `Token` | required | the password of the program, at least 16 characters |
| `Allow` | required | what it may do: any of the words below, separated by commas |
| `Numbers` | | `text`, `voice`: the DMR IDs it answers. Not 4000 to 4026, not 9990, no mapped talkgroup, no number of another service or of `[APRS]` |
| `Name` | | its name for M17 and in lists: 1 to 7 letters and digits, nothing like a callsign (`GATE1` is one), not `ALL`, `ECHO` or `PARROT` |
| `Links` | `false` | `text`, `voice`, `announce`: also from and to linked networks and reflectors |
| `Rate` | `30` | texts it may send in a minute (1 to 6000) |
| `Calls` | `2` | calls it may have at the same time (1 to 26) |
| `Modules` | | `announce`, `listen`: only on these modules; they have to be transcoded |
| `Callsign` | | `announce`: who is on the air |

| `Allow` | The program may | Needs |
|---|---|---|
| `text` | receive and send text messages | `Numbers`, `[Private] Enable = true` |
| `voice` | receive and make private calls | `Numbers`, `[Private] Enable = true`, a tcd |
| `announce` | transmit on a module | `Modules`, `Callsign`, a tcd |
| `listen` | hear the transmissions of a module | `Modules`, `Callsign` or `Name`, a tcd |
| `position` | receive the positions that go to APRS-IS | `[APRS] Enable = true` |
| `access` | decide who may listen and talk | [`[Access]`](ACCESS.md); one service only |
| `credentials` | check passwords | [`[Credentials]`](CREDENTIALS.md#a-program-instead-of-a-database); one service only |

- Any service needs the WebSocket (`[WebSocket] Enable`, on by default).
- `inicheck` finds mistakes before a reload does. `Numbers`, `Name`, `Modules` or `Callsign`
  without a use in `Allow` give a warning and are ignored. Tokens are never printed.
- **Calls need channels.** Each call that talks takes a private channel of the transcoder. Give
  `[Private] Channels` (default 8) at least one more than there are calls at the same time.
- **A module closed to some protocols** (`Protocols<M>`) has to name `Service` for `announce` and
  `listen`. `Service` is also the name for `BlockProtocols`.
- **The callsign of an announcement** should be in the DMR ID database. DMR radios hear it with
  `[MMDVM] FallbackDmrId` otherwise, or not at all; the log says so when the program logs in.
- **A reload** takes over everything. A service whose section was changed or removed is
  disconnected, the others stay.

## Connection and login

The program opens a WebSocket at the port of `[WebSocket]` (10102) with the path `/service`. It has
5 seconds to say who it is:

```json
{"type": "hello", "version": 1, "service": "echo", "token": "0123456789abcdef0123456789abcdef"}
```

```json
{"type": "welcome", "version": 1, "urfd": "4.50.16", "numbers": [9990100], "allow": ["text", "voice"]}
```

From then on both sides send messages when they have something to say. Each is a JSON object with a
`type`; audio is binary, see [calls](#calls). Ignore types and fields you do not know, urfd does the
same.

**`ref`** is a value of your own in a request (`send_text`, `call`, `announce_start`). The answer
has it again. A request that cannot be understood or is not allowed gets

```json
{"type": "error", "ref": 1, "reason": "to: a DMR ID or a callsign"}
```

If the program logs in a second time, the older connection is closed. The reasons urfd gives when it
closes a connection:

| Code | Reason | Meaning |
|---|---|---|
| 1008 | `login refused` | wrong name (upper and lower case count) or token; the log says which |
| 1008 | `too many attempts, try again later` | a pause after a wrong name or token: 2 s, doubling up to 5 minutes, for this address and service; a reload ends it |
| 1008 | `no hello`, `hello comes first` | nothing in 5 s, or something else first |
| 1008 | `replaced by another login` | the same service logged in again |
| 1008 | `the service was changed` | a reload changed or removed its section |
| 1008 | `too slow` | 512 messages wait for the program to read them |
| 1008 | `too fast` | 512 messages of the program wait to be handled |
| 1008 | `credentials need a direct connection from this host` | a service with `credentials` runs on the same machine and connects directly |
| 1007 | `no JSON object with a type`, `binary message of a wrong length` | not in this format |
| 1009 | `message too long` | JSON of more than 16 KiB, or a binary message of more than 324 bytes |

**The log** says the same to the operator: why a login or a connection was refused, every `error` the
program got, why an announcement did not start or ended early, and messages of a type urfd does not
know. The same thing of one program stands there once an hour, and again after its next login; never
a token, a text or a position:

```
Service login refused from 127.0.0.1: no section [Service.bulletin]
Service echo login refused from 127.0.0.1: wrong token
Service echo connected from 127.0.0.1 (text, voice)
Service echo: error: not allowed (Allow = announce)
```

A program should connect again by itself, urfd restarts now and then. `urfd_service.py` does.

## Texts

A station wrote:

```json
{"type": "text", "to": 9990100, "text": "Test 1",
 "from": {"id": 1234567, "call": "N0CALL", "mode": "DMR", "via": "hotspot", "auth": "login"}}
```

| Field | Meaning |
|---|---|
| `to` | your number it was sent to, or your `Name` |
| `text` | the text |
| `from.id` | the DMR ID, 0 when it is not known |
| `from.call` | the callsign, empty when it is not known |
| `from.mode` | `DMR` or `M17` |
| `from.via` | `hotspot`, `m17`, `link` for a linked network, or the name of a plugin |
| `from.auth` | what the identity is worth, see [below](#who-is-it-what-an-identity-is-worth) |

The program writes:

```json
{"type": "send_text", "ref": 1, "from": 9990100, "to": 1234567, "text": "Hello"}
```

`from` is one of your numbers or your `Name`, `to` a DMR ID or a callsign. urfd finds the station as
for a [private message](CONFIGURATION.md#private-calls) and puts the text into the format its radio
reads. To M17 it always goes out under your `Name`, so a service without one cannot write there.

Every `send_text` gets one answer, an `error` or a result:

```json
{"type": "text_result", "ref": 1, "result": "confirmed"}
```

| `result` | Meaning |
|---|---|
| `confirmed` | the radio confirmed it |
| `delivered` | handed over; M17 and networks confirm nothing |
| `unconfirmed` | sent three times, the radio did not confirm it; `reason` |
| `failed` | not sent; `reason` says why, for example `not reachable`, `busy for 60 s` (a text waits so long for a free timeslot), `the station may not talk (Access)` |

Good to know:

- **Repeats.** The same text of the same radio within 30 seconds counts as its repeat and reaches
  you once. Somebody who sends `status` twice in a row gets one answer.
- **Several at once.** More than 8 texts at the same moment to stations of one protocol can fail
  with `too many messages wait`. Send the next when a result came.
- **`Rate`** counts every `send_text`, also a faulty one. Above it the answer is the error `rate`.
- **Not connected.** While your program is away nothing is kept for it. The text is dropped, the
  log says `service echo is not connected`.
- A service cannot write to or call another service.

## Calls

Audio is the same in both directions: 8000 samples a second, 16 bit, little endian, mono, in pieces
of 20 ms. One binary message has 324 bytes: the number of the call (4 bytes, little endian), then
160 samples. tcd brings it to the level of the other calls and leaves the rest as it is: no noise
suppression as for FM. Its monitor shows the source as `PCM`.

**A station calls you.** `call_start` comes when it talks already, then its audio, then `talk_end`
when it releases the key:

```json
{"type": "call_start", "call": 7, "to": 9990100, "from": {"id": 1234567, "call": "N0CALL", "mode": "DMR", "via": "hotspot", "auth": "login"}}
{"type": "talk_end", "call": 7}
```

Now you may talk: `talk_start`, your audio, `talk_end`. Then it is the station's turn again, and so
on:

```json
{"type": "talk_start", "call": 7}
{"type": "talk_end", "call": 7}
{"type": "hangup", "call": 7}
```

**You call a station:**

```json
{"type": "call", "ref": 2, "from": 9990100, "to": 1234567}
{"type": "call_state", "ref": 2, "state": "up", "call": 8}
```

`state` is `up`, or `busy` or `unreachable` with a `reason`. **`up` does not mean that somebody
answered.** Radios on DMR and M17 have no ringing. It means that the station can be reached and that
its timeslot was free at that moment. Nothing is on the air and nothing is reserved before your
`talk_start`. If the slot is taken by then you get the error `busy`; the call stays, try again.

A plugin whose radios take a call themselves can tell more: `{"type": "call_state", "call": 8, "state":
"answered"}` once the radio has taken it, and `call_end` with `hangup` when its user ends the call.
Do not wait for `answered`, most stations never send it.

| From urfd | Fields | Meaning |
|---|---|---|
| `call_start` | `call`, `to`, `from` | a station calls and talks |
| `talk_start` | `call` | the station talks again |
| `talk_end` | `call` | it released the key |
| `call_state` | `ref`, `state`, `call` or `reason` | the answer to `call` |
| `call_end` | `call`, `reason` | the call is over |
| `error` | `call`, `reason` | something about this call, see below |

| From the program | Fields | Meaning |
|---|---|---|
| `call` | `ref`, `from`, `to` | call a station |
| `talk_start`, `talk_end` | `call` | begin and end to talk |
| `hangup` | `call` | end the call |
| `reject` | `call` | the same for a call you do not want |

**One talks at a time, and the station has priority.** If it keys up while you talk, your turn is
over: you get `talk_start` and your further audio is dropped until your next `talk_start`.

**Sending audio.** Send at the speed of speech. urfd holds up to 2 seconds, so you can be a little
ahead and small delays of the network do not matter. After `talk_end` it plays the rest.

| `error` of a call | Meaning |
|---|---|
| `busy` | the station's timeslot is taken now |
| `too fast` | more than 2 seconds ahead, what is too much is dropped |
| `no audio` | nothing for 2 seconds: your turn is over |
| `maxtx` | `[Private] MaxTx` is reached: your turn is over |
| `cut` | your turn was ended |
| `no transcoder channel free` | no channel of the tcd, or no tcd |

After each of them the call itself goes on.

| `reason` of `call_end` | Meaning |
|---|---|
| `timeout` | nobody talked for 20 seconds |
| `hangup`, `rejected` | you ended it; `hangup` also when the station did |
| `gone` | the station's hotspot or client is gone |
| `operator` | the operator pressed Stop on the admin page |

DMR and M17 have no hanging up. A call that nobody goes on with ends by itself after 20 seconds.

## Announcements

A program with `announce` transmits on a module like a station: with its `Callsign`, in the last
heard list, for everybody on the module in every mode.

```json
{"type": "module_free", "module": "A", "free": true}
{"type": "announce_start", "ref": 3, "module": "A"}
{"type": "announce_state", "ref": 3, "module": "A", "state": "up", "call": 9}
{"type": "announce_end", "call": 9}
{"type": "announce_state", "call": 9, "module": "A", "state": "ended"}
```

The second and the fourth are the program's. The audio goes between them, as in a call, with the
number from `announce_state`.

- **It never talks over anybody.** A module is free 5 seconds after the last transmission, also
  after your own. `module_free` tells you after the login and at each change. Else the answer to
  `announce_start` is `"state": "busy"`.
- **Leave gaps.** A station cannot break into a transmission. Send a long bulletin in pieces, and go
  on when the module is free again. `bulletin.py` does it that way.
- **A recording of FM** with noise in its pauses: `"analog": true` in `announce_start`. tcd then
  treats it like SvxLink and USRP, with noise suppression, and its monitor shows `USRP`.
- One announcement at a time for each service.
- `[Modules] MaxTx` counts for it as for a station.
- `ended` has a `reason` when you did not end it yourself: `maxtx`, `no audio` (2 seconds without),
  `cut` or `operator`.
- **Stop.** The operator can end it on the admin page. `operator` also comes between two pieces, then
  with `"call": 0` and without a module: do not send the next piece.
- White- and blacklist count for the callsign, [`[Access]`](ACCESS.md) does not.
- The echo module does not play a service back.

**How far it goes.** With `Links = false` an announcement stays on this reflector. It does not go to
DMR networks (`[MMDVMClient]`, `[OpenBridge]`), the SvxReflector client, the D-Star and YSF client
connectors, interlinked reflectors (URF, XLX, DCS, M17) or AllStar (`[USRP]`). With `Links = true`
it goes wherever a station's voice goes. Ask the operators of the other networks before.

One gap remains: a reflector that links itself to yours like an ordinary station cannot be told from
one, and gets the announcement. The same goes for a plugin that links to somewhere else without
saying so.

For texts and calls `Links = false` means: only stations at this reflector, neither from nor to a
linked DMR network.

## Listening

A program with `listen` gets every transmission of its `Modules`, live, except its own:

```json
{"type": "module_start", "module": "A", "stream": 21, "from": {"callsign": "N0CALL", "mode": "MMDVM"}}
{"type": "module_end", "module": "A", "stream": 21}
```

Between them comes the audio, with the number from `stream`. `mode` is the protocol, for example
`MMDVM`, `M17` or `YSF DN`. `from` is missing where `HideUnlisted` hides the station. A transmission
that began before the login does not come.

**Everybody can see it.** The dashboard shows the service on the Links page, on each of its modules,
as long as it is connected. urfd keeps nothing of what was said. What the program does with it is
your responsibility, see [privacy](#privacy-and-rules).

## Positions

A program with `position` gets a message when urfd sends a station's position to
[APRS-IS](CONFIGURATION.md#aprs-is):

```json
{"type": "position", "from": {"id": 1234567, "call": "N0CALL-9"}, "lat": 12.3456, "lon": -45.6789, "precision": 0}
```

It is exactly what becomes public there, rounded in the same way (`precision` 0 is exact, 4 one
degree). What does not go to APRS-IS does not come here either. `id` is missing when it is not
known. There is no way to ask for a position or for the last one: urfd does not keep any.

## Who is it? What an identity is worth

**Everybody can set any DMR ID in a radio.** D-Star, YSF and M17 have no password at all. A callsign
in a message is therefore a claim. `from.auth` says how good it is:

| `auth` | Meaning |
|---|---|
| `login` | the ID is the one of a hotspot or of a plugin's radio that logged in with a password of its own |
| `shared` | that hotspot logged in with a password that others have too, or with any |
| `none` | nothing is known: another ID than the hotspot's, M17, a linked network, logins without a check |

Let a text do something only with `login`: open a door, change a setting, send mail in somebody's
name. Even then it says which hotspot it came through, not who held the radio.

## Privacy and rules

- **urfd does not record.** It keeps no speech, no texts and no list of who wrote to a service. The
  log names both sides of a call or text, as for every
  [private call](CONFIGURATION.md#private-calls), never what was in it.
- **Who records says so.** A service that records or transcribes calls has to tell the caller before
  it starts, one that does so with a module has to tell its users. Keep nothing longer than needed,
  and make no records about single persons.
- **A mailbox** announces the recording, plays a message only to the one it is for, and deletes what
  was heard.
- **A bridge to the telephone network**: offer a few fixed short numbers and no free dialling, since
  an ID can be forged. Never connect emergency numbers. Check first whether amateur radio may be
  connected to the telephone network where you are.
- What the program stores, and for how long, is a question for you and the law of your country, not
  for urfd.

## Another host, TLS and proxies

By default the WebSocket listens on this machine only, and there the program belongs too. The token
and all texts cross the connection as they are. From another host use a VPN, or a TLS proxy with
`wss://`. Never open port 10102 to the internet.

The dashboard's nginx does not pass `/service` on. A location for a TLS proxy of your own on the
same machine:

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

- **`X-Forwarded-For` is needed.** urfd sees only the proxy otherwise: one program with a wrong token
  then pauses the logins of all that use the same service name, and strangers count as this machine.
- **Free places.** urfd holds as many connections as there are services, and 16 more. Behind a proxy
  that anybody can reach, strangers can take the free ones for 5 seconds each. Let only the addresses
  you know through (`allow` and `deny` in nginx).
- **`credentials` works only from the same machine,** directly and not through a proxy: passwords do
  not travel.

## Limits

| What | Limit |
|---|---|
| JSON message | 16 KiB |
| Binary message | exactly 324 bytes |
| Messages waiting, each direction | 512 |
| Texts | `Rate` a minute; about 8 at once to one protocol |
| Calls | `Calls` for the service, `[Private] Channels` for all |
| Audio ahead | 2 seconds |
| Announcements | 1 at a time for each service |
| Connections | the number of services and 16 |

Announcements on a module, a bulletin for example, are heard by stations of every mode. Writing to a
service and calling it privately does not work with D-Star, YSF, NXDN and P25: these modes have no
private calls or texts in urfd.

The admin page lists the services with their connection and what they may do, and has a Stop button
for those that talk. For scripts there are `services_status` and `service_stop`, see
[WEBSOCKET.md](WEBSOCKET.md#requests).
