# End-to-end tests

Docker stacks of two reflectors (urfd-a, urfd-b), their transcoders (tcd-a, tcd-b) and a
runner with protocol simulators for D-Star, DMR, YSF, NXDN, P25, M17, USRP, SVX and
OpenBridge. The images are built from the checkout this directory lives in, including the
plugins checked out under `plugins/` and `tcd/plugins/`; plugins bring their own test groups
(see [Plugin tests](#plugin-tests)).

## Requirements

- Docker with Compose v2 (BuildKit), bash, rsync and python3 on the host. It is tested on
  macOS with Docker Desktop (the scripts keep to bash 3.2 and to what BSD and GNU tools both take).
  On Linux the containers write parts of `out/` as root, so a later run may need
  `sudo rm -rf tests/e2e/out` first.
- For AMBE transcoding (D-Star, DMR, YSF, NXDN through tcd) a tcd codec plugin with e2e
  tests, checked out under `tcd/plugins/<dir>` (for example the mbelib-neo plugin, see
  [tcd/plugins/README.md](../../tcd/plugins/README.md)). Without one, the tests marked
  `needs_ambe` are skipped ("no AMBE codec plugin") and the rest runs: tcd then has only
  its built-in vocoders (OP25 for P25, Codec2 for M17) and transcodes P25, M17, USRP and SVX
  among themselves.
- A full run (`-p`, slow tests included) takes about an hour.

## Running

```sh
cd tests/e2e
./run_all.sh                    # every group, one after the other
./run_all.sh svx ipv6 obp       # these groups
./run_all.sh -p                 # the groups at once, each in its stack
./run_all.sh -p -q              # quick: without the slow tests, and without matrix and links
./run_all.sh --list             # every group with "core" or the plugin directory it comes from
./run_all.sh -p -q $(tools/affected_groups.sh main)   # the groups a change against main touches
```

- `-p` runs each group in a stack of its own, at most `E2E_MAX_PARALLEL` stacks at a time
  (default 4, `0`: all). Each stack has two tcds coding in software and a runner rating
  with PESQ, so more stacks starve each other's timing. The output of each group goes to
  `out/logs/<group>.log`, with a summary at the end. `private`, the longest group, runs as
  four stacks then: `private-calls`, `private-messages`, `private-links` and `private-rest`
  (each can be named; `tools/private_parts_check.sh` checks that every test is in one part).
- `./run_all.sh access-asan` runs `<group>-asan`, a core group on the sanitizer images (built
  first, `E2E_NO_BUILD=1` skips that), in a stack of its own, the reports in
  `out/results/<group>-asan/sanitizer.txt`.
- `-q` leaves out the tests marked `slow` (they mostly wait for timers: keepalives,
  timeouts, lockouts, a restart) and, when no group is named, the `matrix` and `links`
  groups. For a change `-p -q` is enough; a release run takes everything.
- `run_all.sh` builds the images the chosen groups need first (`build.sh`).
  `E2E_NO_BUILD=1` uses the images as they are; `URFD_NG=<dir>` builds them from another
  checkout (for example a git worktree); `JOBS` sets the compiler jobs of the whole build
  (default 6).
- `E2E_FIXTURES=<dir>` mounts other speech samples with the same file names at
  `/e2e/fixtures` in the runner instead of `fixtures/`.
- The exit code is 0 when every group passed.

### Core groups

| Group | What it tests |
|---|---|
| `dstar` | DExtra, DPlus and DCS: bit-exact on a module without transcoding, through tcd on a transcoded one |
| `dmr` | the MMDVM (Homebrew) master and DMR+, talkgroups, the echo, the MMDVM client |
| `ysfnxdn` | YSF and NXDN, DG-ID routing |
| `ysfvw` | YSF voice in VW mode (IMBE) |
| `p25m17usrp` | P25, M17 and USRP (AllStar) |
| `svx` | SvxLink nodes on the SVX server and the SvxReflector client between urfd-a and urfd-b |
| `lost` | short gaps in D-Star and DMR streams filled by urfd |
| `ambe`, `ambemany`, `ambe3000` | tcd's AMBE device handling against pretend DV3003/DV3000 sticks (`tools/fake_ambe.py`, `tools/ambe_stack.sh`), no hardware needed; `ambemany` also runs tcd against a reflector that is a script (`tools/tcd_link.py`: private channels, a vocoder for only one of D-Star and DMR) |
| `report` | tcd's stream report in the last heard entries |
| `obp` | urfd-a's OpenBridge against HBlink3, HBlink4, FreeDMR and a Python peer, with the Python peer also private calls and messages (`tools/obp_run.sh`) |
| `dcszero` | a DCS reflector that sends only stream id 0 (`tools/dcszero_run.sh`) |
| `svxpause` | an SvxReflector whose talker pauses mid-talk, the link's UDP heartbeats and its login after a timeout (`tools/svxpause_run.sh`) |
| `standby` | a standby tcd taking over from tcd-a (`tools/standby_run.sh`) |
| `multiref` | one tcd for both reflectors (`tools/multiref_run.sh`) |
| `tcdcodecs` | P25 and M17 on tcd's built-in vocoders, per tcd-a configuration `op25`, `nop25`, `nobuiltin` (`tools/tcdcodecs_run.sh`) |
| `modaccess` | per-module protocol access and `HideUnlisted` |
| `access` | `[Access]`: who may link, listen and talk, `until` and reloads, a program that decides live and has the logins (`Backend = api`), `docs/examples/gate.py` (`tools/access_run.sh`) |
| `service` | the operator's own programs (`[Service.<id>]`) on the WebSocket path `/service`: login, broken messages, reloads, texts from and to radios, M17 and a DMR network, `docs/examples/echo.py`; and together with `[Access]`, translated texts and `[APRS]`, over a reload and a restart (`tools/service_run.sh`) |
| `aprs` | the `[APRS]` upload to a pretend APRS-IS server in the runner (`tools/fake_aprsis.py`, `tools/aprs_run.sh`) |
| `private` | private calls and messages (`[Private]`) between hotspots and M17 clients, and over MMDVMClient connections to two simulated masters: who hears them, the slots, late entry, logouts, and that nothing about them shows; without tcd, with a frozen one, a standby one, one for both reflectors and one with a pretend AMBE device (`tools/private_run.sh`, in phases) |
| `ipv6` | every protocol over IPv6, audio between IPv4 and IPv6 clients |
| `ipv4only` | both reflectors without IPv6 |
| `matrix`, `matrix6` | the cross-protocol matrix: every protocol to every other (`tests/matrix.py`), over IPv4 or IPv6 |
| `links`, `links6` | the interlinks between urfd-a and urfd-b (`tests/links.py`) |
| `asan` | the matrix and the link tests on sanitizer builds, a summary in `out/results/asan/sanitizer.txt` |

`ipv4only`, `matrix6`, `links6` and `asan` run only when named.

## Choosing codec plugins

A codec plugin takes part in the core groups when its `tests/e2e/e2e.conf` sets
`E2E_CODEC_AMBE=1`. By default every such plugin is used, in the alphabetical order of their
directory names. `E2E_CODEC` chooses and orders them:

```sh
E2E_CODEC="mbelib-neo" ./run_all.sh -p -q
E2E_CODEC="plugin-x mbelib-neo" ./run_all.sh -p -q
```

- All listed plugins are loaded into tcd-a and tcd-b. On tcd-a the first one leads (its
  `Codec*` lines win), on tcd-b the last one, so two plugins run side by side with a
  different one leading on each transcoder.
- The first one is also the runner's reference vocoder for AMBE (`VOCODER_PLUGIN`) and
  sets the quality floors (see [Quality floors](#quality-floors)).
- A codec plugin's own groups run with that plugin first and the others in their order,
  also with `E2E_CODEC` (tcd-b then leads with the last of the others), so they measure the
  plugin they belong to (`stack.sh` up, `e2e_lead_codec` in
  [lib/discover.sh](lib/discover.sh)). The core groups and the groups of the other plugins
  keep the order above.
- The groups of a codec plugin that `E2E_CODEC` leaves out are skipped with one line
  each (`skip <group>: codec plugin <dir> is not in E2E_CODEC`), and its overlays stay out
  of tcd.
- A name in `E2E_CODEC` without a `tests/e2e/e2e.conf` is an error.

## Plugin tests

A plugin (urfd plugin under `plugins/<dir>`, tcd codec plugin under `tcd/plugins/<dir>`)
takes part when it has `tests/e2e/e2e.conf`; a plugin that is not checked out simply has no
groups. Nothing in the core suite names a plugin.

### Directory layout

```
<plugin>/tests/e2e/
  e2e.conf                   the description, sourced by bash (below)
  test_*.py                  the plugin's pytest files
  floors.py                  optional, codec plugins: PESQ floors for the core tests
  clients/                   optional: protocol clients, put on the runner's PYTHONPATH
  overlay/base/<container>/<file>    ini fragments applied to every stack
  overlay/<group>/<container>/<file> ini fragments applied to that group's stack only
  run_<group>.sh, watch.sh   optional scripts (E2E_RUN, E2E_WATCH)
  Dockerfile.<x>             optional extra image (E2E_IMAGE)
```

`<container>` is `urfd-a`, `urfd-b`, `tcd-a` or `tcd-b`, `<file>` the file in that
container's config directory (`urfd.ini`, `tcd.ini`, ...). A fragment for a file the base
config does not have creates it.

In the runner each discovered plugin's `tests/e2e/` is mounted read-only at
`/e2e/plugins/<dir>`, and its `clients/` is added to `PYTHONPATH` (after `/e2e/lib`).

### e2e.conf

Shell variables; group names with `-` use `_` in the variable names. An example with
every key:

```sh
# A codec plugin: tcd-a and tcd-b load it (overlay/base), the core groups use it for AMBE
E2E_CODEC_AMBE=1
# path globs, relative to the urfd-ng checkout, whose change selects this plugin's groups in
# tools/affected_groups.sh. Plugins are separate git-ignored checkouts, so their own path never
# shows in urfd-ng's `git diff`: declare the urfd-ng paths that affect the plugin here
E2E_AFFECTS="tcd/CodecPlugin* tcd/Controller*"
# a client the cross-protocol matrix (tests/matrix.py) adds as one more protocol:
# module:Class in clients/ (interface in lib/plugins.py)
E2E_MATRIX_CLIENT="foo:FooClient"

# the plugin's groups; a name must not be taken by the core or another plugin
E2E_GROUPS="foo foo-direct foo-old"

E2E_FILES_foo="test_foo.py"                # pytest files of the group, in this directory
E2E_OVERLAY_foo_direct="overlay/foo-direct" # fragments for this group's stack
E2E_FILES_foo_direct="test_foo.py"
E2E_RUN_foo_old="run_old.sh"               # the group runs this script instead of pytest
E2E_IMAGE_foo_old="Dockerfile.old"         # built on top of the tcd image for this group
E2E_WATCH_foo="watch.sh"                   # runs on the host while the group runs
```

| Key | Meaning |
|---|---|
| `E2E_GROUPS` | the plugin's group names, space separated |
| `E2E_FILES_<group>` | the pytest files the group runs (`pytest -q /e2e/plugins/<dir>/<file> ...` in the runner) |
| `E2E_OVERLAY_<group>` | a directory of fragments applied after the base overlays, for this group only |
| `E2E_RUN_<group>` | a script that runs the group instead of `E2E_FILES`, called as `<script> <stack>` |
| `E2E_WATCH_<group>` | a script started on the host after the stack is ready, stopped when the group ends, called as `<script> <stack>` |
| `E2E_IMAGE_<group>` | a Dockerfile in this directory: `build.sh` builds `urfd-e2e-<group>:<tag>` from it with the build arg `TCD_IMAGE` (the suite's tcd image) |
| `E2E_AFFECTS` | path globs for `tools/affected_groups.sh` |
| `E2E_CODEC_AMBE` | `1`: a codec plugin for AMBE (see [Choosing codec plugins](#choosing-codec-plugins)) |
| `E2E_MATRIX_CLIENT` | `module:Class` of a protocol client in `clients/` that `tests/matrix.py` adds to the matrix (interface in [lib/plugins.py](lib/plugins.py)) |

An `e2e.conf` that does not source, two plugins with the same directory name and a group
name taken twice stop the suite with a message naming the places. `e2e.conf` is sourced
in its own directory with only `PATH` and `HOME` of the caller's environment.

A complete example is the mbelib-neo plugin's `tests/e2e/`: a codec plugin with its
overlays, floors, three pytest groups and one group with its own run script and image.

### Fragments

The overlays are ini fragments applied by `tools/ini_patch.py`, one line each (`#` starts a
comment):

| Line | Effect |
|---|---|
| `Key = value` | replaces every line of `Key` (several lines of one key in a fragment replace them together) |
| `Key = -` | removes `Key` |
| `+Key = value` | appends a line after the last line of `Key`, for repeatable keys (`CodecPlugin`, `Load`) |
| `[Section]` | scopes the following keys to that section; a missing section is added at the end |

A codec plugin's base overlay for `tcd-a/tcd.ini` and `tcd-b/tcd.ini` names its `.so` by
absolute path (the images install it in `/usr/local/lib/tcd/`); `stack.sh` takes the first
`CodecPlugin` path of the `tcd-a` overlay as the runner's reference vocoder:

```ini
+CodecPlugin = /usr/local/lib/tcd/foo_codec.so
CodecDStar = foo
CodecDMR = foo
```

Order: the core config, then a config variant (`E2E_VARIANT`, see
[config-variants/README.md](config-variants/README.md)), then the base overlays of the
codec plugins (in `E2E_CODEC` order on tcd-a, reversed on tcd-b), then those of the other
plugins (alphabetical), last the group's own overlay. `./stack.sh --dry-run up <name>
<octet>` writes a stack's config to `out/stacks/<name>/config/` and prints the overlays
applied, without starting anything.

### Quality floors

The core tests ask for the PESQ floor of a transcoded path by name
(`floors.get("dstar_dmr_tandem")`, [lib/floors.py](lib/floors.py)): the names, their
meaning and the defaults are in `DEFAULTS` there. A codec plugin overrides any of them in
its `tests/e2e/floors.py`:

```python
FLOORS = {
    "dstar_tc": 2.6,
    "dstar_dmr_tandem": 2.0,
}
```

Only the first codec plugin's floors count; names it leaves out keep the default. Floors
that do not depend on the AMBE codec (Opus/SVX, bit-exact margins) are constants in the
tests. A plugin's own tests use their own values: a plugin test that does `import floors`
gets the plugin's own `floors.py` (its directory comes first on `sys.path`), not
`lib/floors.py`.

### Markers and timeout

`lib/e2e_pytest.py` is loaded into every pytest run in the runner (core tests, plugin tests
and the pytest runs of `E2E_RUN` scripts):

- `@pytest.mark.needs_ambe`: the test needs an AMBE vocoder (D-Star or DMR transcoded by
  tcd, or AMBE coded by the runner's vocoder); skipped without a codec plugin.
- `@pytest.mark.slow`: the test mostly waits for timers; skipped with `-q`.
- `@pytest.mark.phase("<name>")`: the test runs only in that phase of its group (`E2E_PHASE`,
  set by the group's run script).
- A test that hangs fails after 600 s (pytest-timeout); `@pytest.mark.timeout(<s>)` gives a
  test longer.

### Run and watch scripts

`E2E_RUN` and `E2E_WATCH` scripts run on the host with the working directory `tests/e2e`
and get the stack name as their argument and this environment:

| Variable | Value |
|---|---|
| `E2E_STACK` | the stack's name (the group's name) |
| `E2E_PROJECT` | the Compose project, `e2e-<stack>` |
| `E2E_URFD_A`, `E2E_URFD_B`, `E2E_TCD_A`, `E2E_TCD_B`, `E2E_RUNNER` | the container names (`e2e-<stack>-urfd-a-1`, ...) |
| `E2E_DIR` | the plugin's `tests/e2e` directory |
| `E2E_ROOT` | the suite's directory (`tests/e2e`), for `stack.sh` and `out/` |
| `E2E_TAG` | the image tag (default `latest`) |
| `E2E_IMAGE` | the group's extra image `urfd-e2e-<group>:<tag>`, empty without `E2E_IMAGE_<group>` |

A run script fails the group with a non-zero exit; it can run pytest in the runner with
`"$E2E_ROOT/stack.sh" exec "$E2E_STACK" pytest -q /e2e/plugins/<dir>/<file>` and should
put its results under `out/results/<group>/`. A watch script is stopped with `TERM`, which
reaches only the script itself: a watcher that starts children traps `TERM` and stops them.

## Stacks and networks

Each group runs in a stack of its own, the Compose project `e2e-<group>` on the network
`172.30.<octet>.0/24` and `fd00:30:<octet>::/64` (octets from 51 up, one per group of a
run):

| Container | Address | |
|---|---|---|
| urfd-a | `.10`, `::10` | the reflector under test (second IPv4 address `.11`) |
| tcd-a | (urfd-a's) | shares urfd-a's network namespace |
| urfd-b | `.20`, `::20` | the second reflector, for interlinks |
| tcd-b | (urfd-b's) | shares urfd-b's network namespace |
| runner | `.100`, `::100` | protocol clients, pytest, PESQ/STOI, the `vocoder` tool |

The base configs are in `config/` (placeholder callsigns and IDs only), the neutral
variants in `config-variants/`. `stack.sh` handles single stacks:

```sh
./stack.sh up dstar 31              # network 172.30.31.0/24
./stack.sh exec dstar pytest -q tests/test_dstar.py
./stack.sh logs dstar urfd-a
./stack.sh down dstar
```

`E2E_TAG=<tag>` uses the images `urfd-e2e*:<tag>` (`./build.sh [<checkout>] [<tag>]`),
`E2E_ASAN=1` the sanitizer images.

## Results

Everything generated goes to `out/` (git ignored): `out/results/<group>/` (JSON per test,
WAV of the received audio), `out/logs/` (build and group logs), `out/stacks/<name>/` (the
stack's config and Compose override), `out/e2e-<group>/` (the containers' logs).

## Self test

```sh
selftest/run.sh
```

checks the plugin discovery, `--list`, the overlay order and the compose override against
the fixture plugins in `selftest/plugins/` (`E2E_PLUGIN_DIRS`, colon-separated plugin
directories, points discovery there). It needs no Docker. `python3 -m pytest
tools/test_ini_patch.py` (pytest on the host) tests the fragment syntax.

## Checking a DMR network by hand

`tools/bm_private.py --config FILE` logs in to a DMR master as a hotspot, makes a private
call to 9990 (the parrot) and reports whether the answer came as a private call from 9990, or
what came instead (see `-h` for the config file). It logs in to a real network, so only the
operator runs it, by hand; no test does. `python3 -m pytest tools/test_bm_private.py` tests it
against the simulated master, needing neither urfd nor Docker.

## Third-party material

- **Speech samples** in `fixtures/`: LibriSpeech (CC BY 4.0) and Mozilla Common Voice
  (CC0), made by `fixtures/make.sh`; sources, attribution and licences in
  [fixtures/LICENSE](fixtures/LICENSE). The 1 kHz tone is generated.
- **pesq** and **pystoi** are installed with pip when the runner image is built, not
  shipped here. pesq implements ITU-T P.862; its use is subject to the ITU-T terms for
  P.862.
- **Codec2** (LGPL-2.1): the runner's `vocoder` is built from tcd's own copy in
  `tcd/codec2/`.
- **HBlink3, HBlink4, FreeDMR** (GPL-3.0) for the `obp` group are cloned and built from
  pinned upstream commits by `tools/obp_peers.sh`; nothing of them is in this repository.
- **playwright-core** (Apache-2.0) is installed with npm for the screenshot tool in
  `tools/screenshots/`, not shipped here.
