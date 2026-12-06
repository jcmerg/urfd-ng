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
- The base configuration loads no external codec plugin: tests that transcode AMBE
  (D-Star, DMR/YSF/NXDN) need one and fail without it.
- Results go to `out/results/`, logs to `out/logs/` (both git ignored).

The groups and options are listed at the top of `run_all.sh`, single stacks are handled
with `stack.sh`.
