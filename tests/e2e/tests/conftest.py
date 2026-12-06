"""Shared pytest setup of the e2e tests.

@pytest.mark.slow marks a test that mostly waits for a protocol's timers
(keepalives, timeouts, lockouts, a restart). E2E_QUICK=1 (run_all.sh -q) leaves
them out, for a test run of a change; the release run takes them all.
"""
import os

import pytest


def pytest_configure(config):
    config.addinivalue_line("markers", "slow: mostly waits for timers; left out with E2E_QUICK=1")


def pytest_collection_modifyitems(config, items):
    if os.environ.get("E2E_QUICK") != "1":
        return
    skip = pytest.mark.skip(reason="slow, left out with E2E_QUICK=1")
    for item in items:
        if "slow" in item.keywords:
            item.add_marker(skip)
