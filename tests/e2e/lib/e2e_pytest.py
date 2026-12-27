"""Shared pytest setup of the e2e tests: the markers and when their tests are left out.

A pytest plugin rather than a conftest.py: a conftest applies only below its directory, and
the plugins' test files run from /e2e/plugins/<dir> in the runner, outside tests/. The runner
loads this module for every pytest run with PYTEST_ADDOPTS="-p e2e_pytest" (docker-compose.yml,
PYTHONPATH has /e2e/lib), so the core tests, the plugins' tests and the pytest runs of their
E2E_RUN scripts all get it.

@pytest.mark.slow marks a test that mostly waits for a protocol's timers
(keepalives, timeouts, lockouts, a restart). E2E_QUICK=1 (run_all.sh -q) leaves
them out, for a test run of a change; the release run takes them all.

@pytest.mark.needs_ambe marks a test that needs an AMBE vocoder: D-Star or DMR transcoded
by tcd, or AMBE encoded or decoded by the runner's vocoder (VOCODER_PLUGIN). Without a
codec plugin for AMBE in the stacks (E2E_AMBE not 1, stack.sh) they are left out.

@pytest.mark.phase("<name>") marks a test of one phase of a group whose run script changes the
setup between them (tools/private_run.sh): only those of E2E_PHASE run. The marker of a test
goes before its file's (pytestmark).
"""
import os

import pytest

NO_AMBE = "no AMBE codec plugin (see tests/e2e/README.md)"


def pytest_configure(config):
    config.addinivalue_line("markers", "slow: mostly waits for timers; left out with E2E_QUICK=1")
    config.addinivalue_line("markers", "needs_ambe: needs an AMBE codec plugin; left out without E2E_AMBE=1")
    config.addinivalue_line("markers", "phase(name): runs in this phase of its group only (E2E_PHASE)")


def pytest_collection_modifyitems(config, items):
    def runs(item):
        phase = item.get_closest_marker("phase")
        return phase is None or phase.args[0] == os.environ.get("E2E_PHASE")

    items[:] = [item for item in items if runs(item)]
    quick = os.environ.get("E2E_QUICK") == "1"
    ambe = os.environ.get("E2E_AMBE") == "1"
    slow = pytest.mark.skip(reason="slow, left out with E2E_QUICK=1")
    no_ambe = pytest.mark.skip(reason=NO_AMBE)
    for item in items:
        if quick and "slow" in item.keywords:
            item.add_marker(slow)
        if not ambe and "needs_ambe" in item.keywords:
            item.add_marker(no_ambe)
