"""A changed urfd.ini of urfd-a and its reload (SIGHUP), for the groups whose run script
answers the requests in a directory of the stack (tools/hup_watch.sh): the runner has no Docker.
"""
import contextlib
import os
import sys
import time

sys.path.insert(0, "/e2e/tools")
import ini_patch  # noqa: E402


class Reload:
    """ctl: the directory of the requests, out/stacks/<stack>/<name> in the runner."""

    def __init__(self, ctl):
        self.ctl = ctl

    def sighup(self, timeout=10.0):
        """urfd-a reloads its configuration (tools/hup_watch.sh sends the signal)."""
        assert self.ctl, "no directory for the reload requests: run the group with ./run_all.sh"
        req = os.path.join(self.ctl, f"{time.time_ns()}.hup")
        open(req, "w").close()
        done = req[:-4] + ".done"
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if os.path.exists(done):
                return
            time.sleep(0.1)
        raise AssertionError("no SIGHUP for urfd-a within %.0f s" % timeout)

    def ini(self):
        """The stack's urfd.ini of urfd-a."""
        return os.path.join(os.path.dirname(self.ctl.rstrip("/")), "config", "urfd-a", "urfd.ini")

    @contextlib.contextmanager
    def ini_changed(self, patch):
        """urfd-a with its urfd.ini patched (tools/ini_patch.py syntax) and reloaded; put back
        and reloaded at the end."""
        path = self.ini()
        with open(path) as f:
            orig = f.read()
        try:
            with open(path, "w") as f:
                f.write(ini_patch.apply(orig, patch))
            self.sighup()
            time.sleep(0.5)
            yield
        finally:
            with open(path, "w") as f:
                f.write(orig)
            self.sighup()
