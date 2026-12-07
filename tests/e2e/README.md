# End-to-end tests

Docker stacks of two reflectors (urfd-a, urfd-b), their transcoders (tcd-a, tcd-b) and a
runner with protocol simulators (D-Star, DMR, YSF, NXDN, P25, M17, USRP, SVX, OpenBridge).
The images are built from the checkout this directory lives in, including the plugins
checked out under `plugins/` and `tcd/plugins/`.

Requirements: Docker (with Compose), bash, rsync, python3 on the host.

```sh
cd tests/e2e
./run_all.sh -q svx ipv6 obp   # some groups
./run_all.sh -p -q             # all groups, four stacks at a time
```

- The speech samples (`en_male`, `en_female`, `de_female`: 8 kHz mono, `.raw` s16le and
  `.wav`, active speech at -20 dBFS) are in `fixtures/`, made by `fixtures/make.sh` from
  LibriSpeech (CC BY 4.0) and Mozilla Common Voice (CC0); sources, attribution and
  licences in `fixtures/LICENSE`. `E2E_FIXTURES=<dir>` mounts other samples with the same
  names at `/e2e/fixtures` in the runner instead.
- `URFD_NG`: build the images from another checkout; `E2E_NO_BUILD=1`: use the images as
  they are.
- AMBE (D-Star, DMR/YSF/NXDN) comes from a codec plugin: the base configuration loads only
  tcd's own vocoders (OP25, Codec2) and no AMBE device (`DeviceSerial = none`). A codec
  plugin checked out under `tcd/plugins/<dir>` with `tests/e2e/e2e.conf` and
  `E2E_CODEC_AMBE=1` adds itself to tcd-a and tcd-b (its overlays); the first one
  (`E2E_CODEC="<dir> ..."` chooses and orders them) is also the runner's vocoder for AMBE
  (`VOCODER_PLUGIN`) and may set its own PESQ floors (`tests/e2e/floors.py`, a dict
  `FLOORS`; the names and defaults are in `lib/floors.py`). Without one the tests marked
  `@pytest.mark.needs_ambe` are skipped ("no AMBE codec plugin"); the rest runs, tcd
  transcodes P25, M17, USRP and SVX among themselves.
- Results go to `out/results/`, logs to `out/logs/` (both git ignored).

The groups and options are listed at the top of `run_all.sh`, single stacks are handled
with `stack.sh`.
