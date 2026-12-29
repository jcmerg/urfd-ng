# Screenshots for the urfd-ng documentation

The images in `docs/images` (dashboard and tcd monitor, light and dark) are taken with sample
data instead of a live reflector: `mock.js` serves the real pages from the urfd-ng checkout
and plays urfd (WebSocket `/ws`, admin commands) and the tcd monitor (statistics over `/ws`,
`/api/...`). The images show placeholders only (N0CALL to N9CALL, DMR ID 1234567, URF123,
example.org) and, as codec plugin, mbelib-neo.

```sh
cd tests/e2e/tools/screenshots
npm install                              # ws, playwright-core
npx playwright-core install chromium     # once; without it shoot.js uses the installed Chrome
MOCK_PRIVATE=1 node mock.js &            # dashboard on :8081, tcd monitor on :8082 (default: this checkout)
node shoot.js out                        # eleven PNGs into out/
python3 -I shrink.py out small           # needs Pillow; down to 256 colours, about a third of the size
command cp -f small/*.png ../../../../docs/images/
kill %1
```

- `mock.js` reads the version from `reflector/Version.h` (urfd, tcd and the dashboard share
  one); after a release simply take the images again.
- New fields in the WebSocket or monitor JSON: add them to `mock.js` (laid out like
  `docs/WEBSOCKET.md` and `tcd/MonitorServer.cpp`), else the images stay incomplete.
- The locale is `en-US`, so the monitor formats numbers in English (`-21.1`, `184,233`).
- `shoot.js` switches the monitor to the compact view last; every page load starts in the
  card view again.
- Two reflectors on one tcd (`main`, `club`): `MOCK_MULTI=1 node mock.js &` and
  `SHOOT=multi node shoot.js out` take the monitor on the desktop and at 390 px, light and
  dark, with fixed channels and with balance. For checking only, not for `docs/images`.
  `MOCK_CLUB=hamclub1` in addition gives the second reflector a long name.
- `MOCK_PRIVATE=1` adds private channels to the tcd monitor, `tcd-monitor.png` shows the card of one.
- The login page: `MOCK_LOGIN=1 node mock.js &` and `SHOOT=login node shoot.js out`.
- More pictures of private channels: `MOCK_PRIVATE=1 node mock.js &` (with `MOCK_MULTI=1` for two
  reflectors) and `SHOOT=private node shoot.js out`: desktop and phone width, light and dark, cards
  and compact, and the settings. For checking only, not for `docs/images`.
