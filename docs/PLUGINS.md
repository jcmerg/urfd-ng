# Protocol Plugins

## Goal

A protocol need not live in the urfd source tree. At start urfd loads shared
objects (`.so`) that bring one protocol each. The core knows no single plugin:
the ini section, the protocol name, the admin commands and the sections on the
admin dashboard all come from the plugin.

## Loading

```ini
[Plugins]
Load = /usr/local/lib/urfd/foo.so
Load = /usr/local/lib/urfd/bar.so
```

- The plugins are loaded when `urfd.ini` is read the first time
  (`CConfigure::PluginHook`, set in `Main.cpp`), before the protocols start.
- A reload (SIGHUP) hands the plugins their sections again but loads no new
  `.so`. A new `Load` line counts only after a restart.
- Nothing is unloaded; the objects stay loaded until urfd ends.
- An error while loading (missing file, wrong ABI, duplicate name) stops urfd
  with a message, like an error in the ini file.

## Bound to its urfd (ABI)

A plugin is C++ built against exactly this source tree: it derives from
`CProtocol` and `CClient` and uses `g_Reflector`, `g_Configure`,
`g_GateKeeper`, `g_Credentials` and so on. urfd is linked with `-rdynamic` for
this.

So that a plugin does not work on objects it knows differently, urfd compares
on loading (`SPluginAbi` in `reflector/Plugin.h`):

- the plugin API version (`URFD_PLUGIN_API`)
- the urfd version (`URFD_VERSION_*` in `reflector/Version.h`)
- the build options that change classes (`NO_DHT`, `DEBUG`)
- the size of the main classes (`CReflector`, `CProtocol`, `CClient`,
  `CConfigure`, the packets, `CPacketStream`, `SJsonKeys`, `CDmrPrivateProtocol`)

As a result a plugin has to be rebuilt with every urfd update.

Open:

- A check beyond the sizes, such as a hash of the headers?
- The same compiler and the same libstdc++ are assumed, but not checked.

## Interface (`CPlugin`)

| Method | Purpose |
|---|---|
| `GetName()` | name = ini section, the name in `BlockProtocols`, on the admin socket and the dashboard |
| `GetDescription()` | one line for the protocol list of the dashboard |
| `Configure(cfg, section)` | reads its ini section (lines in file order) and stores values with `cfg.Set()` under keys of its own; `true` = error. `Enable` comes as `true` for true, yes, on or 1, every other value as it is written |
| `IsEnabled()` | whether the protocol is started |
| `CreateProtocol()` | the protocol; urfd then calls `Initialize(GetType(), id, GetPort(), HasIPv4(), HasIPv6())` |
| `Reload(proto)` | after a SIGHUP |
| `AdminCommand(proto, command, cmd, result)` | its own admin socket commands |
| `AdminStatus(proto, status)` | its own fields in the answer to `status` |
| `AdminMappings(proto, mappings)` | its own entries in `tg_list` |
| `AdminUi()` | the description of its sections on the admin dashboard (see below) |

A plugin exports itself with `URFD_PLUGIN(CFooPlugin)`.

### Protocol ID

Each plugin gets an `EProtocol` of its own after `EProtocol::plugin`
(`PluginProtocolId(i)`, `IsPluginProtocol(p)`). Its clients return it from
`GetProtocol()`; the protocol knows it as `m_ProtocolType` after `Initialize`.
The gatekeeper treats plugin clients like nodes (`IsNodeListedOk`) in
`MayLink` and `MayTransmit`.

### Codec

The router passes a module's streams to every protocol, but without a
transcoder on the module a frame carries only the codec it came in with (the
others are zeros, which decode as noise or silence). So it gives a built-in
protocol only the streams of its codec, and with a transcoder nothing in a
codec its tcd has no vocoder for. A plugin's protocol says its codec with
`CProtocol::GetCodec()`:

```cpp
// a protocol whose frames carry DMR bursts (AMBE+2)
ECodecType GetCodec(void) const override { return ECodecType::dmr; }
```

- With a codec (`dmr`, `dstar`, `p25`, `c2_1600`/`c2_3200`, `usrp`/`svx`) it
  is routed like a built-in protocol of that codec: on a module without a
  transcoder it gets only the streams of its codec, and its streams go only to
  protocols that carry that codec; on a module with one it gets no stream when
  that module's tcd has no vocoder for its codec (D-Star, DMR).
- `ECodecType::none`, the default: it gets every stream as it comes and its
  streams go to every protocol, as before 4.48.2. That suits a plugin that
  only carries streams on, e.g. a link to another reflector.

### Private calls

