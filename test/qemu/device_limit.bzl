# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Targets that need more than four virtio-mmio devices, and how many.

A microvm guest has four usable virtio-mmio slots (refusals.bzl:
device_refusal); qemu_test and qemu_cc_test refuse a target over four unless
it is listed here with a count it may not exceed, and refuse a listed target
that has come down to four. The list only shrinks. It is empty: the xfstests
shards name their two disks vda and vdb, so they need no filler and use four
devices (xfstests.bzl).
"""

KNOWN_OVER_LIMIT = {}
