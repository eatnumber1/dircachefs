# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The lock cases of LTP that a guest test runs, by LTP's own names.

Each is the target @ltp//:NAME (third_party/ltp/README.md, "The MAP of the lock
cases").
"""

load("//test/qemu:labels.bzl", "own")

LTP_LOCK_TESTS = [
    "fcntl05",
    "fcntl09",
    "fcntl10",
    "fcntl11",
    "fcntl13",
    "fcntl14",
    "fcntl15",
    "fcntl16",
    "fcntl17",
    "fcntl18",
    "fcntl19",
    "fcntl20",
    "fcntl21",
    "fcntl22",
    "fcntl23",
    "fcntl24",
    "fcntl25",
    "fcntl26",
    "fcntl27",
    "fcntl32",
    "fcntl33",
    "fcntl34",
    "fcntl36",
    "flock01",
    "flock02",
    "flock03",
    "flock04",
    "flock06",
    "flock07",
]

# Their programs, for qemu_cc_test's data.
LTP_LOCK_PROGRAMS = [own("@ltp//:" + case_name) for case_name in LTP_LOCK_TESTS]