A protocol can carry [private calls](CONFIGURATION.md#private-calls) between two stations (`reflector/PrivateCalls.h`, `g_Private`). A protocol whose `CarriesPrivate()` stays false takes no part: its clients are not found and it never gets the packet of such a call.

| Method | Purpose |
|---|---|
| `CarriesPrivate()` | `true`: the protocol takes part |
| `TakePrivateSlot(client, slot, code, pair, own)` | whether the slot (1 or 2, 0 without slots) of the client takes a private call of this pair now, and takes it; `own`: the client itself talks there, which always wins |
| `IsPrivateSlotFree(client, slot, pair)` | whether `TakePrivateSlot` would take a call that comes to the client now, without taking it; by default yes. A service that calls gets `busy` otherwise |
| `FindStation(id, slot)` | the client a DMR ID or callsign could have without having been heard, and its slot; `nullptr` for none |
| `LinkClient(slot)` | for a link to another network: the client through which a station known nowhere is called, and the slot; `nullptr` for a protocol that is none, or whose link is down or carries no private calls. What comes in through a client with `IsLink()` never goes out through another |
| `MatchPrivateId(dmrid)` | for a link: how well the ID fits its `PrivateIds`, 0 for not at all |
| `TakesUnknown()` | for a link: whether it takes stations that are known nowhere and on no link's list; by default yes |
| `CarriesTexts()` | `true`: the protocol reads its text messages and takes those of other protocols; between two protocols without it no message goes. Between two that derive from `CDmrPrivateProtocol` the bursts go on as they are, unless the called radio reads another text format (`[Private] TranslateMessages`): then the text is read and written anew |
| `WaitsForSlot(client, slot, pair)` | `true`: a text for this slot is taken and waits, since a message between the same two stations has it (in either direction); the clients are locked |
| `DeliverText(text)` | a text (UTF-8) for a client of the protocol, on its own thread: `Task()` has to call `HandleTexts()`. Ends with `text.Deliver(how)` or `text.Drop(why)`, the line in the log; the text itself never goes there |
| `TakesGroupTexts()`, `DeliverGroupText(text)` | texts to a talkgroup: `true`, and the delivery, on its own thread through `HandleTexts()` |

A protocol that carries them:

- calls `g_Private.Heard(id, client, slot)` for every transmission it accepted, with the clients locked
- opens a private call with `g_Private.Open(header, from, to, client, slot)` (clients locked), keeps the stream it returns in `m_Streams` like any other, and drops the rest of a transmission `Open` refused
- logs a call it refuses itself with `SPrivateLog{...}.Drop(reason)`, and ends a running one with `g_Private.Cut(code, how, streamId)`: one line with both stations for every call that is not delivered
- sends the packets whose module is a private code (`IsPrivateCode`) to the target of `g_Private.GetRoute(code, streamId)` alone (a code is used again at once, the stream ID tells the calls apart), the route names the target and the stations as its side knows them; a private call never goes to a module

Locks: the clients first, then `g_Private`'s own mutex, never the other way round. `TakePrivateSlot`, `FindStation` and `LinkClient` run on the caller's protocol thread with the clients locked: they may use `g_Reflector.GetLockedClients()` (never `GetClients()`), constants, atomics and data under a lock of their own that is never held while waiting for the clients, and of `g_Private` only `GetRoute`, `IsOpen` and `IsEnabled`. They must not wait, all protocols wait for the clients meanwhile; they touch neither `m_Streams` nor sockets.

A protocol whose clients send and take DMR bursts derives from `CDmrPrivateProtocol` (`reflector/DmrPrivate.h`) instead of `CProtocol` and gets all of this for calls and messages, as `[MMDVM]` has it: it hands over the packets that came in and those of its queue as DMRD packets of 55 bytes, and overrides these hooks. The code is in the urfd executable, a plugin includes only the header. A plugin that carries no private calls stays with `CProtocol`.

| Hook | Purpose |
|---|---|
| `SlotOwner(client, slot)` | the `SSlotOwner` of the client's timeslot, `CDmrmmdvmClient` has them; `nullptr` for a client without timeslots, which is never busy |
| `SendPrivate(dmrd, client)` | sends a packet to a client; the repeater ID in it (`SetRepeaterId`) is the protocol's to set |
| `LogName()` | the protocol in the log; the same as its clients' `GetProtocolName()`, else one side has two names there |
| `ClientAt(ip)` | the client a packet comes from; by default the protocol's client at this address |
| `IsCommand(id)` | whether a private call to this ID links or unlinks a module and is left to the protocol; for `[MMDVM]` 4000 to 4026 and the IDs of its TG map |
| `Heard(header, client, slot)` | a transmission was accepted; by default it calls `g_Private.Heard` |
| `PrivateStreamId(source, id)` | the stream ID a call or message going out has in its packets; by default the one urfd has for it. `source`: the client it comes from, `nullptr` for a text urfd wrote itself |
| `TakesAllPreambles()` | whether a message goes out with every preamble the radio sent; by default with the first of several in a row, MMDVMHost makes its own of it |
| `IsMessageWaiting(id)` | whether bursts of the message with this stream ID, handed over with `SendPrivate`, still wait in the protocol to be sent; by default none does. The log line of the message waits as long. A protocol that drops them calls `CutPrivateCall(id, why)`, and the line says so |
| `KeepsSlotForAnswer()` | whether a text that waits for the radio's confirmation keeps the timeslot until its last try, as `[MMDVM]` does. By default it does not: 5 s after a try a group call may take the slot, and the text is dropped (`busy`) if that call has it when the next try is due |
| `GroupTextModule(client, slot, tg)`, `GroupTextTG(client, module, slot)` | with `TakesGroupTexts()`: the module a client's text to a TG goes to (a space for none), and the TG and slot on which a client gets those of a module (0 for not at all) |

The head of `DmrPrivate.h` says what the protocol's `Task()` and `HandleQueue()` have to call. `CarriesPrivate()` is `true` in this class, a protocol with a switch for private calls overrides it; switched off, no call or message begins and those under way end. `EndPrivateCalls(client, why)` ends the calls from and to one client, with their terminators, and the messages coming in from it, before the protocol removes it. `CutPrivateCall(id, why)` ends the call or message that goes out with this stream ID, for a network that wants no more of it.

Text messages need nothing more. One that comes in as data packets (preamble, header and blocks: control block or data header, rate 1/2, 3/4 or 1) goes to:

- a station of the same protocol or of another one that derives from `CDmrPrivateProtocol`: burst by burst, the 33 bytes unchanged, unless the text is written anew in the format of the called radio (`[Private] TranslateMessages`, on by default; not for a link). For another protocol the base class hands each burst over with `PushData(data)`; `SPrivateData` has the route, the data type (`DMR_DT_*`) and the 33 bytes. The target's thread takes them in `CheckPrivate()` and sends them with `SendPrivate()`, with a stream ID and sequence numbers of its own. `PushData` returns `false` when 256 bursts wait; that message is dropped then
- a station of a protocol that takes texts only, such as M17: the text is read, and handed over with `PushText(text)`; the radio gets its acknowledgements. Texts to a radio come the same way and go out as data packets through `SendPrivate()`, one every 60 ms

The protocol of the caller writes the log line of a message between DMR stations. The protocol of the called one stops a message by setting `data.state->refused` to the reason (a string literal), as `CutPrivateCall` does. After `OnPrivatePacketIn`, `IsMessageRefused(packet, client, slot)` tells whether the packet is of a message that goes nowhere, for a protocol that can tell the other side to stop.

### Positions

A position a protocol reads goes to `CUsers::Location(const SPosition &)`
(`reflector/Position.h`): the talker, the module of its stream, the source and
the exact coordinates. From there it reaches the last heard list and every
other use of positions.

- DMR GPS: `CProtocol::OnDvFramePacketIn` reads a DMR radio's GPS Info LC from
  the embedded LCs of a stream's frames when `ReadsDmrGps()` is true. By
  default it is true for the built-in DMR protocols only (`IsDmrProtocol()`).
  A plugin whose frames carry DMR bursts overrides it
  (`bool ReadsDmrGps(void) const override { return true; }`) and reads no GPS
  itself; its positions then count as DMR positions.
- Any other position: the plugin builds an `SPosition` and calls
  `Location(const SPosition &)` itself.
- `SPosition::interlink` is true for a position that came from another
  reflector (a peer's stream). It reaches the last heard list but is not sent
  to APRS-IS; the reflector the station talks on reports it. A plugin that
  links reflectors sets it for what it receives from them.
- The older `Location(const CCallsign &, double lat, double lon)` stays for
  existing plugins. It only updates the last heard list; such a position is
  not used anywhere else.

### Dynamic modules of DMR clients

A plugin whose clients derive from `CDmrmmdvmClient` gets its slots, static
and dynamic modules and their display on the dashboard. The time a dynamic
module stays linked comes from `CDmrmmdvmClient::DynamicTimeout()` (seconds,
0: never), which `IsSlotDynamicExpired()` and `GetSlotDynamicLeft()` (the
expiry the dashboard shows) use. By default it is `[MMDVM] DynamicTimeout`.
A plugin with a timeout of its own overrides it in its client, e.g. with the
value its protocol read from its ini section:

```cpp
unsigned DynamicTimeout(void) const override { return m_Protocol->DynamicTimeoutSeconds(); }
```

It is called from the dashboard and admin threads too, so keep the value
atomic (as `s_DynamicTimeout`). On a reload with another time, notify the
dashboards (`NotifyNodeUpdated` for each client), as
`CDmrmmdvmProtocol::LoadDynamicTimeout` does for `[MMDVM]`.

### Logins

`ECredService` takes any service name of 1 to 16 lower case letters and
digits, so a plugin can keep its logins in the credential database with
`ECredService("foo")`.

## Admin Socket

- Its own commands work by their name (`{"cmd": "foo_list", ...}`) or aimed at
  one plugin:
  `{"cmd": "plugin", "name": "Foo", "command": "foo_list", ...}`.
- `status` contains `plugins`: `[{name, description, active, ui}]`, plus the
  fields from `AdminStatus()`.
- `tg_list` with `"protocol": "foo"` (the name in lower case) or `"all"`.

## Admin Dashboard

The dashboard holds nothing specific to a plugin. For each active plugin it
draws the sections from `status.plugins[].ui` into an area of the admin page of
their own, with entries in the index. All calls go over the dashboard's WebSocket
as the admin command `plugin` (`{"cmd": "plugin", "name": ..., "command": ...}`).

The description (`AdminUi()`) is an array of sections:

```json
[
  {
    "id": "users",
    "title": "Foo users",
    "list":   { "command": "foo_user_list", "rows": "users", "empty": "No users" },
    "columns": [
      { "key": "name",  "label": "Name", "source": "source" },
      { "key": "since", "label": "Since", "format": "time" }
    ],
    "form": {
      "command": "foo_user_add",
      "submit": "Add user",
      "fields": [
        { "name": "name", "label": "Name", "required": true, "width": "s" },
        { "name": "password", "label": "Password", "type": "password", "width": "m" }
      ]
    },
    "remove": { "command": "foo_user_remove", "key": "name", "arg": "name" }
  }
]
```

| Field | Meaning |
|---|---|
| `list.command` | the command that returns the rows; the dashboard calls it when the page opens, every 10 s and after each change |
| `list.rows` | the array in the answer |
| `columns[].format` | `text` (default), `list` (array, comma separated), `time` (Unix time), `bool` |
| `columns[].source` | a field holding `"db"`/`"ini"`; with `"db"` the cell gets "(database)" |
| `form` | input fields; submitting calls `command` with the fields as arguments |
| `remove` | a button per row; calls `command` with `{arg: row[key]}` |

Everything that comes from the plugin or from its answers is written into the
page escaped; the plugin supplies no HTML and no JavaScript.

Open:

- more building blocks: buttons without a row (e.g. "Reconnect"), select
  fields, a confirmation before removing
- sections of its own on the public pages (not only on the admin page)?

## Building

A plugin lives in a directory of its own with a `Makefile` that expects the
urfd sources in `URFD=` and takes over their `urfd.mk` (DHT, debug):

```sh
make -C plugins/foo URFD=$PWD/reflector
```

- Compiled with `-fPIC`, linked with `-shared`, without the urfd objects: the
  symbols come from the `urfd` executable at run time.
- Docker: every `plugins/<name>/` with a `Makefile` is built in the image and
  put into `/usr/local/lib/urfd/`.
- Natively: `make plugins` in `reflector/` builds every `plugins/<name>/`,
  `make plugins-install` (`PLUGINDIR=`, default `/usr/local/lib/urfd`) copies
  the shared objects, `make plugins-clean` cleans them. The Docker image uses the
  same targets.
- A plugin directory that is a git clone is pulled by `setup.sh update`.

## Testing

A plugin can bring end-to-end tests in its own `tests/e2e/` (an `e2e.conf`,
pytest files, config fragments, optional protocol clients for the
cross-protocol matrix); urfd-ng's e2e suite finds them when the plugin is
checked out under `plugins/<name>/` and runs them with its own groups. The
format is in [tests/e2e/README.md](../tests/e2e/README.md#plugin-tests).

## Limits

- one protocol per plugin
- loaded at start only, no loading or unloading at run time
- `inicheck` does not know plugin sections and only notes them
- License: urfd is GPLv3. A plugin runs in the same process and uses the
  classes of urfd. Whoever passes a plugin on (as a binary) most likely passes
  on a work that falls under the GPL as a whole; whoever only runs it
  themselves passes nothing on.
