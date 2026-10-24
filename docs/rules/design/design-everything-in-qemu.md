---
id: rule-design-everything-in-qemu
kind: local
mechanized: none
audience: [author]
strength: rule
section: design-everything-in-qemu
order: 10
layout: block
title: Everything runs in QEMU
index: tests
index_order: 40
index_with: tests-in-qemu
---

dcfs requires root, real `open_by_handle_at`, `FS_IOC_GETFSUUID` and FUSE
passthrough, so there is no host-side test execution at all (amendment 3).
Every test target, unit tests included, boots the project's own minimal
kernel in a QEMU guest and runs there as root. To make that cheap
(amendment 4), the runner (`test/qemu/scripts/run-qemu.sh`) boots the
`microvm` machine type with qboot and direct PVH kernel boot, no PCI, no
ACPI, virtio-mmio disks, a kernel trimmed to what the guests use, KVM (TCG
fallback), and a small amount of memory. The kernel reaches userspace in about a second.
`qemu_cc_test` wraps a GoogleTest binary in a per-test initramfs;
`qemu_test` runs a guest shell script against the real daemon. Test-only
helpers are fakes, never mocks, and live in test files or `testonly`
targets; syscall fault injection uses link-time `--wrap` fakes, so that
production code carries no test hooks.
