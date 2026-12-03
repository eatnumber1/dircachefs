# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Writes the lane_sandbox_launcher flags that foreman.py gives a run's CLIs
(foreman.lane_sandbox_flags), one per line, for the paths of a guest test's
fixture: lane_sandbox_guest_test makes every directory and file they name and
runs the real launcher with them, so the flags foreman builds are the ones
shown to make main read-only.

Usage: foreman_sandbox_flags.py OUT HOME MAIN LANE RUN_OUT

Every path is taken to be there and to be its own real path: they are the
guest's paths, not this machine's. That holds for the devices too: /dev/kvm is
listed, and the guest test makes a character device node of that name (the
guest has no KVM).
"""

import sys

import foreman


def main(argv):
    out, home, main_checkout, lane, run_out = argv
    flags = foreman.lane_sandbox_flags(
        lane, home, main_checkout, [run_out], is_dir=lambda _: True,
        is_file=lambda _: True, resolve=lambda path: path,
        is_device=lambda _: True)
    with open(out, "w", encoding="utf-8") as f:
        f.write("".join(flag + "\n" for flag in flags))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
