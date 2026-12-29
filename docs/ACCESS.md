# Access: who may listen and talk

**English** | [Deutsch](ACCESS.de.md)

Without a section `[Access]` everybody may listen and talk, as far as the
[whitelist and blacklist](CONFIGURATION.md#white--and-blacklist) and
[`Protocols<M>`](CONFIGURATION.md#module-access-by-protocol) allow it. With it, rules decide for a
person, a mode, a module and a time. They stand in `urfd.ini`, in a database, or a program decides.

- [Rules in urfd.ini](#rules-in-urfdini), [which rule counts](#which-rule-counts), [what a no does](#what-a-no-does)
- [Rules from a database](#rules-from-a-database)
- [A program decides](#a-program-decides)
- [Only with a login](#only-with-a-login), also for D-Star, YSF and M17
- [What it can and cannot do](#what-it-can-and-cannot-do), [log and admin page](#log-and-admin-page), [all settings](#all-settings)

## Rules in urfd.ini

A module S for a closed group, the rest open:

```ini
[Access]
Default = allow
Rule1 = *; modules=S; listen=no
Rule2 = N0CALL; modules=S
Rule3 = 1234567; modules=S; until=2030-01-10T18:00
```

Everybody may listen but only two may talk on A:

```ini
[Access]
Rule1 = *; modules=A; talk=no
Rule2 = N0CALL; modules=A
Rule3 = 1234567; modules=A
```

Nobody gets in except those named:

```ini
[Access]
Default = deny
Rule1 = N0CALL
Rule2 = 1234567
Rule3 = 12345*; mode=MMDVM; modules=ABC-; talk=no
```

A rule says first who it is for, then what holds, with `;` between:

| Part | Missing | Meaning |
|---|---|---|
| who | required | a DMR ID, a callsign without a suffix, a beginning with `*` (`N0*`, `12345*`), `*` for everybody, or [`link`](#links-to-other-networks) |
| `ip=` | any | the address of the link: one (`192.0.2.7`, `2001:db8::7`) or a network (`192.0.2.0/24`, `2001:db8:1:2::/64`) |
| `mode=` | all | one or more protocols, as in `DCS,DExtra,DPlus`, by the names in [Blocking protocols](CONFIGURATION.md#blocking-protocols) (`MMDVM`, `M17`, `SVX`, `DCS` ...) |
| `modules=` | all | module letters; `-` stands for private calls and texts |
| `listen=` | `yes` | `yes`, `no`, [`ask`](#a-program-decides) or [`login`](#only-with-a-login) |
| `talk=` | `yes` | the same, or `login`; with `listen=no` it is `no` as well, with `listen=login` it is `login` |
| `from=`, `until=` | always | UTC, `2030-01-10` or `2030-01-10T18:00`; from `until` on the rule no longer counts |

`Default` holds for whom no rule counts: `allow`, `listen` (no talking) or `deny`.

**`Default = deny` and `listen` also stop private calls and texts,** to other stations, to
[services](SERVICES.md) and to the numbers of `[APRS]`. Who should be able to use them needs a rule
that covers `-`: one without `modules=`, or one with it, like `modules=ABC-`.

**A module for some protocols only** is better closed with [`Protocols<M>`](CONFIGURATION.md#module-access-by-protocol):
no rule for a callsign opens it then, and it holds for links to other networks as well. Rules come after it.

## Links to other networks

The links urfd has to other reflectors and networks are nobody's station. Only a rule for `link` is for them;
without one they may do everything, also with `Default = deny`:

```ini
[Access]
Rule1 = link; mode=MMDVMClient; modules=A; talk=no
Rule2 = link; modules=P; listen=no
```

The MMDVMClient connections get what is on A and bring nothing in. No link gets anything of P or brings
anything there.

- `listen` is what goes out to the link, `talk` what comes in from it. `listen=no` closes both ways.
- These are links: `MMDVMClient`, `OpenBridge`, `DCSClient`, `DExtraClient`, `DPlusClient`, `YSFClient`,
  `SvxReflector`, `USRP`, `URF`, `XLXPeer`, and the reflectors linked by `M17` or `DCS`.
- `mode=`, `modules=` with `-` for private calls and texts, `from=` and `until=` work as above; `ip=`, `ask` and
  `login` do not. One of several MMDVMClient connections cannot be named.
- A link stays up, it only carries nothing there. What goes out to it changes with the next transmission.

## Which rule counts

Only one rule counts, the most exact one. The order of the lines does not matter otherwise.

1. **Who**: first a rule for the DMR ID itself or for the callsign, then one for another ID of the same
   callsign, then the longest beginning (`1234*` before `12*`), then `*`.
2. Among those a rule with `ip=` before one without, the smaller network first.
3. Then a rule with `mode=` before one without.
4. Then a rule with `modules=` before one without.
5. When that is still equal: one in `urfd.ini` before one in the database, then the earlier one.

A rule that has not begun or is over is as if it were not there.

```ini
[Access]
Rule1 = N0CALL; talk=no
Rule2 = N0CALL; mode=M17; modules=ST; talk=yes; until=2030-01-10T18:00
```

N0CALL may talk with M17 on S and T until that time, and nowhere else.

**A person with several IDs.** Many have two or three DMR IDs for one callsign. A rule for one of them
also counts for the others, and for the person on M17 or D-Star, where there are no IDs: urfd looks
the callsign up in the ID database. A rule for the callsign or for the ID in use goes first. So you
can allow a person and still refuse one ID:

```ini
[Access]
Default = deny
Rule1 = 1234568; talk=no
Rule2 = N0CALL
```

Both rules fit the ID 1234568 equally well, so the earlier one counts. Put the exception first, or make
it more exact with `mode=` or `modules=`.

In another mode than DMR a rule for an ID works only when the station is in the ID database.

## What a no does

- **Listening** is asked about the client that links: the login of the hotspot, the callsign of the
  M17 or D-Star client. **Talking** is asked about the station that transmits, whose hotspot has to be
  allowed to listen as well.
- M17, DCS, DExtra and DMR+ clients are refused or disconnected. A DMR hotspot stays logged in and only does
  not get that module. YSF, NXDN, P25 and SvxLink clients stay connected and hear nothing. A DPlus login
  names no module: it is refused when the client may not listen on any, else it gets those it may.
- A transmission that is not allowed is dropped, nobody hears it.
- A changed rule holds within a second, also for who is linked or talking.
- Whitelist, blacklist, passwords and `Protocols<M>` come first. A rule cannot allow what they refuse.
- **Who comes over a link** to another reflector or network was let in at the other end: no rule for a
  callsign counts, only one for [`link`](#links-to-other-networks). Announcements of a service are not asked.

## Only with a login

DCS, DExtra, DPlus, G3, YSF, NXDN, P25 and M17 send a callsign and no password. With `login` in a rule urfd
takes the proof from beside the protocol, and nothing changes in the hotspot:

```ini
[Access]
Rule1 = *; modules=S; talk=login
Rule2 = N0CALL; modules=S
```

| Rule | Without a login |
|---|---|
| `*; modules=S; talk=login` | hears S, cannot talk there |
| `*; modules=S; listen=login` | neither hears S nor talks there |
| `*; listen=login` | the same on every module, and sends no private calls or messages |

N0CALL is an exception here and needs no login. A link without a login stays connected; with `listen=login`
it is silent, and the dashboard says "login needed" there. As soon as the login is there it hears and talks, without linking again.

A link counts as logged in when one of these is true:

- **It has a password itself**: an MMDVM hotspot, an SvxLink node, a plugin's radio with an account.
- **The same callsign has such a login from the same internet connection.** A hotspot that is linked with
  DMR as well needs nothing more. This holds for 10 minutes after that login is gone, so a reconnect does
  not interrupt.
- **It was allowed on the login page.** As soon as a rule says `login` the dashboard has a page
  "Hotspot login". There
  one signs in with the DMR ID and password of `[MMDVM]` or the [credential database](CREDENTIALS.md),
  sees the links of the own callsign and picks one's own. The browser may be on another connection. It
  holds for `LoginDays` days, or until the address of the link changes, and can be taken back there. One stays signed in
  for an hour after the last click, or until "Sign out".

What to know:

- **An empty password does not count**, nor does a login with `RequireAuth = false`: nothing was checked.
- **The page needs HTTPS** ([HTTPS.md](HTTPS.md)); over plain HTTP it takes no password.
- **The same connection** is the same address, and with IPv6, where each device has its own, the same /64
  network. `LoginNet` says what counts beside the same address, all of it: `ipv6/64`, the default, is each
  IPv6 network of that size; `192.168.1.0/24` is this network, for hotspots in the operator's own one; `none`
  is nothing. `LoginNet = 192.168.1.0/24, ipv6/64` is both, without `ipv6/64` IPv6 is no longer compared by
  network. What was allowed on the page for a network taken out has to be allowed anew.
- **The callsign has to match as well**: behind one address of a mobile network there may be many people.
- **It proves the hotspot, not who speaks.** Whoever talks over a hotspot that is logged in can set any
  callsign, as with DMR.
- **An exception** like that for N0CALL counts for the callsign that speaks, and anybody can set that one. Make
  few of them.
- **An exception with an address** is safer, for repeaters and gateways with a fixed one:
  `Rule3 = *; ip=192.0.2.7; modules=S`. A rule with a callsign goes before it.
- **A repeater of the repeater plugin** has no password of its own. Except its mode, for example
  `Rule3 = *; mode=IPSC; modules=S`.
- **Taking a permission away**: a link allowed on the page stays allowed until its end, also when its password
  is removed. A rule `N0CALL; talk=no` stops it at once.
- **What is kept**: callsign, address and end of each link allowed on the page, in `logins.dat` next to
  `urfd.ini`, until it is over. There is no history.

## Rules from a database

A web page or a member list can write the rules into a table. SQLite, MySQL/MariaDB and PostgreSQL
work, as for the [credential database](CREDENTIALS.md):

```ini
[Access]
Default = listen
Rule1 = N0CALL
Backend = sqlite
Path = /usr/local/etc/urfd/credentials.db
```

Rules in `urfd.ini` go on counting. A missing `Path`, `Host`, `Port`, `Database`, `User`, `Password` or
`Timeout` is taken from `[Credentials]`, so one database can hold both tables: `urfd_credentials` with
who can log in, `urfd_access` with what they may do.

urfd reads the table every `Refresh` seconds (default 60), at a reload at once. It creates it when the
database user may. Otherwise create it yourself; for reading, `SELECT` is enough:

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

-- PostgreSQL: the same without "DEFAULT CHARSET = utf8mb4", and
--   id INTEGER GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY
```

The columns mean what the parts of a rule mean; `*` stands for all, and a row with `enabled` 0 is left
out. The two examples from above as rows:

```sql
INSERT INTO urfd_access (who, talk) VALUES ('N0CALL', 'no');
INSERT INTO urfd_access (who, mode, modules, valid_until) VALUES ('N0CALL', 'M17', 'ST', '2030-01-10T18:00');
```

- **A table from before 4.50.10** has 32 characters for `mode`. For a longer list widen the column, in MySQL
  `ALTER TABLE urfd_access MODIFY mode VARCHAR(255) NOT NULL DEFAULT '*';`, in PostgreSQL
  `ALTER TABLE urfd_access ALTER COLUMN mode TYPE VARCHAR(255);`.
- **A table without the column `ip`** works, its rows hold for every address. To use it, add the column:
  `ALTER TABLE urfd_access ADD COLUMN ip VARCHAR(64);`. urfd takes it at the next reading.
- **A row with a mistake** is left out, the others count. The log names its `id` once, the admin page
  shows how many there are and why.
- **At most 10,000 rows** count, the first ones by `id`.
- **Database down**: the rules read last stay. Right after a start there are none yet, then only those
  in `urfd.ini` and `Default` count. Give your own station a rule there.

## A program decides

A [service](SERVICES.md) with `Allow = access` can decide while urfd runs, for example by asking you
with a text on your radio. `gate.py` in [docs/examples](examples/README.md) does that.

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

With `Backend = api` the program is asked whatever no rule in `urfd.ini` settles. `Default` does not
count then. **Give your own station a rule:** after a restart of urfd without the program nobody else
gets in.

To have it asked only in some cases, keep another `Backend` and write `ask`:

```ini
[Access]
Service = gate
Rule1 = *; modules=S; talk=ask
Rule2 = N0CALL
```

### Question and answer

```json
{"type": "access", "ref": 81, "ask": "talk", "module": "S",
 "from": {"id": 1234567, "call": "N0CALL", "mode": "MMDVM", "via": "hotspot", "auth": "login"}}
```

```json
{"type": "access_result", "ref": 81, "decision": "allow", "ttl": 86400}
```

| Field | Meaning |
|---|---|
| `ask` | `listen` or `talk` |
| `module` | the module, `-` for private calls and texts |
| `from` | the station as in a [text](SERVICES.md#texts); `mode` is the protocol, as in a rule |
| `decision` | `allow`, `deny`, or `wait` when a person has to decide first |
| `ttl` | how many seconds the answer holds, 10 to 86400 (default) |

**An answer holds** for this station in this mode, on this module, for this question and with this
`auth`. So a yes to somebody with a password does not let in somebody who only uses the same ID. What
`auth` says is in [What an identity is worth](SERVICES.md#who-is-it-what-an-identity-is-worth).

**Until an answer comes** nobody new is let in, and a transmission is dropped to its end, not joined in
the middle. Who is linked or talks already goes on for `AskTimeout`.

| | Who asks for the first time | Who is linked or talks |
|---|---|---|
| no answer yet | stays out | goes on |
| `wait` | stays out | is stopped, until the decision comes |
| nothing within `AskTimeout` (1000 ms), or no program | `OnTimeout` | `OnTimeout` |

After `wait` the question stays open for 10 minutes, without it for 60 seconds. Then the station is
asked about again the next time it comes.

**`OnTimeout`**: `last` (default) takes the last answer, also an expired one, and `deny` without one;
`deny` and `allow` say it for everybody.

**`revoke`** takes answers back, with `who` as in a rule and for all modules when none is named:

```json
{"type": "revoke", "who": "N0CALL", "module": "S"}
```

**A long `ttl` with `revoke` is better than a short one.** When an answer runs out, the station is
asked about again, and what it says until the answer comes can be lost. Let the answer hold for a day,
and take it back when something changes.

Answers are kept in memory only, never on disk. They outlast a lost connection to the program, but not
a restart of urfd.

## What it can and cannot do

**Everybody can set any DMR ID in a radio,** and D-Star, YSF and M17 have no password. A rule keeps
order among people who mean well; `login` asks for a [login beside them](#only-with-a-login). For DMR and SvxLink a password of its own for each hotspot or node
makes it stronger ([credentials](CREDENTIALS.md)). For a module that is really closed combine a rule
with `Protocols<M>` and passwords.

Rules say what somebody may do, not what somebody did. urfd keeps no list of who was refused or let in,
apart from the lines in the log.

## Log and admin page

```
Access: 2 rules from urfd.ini, Default = deny
Access: N0CALL @ 192.0.2.7 may not listen on module S using protocol M17
Access: N0CALL may not talk on module S, rejecting stream from N0CALL
```

A refused link has a line at most once an hour for each address and module, a yes has none.

The admin page has a section "Access rules" while `[Access]` is there: where the rules come from,
whether the database or the program is connected, how many rules there are, when they were read, and
which rows were left out and why. It does not say whom they are about. For scripts it is
`access_status`, see [WEBSOCKET.md](WEBSOCKET.md#requests).

## All settings

| Key | Default | Meaning |
|---|---|---|
| `Default` | `allow` | for whom no rule counts: `allow`, `listen`, `deny`; not with `Backend = api` |
| `Rule<n>` | | a rule, numbered as you like |
| `Backend` | `ini` | `ini` (no database), `sqlite`, `mysql`, `postgresql`, `api` |
| `Table` | `urfd_access` | letters, digits and `_` |
| `Refresh` | `60` | seconds between two readings of the table (5 to 3600) |
| `Path`, `Host`, `Port`, `Database`, `User`, `Password`, `Timeout` | from `[Credentials]` | the database |
| `Service` | | the service that decides, with `Allow = access` |
| `AskTimeout` | `1000` | milliseconds an answer may take (100 to 30000) |
| `OnTimeout` | `last` | `last`, `deny` or `allow` |
| `LoginDays` | `30` | days a link stays allowed by the dashboard's login page (1 to 365) |
| `LoginNet` | `ipv6/64` | what counts as one connection beside the same address: `ipv6/64` (48 to 128), networks, `none` |

A reload takes over all of it. `inicheck` finds a rule it cannot read.
