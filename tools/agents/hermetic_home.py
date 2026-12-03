# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Test fixture: HOME is a temporary directory for the whole test module, so
no default path under it (the API credit ledger, api_credit.LEDGER) reaches
the real one. A test that forgets `--ledger` writes there, and the module's
tearDownModule fails it (plan step F633; the stray row of 2026-11-07).

A test module uses it as

    import hermetic_home
    setUpModule = hermetic_home.set_up_module
    tearDownModule = hermetic_home.tear_down_module
"""

import os
import tempfile
from unittest import mock

# One entry per module set up and not yet torn down.
_ACTIVE = []


def set_up_module():
    home = tempfile.TemporaryDirectory()
    patcher = mock.patch.dict(os.environ, {"HOME": home.name})
    patcher.start()
    _ACTIVE.append((home, patcher))


def tear_down_module():
    home, patcher = _ACTIVE.pop()
    patcher.stop()
    try:
        made = os.listdir(home.name)
        if made:
            raise AssertionError(
                "a test wrote under the default HOME: %r" % made)
    finally:
        home.cleanup()

