# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Bazel's test sharding for a unittest module (F1357).

A test module that Bazel shards (`shard_count` on its target) binds

    load_tests = test_shards.load_tests

so each shard runs its share of the module's tests
(https://bazel.build/reference/test-encyclopedia#test-sharding).
"""

import os
import pathlib
import unittest


def _tests(suite):
    for test in suite:
        if isinstance(test, unittest.TestSuite):
            yield from _tests(test)
        else:
            yield test


def load_tests(loader, tests, pattern):
    """This shard's tests: those whose position is its index modulo the count.

    The tests are sorted by id. The status file is touched to say the module
    supports sharding. Without TEST_TOTAL_SHARDS, all run.
    """
    del loader, pattern
    total = int(os.environ.get("TEST_TOTAL_SHARDS", "0"))
    if not total:
        return tests
    status = os.environ.get("TEST_SHARD_STATUS_FILE")
    if status:
        pathlib.Path(status).touch()
    index = int(os.environ["TEST_SHARD_INDEX"])
    chosen = sorted(_tests(tests), key=lambda test: test.id())
    suite = unittest.TestSuite()
    suite.addTests(test for position, test in enumerate(chosen)
                   if position % total == index)
    return suite
