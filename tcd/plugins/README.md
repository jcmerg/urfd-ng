# Codec plugins for the tcd Docker image

`docker/Dockerfile.tcd` builds every `tcd/plugins/<name>/` that has a
`Makefile` with `make TCD=/build/tcd` and puts the shared objects into
`/usr/local/lib/tcd/`, with the plugin's license and those of the libraries it
links statically (their `*/install/share/doc/`) in
`/usr/local/share/doc/tcd-plugins/<name>/`. Git ignores everything here but this README, so a
plugin from elsewhere can sit in its directory without ending up in the
repository. For example, after reading the patent notice:

```sh
git clone https://github.com/jcmerg/tcd-mbelib-neo-plugin.git tcd/plugins/mbelib-neo
# or: git clone https://github.com/jcmerg/tcd-xombe-plugin.git tcd/plugins/xombe
```

Natively `tcd/build.sh` builds them the same way and installs them to
`/usr/local/lib/tcd/`. `setup.sh update` pulls a plugin directory that is a git clone along with the
project. See "Codec plugins" and "tcd in Docker" in [tcd/README.md](../README.md).

A codec plugin's `tests/e2e/` takes part in the end-to-end suite, and with
`E2E_CODEC_AMBE=1` it is the AMBE codec of the core tests, see
[tests/e2e/README.md](../../tests/e2e/README.md#plugin-tests).
