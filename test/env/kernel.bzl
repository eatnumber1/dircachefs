# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The release of the guest kernel, //test/env:kernel."""

# What `uname -r` of //test/env:kernel prints: the `release` of
# //third_party/linux:qemu_6_18. test/qemu/guest/boot.sh compares the running
# kernel to it exactly (boot_test), so a bump of the pin that leaves this
# behind fails there.
KERNEL_RELEASE = "6.18.68"
