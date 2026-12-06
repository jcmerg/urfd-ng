# End-to-end tests

Docker stacks of two reflectors (urfd-a, urfd-b), their transcoders (tcd-a, tcd-b) and a
runner with protocol simulators (D-Star, DMR, YSF, NXDN, P25, M17, USRP, SVX, OpenBridge).
The images are built from the checkout this directory lives in, including the plugins
checked out under `plugins/` and `tcd/plugins/`.

Requirements: Docker (with Compose), bash, rsync, python3 on the host.

```sh
cd tests/e2e
E2E_FIXTURES=/path/to/fixtures ./run_all.sh -q svx ipv6 obp   # some groups
./run_all.sh -p -q                                            # all groups, four stacks at a time
```

- `E2E_FIXTURES`: the directory of the speech samples (`en_male.raw`, `en_female.raw`,
  `de_female.raw`, `tone1k_-20dBFS.raw`: 8 kHz mono s16le), default `fixtures/`; it is
  mounted at `/e2e/fixtures` in the runner.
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
