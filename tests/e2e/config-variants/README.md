# Config variants

`E2E_VARIANT=<name> ./stack.sh up <stack> <octet>` copies `config/` as always, then patches it with
`config-variants/<name>/<dir>__<file>`: each `Key = Value` line replaces that key in
`<dir>/<file>` of the stack's config (`Key = -` removes it, `+Key = Value` adds a line, a
`[Section]` line scopes the keys after it), see `tools/ini_patch.py`.

- `ipv4only`: urfd-a and urfd-b without `IPv6Binding`/`IPv6External` (run_all.sh group `ipv4only`: nothing over IPv6, IPv4 as before)
- `op25`, `nop25`, `nobuiltin`: tcd-a with tcd's own vocoders, with both `CodecPlugin` lines, without the `op25` line, without either (run_all.sh group `tcdcodecs`, `tools/tcdcodecs_run.sh`, `tests/test_tcdcodecs.py`)
- `modaccess`: urfd-a with module P (transcoded, tcd-a too) open to M17 only (`ProtocolsP = M17`) and `HideUnlisted = P` (run_all.sh group `modaccess`, `tests/test_module_access.py`)
- `access`: urfd-a with rules in `[Access]` for modules S, T and A, private calls on and no `MaxTxT` (run_all.sh group `access`, `tools/access_run.sh`, `tests/test_access.py`)
- `service`: urfd-a with eight `[Service.<id>]` sections, module E with a `MaxTx` and hidden stations, private calls on and a DMR network (`[MMDVMClient.NET1]`) in the runner (run_all.sh group `service`, `tools/service_run.sh`, `tests/test_service.py`)
- `aprs`: urfd-a with `[APRS]` on, logging in to the runner (`tools/fake_aprsis.py`), modules A and B reporting, and `[MMDVM]` passwords for the APRS test stations Q0APA ... Q0APH of `dmrid.dat` (run_all.sh group `aprs`, `tools/aprs_run.sh`, `tests/test_aprs.py`)
- `private`: urfd-a and urfd-b with `[Private]` on and tcd-a with 8 private channels (run_all.sh group `private`, `tools/private_run.sh`, `tests/test_private.py`, `tests/test_private_links.py`)
