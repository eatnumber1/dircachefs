# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The suites whose traces dcfs/BUILD.bazel validates."""

# The suites but DirCacheFSTest that have a test that records a trace
# (StartTrace, dcfs/testonly/dir_cache_fs_test_fixture.h). A trace of another
# suite fails its test, as the fixture is built with this list and the next.
DIR_CACHE_FS_TRACED_SUITES = [
    "AtimeTest",
    "Cases/CrashTraceTest",
    "ClockTest",
    "DeadConnectionTest",
    "ListingPartsTest",
]

# The subjects NAME whose dir_cache_fs_NAME_test.cc has a test that records a
# trace: dir_cache_fs_trace_NAME_test runs that file's DirCacheFSTest and the
# suites above. A trace in any other file but dir_cache_fs_test.cc fails its
# test, so none is left out.
DIR_CACHE_FS_TRACED_SUBJECTS = [
    "listing",
    "open",
    "relink",
    "restart",
    "start",
    "sweep",
    "times",
]
