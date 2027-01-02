# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The libc calls that only a release's build makes and io_counts.h counts."""

# A release has _FORTIFY_SOURCE, which makes a call into a buffer of known size
# its `_chk` form. io_counts_wraps_released.cc wraps these;
# //tools:fortified_calls_test fails on a form that the release calls and nobody
# judged.
RELEASED_WRAPS = ["__pread64_chk"]
