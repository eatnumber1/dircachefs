# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The suites whose traces dcfs/BUILD.bazel validates."""

# The suites but DirCacheFSTest that have a test that records a trace
# (StartTrace, dcfs/testonly/dir_cache_fs_test_fixture.h): dir_cache_fs_trace_d_test
# runs these and no others. A test of another suite that calls StartTrace fails,
# as the fixture is built with this list, so no trace is left out.
DIR_CACHE_FS_TRACED_SUITES = [
    "AtimeTest",
    "ClockTest",
    "CrashTraceTest",
    "DeadConnectionTest",
    "ListingPartsTest",
]
