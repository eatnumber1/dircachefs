# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The file system a guest test tests: its daemon and its guest images.

qemu_test and qemu_cc_test take it as `fs`, DCFS unless the test says
otherwise. It is a struct, not a provider: the macros choose labels by the
test's size while the package loads, and a provider is read only in analysis.
"""

load("@bedrock//test/qemu:guest_tables.bzl", "guest_tables")
load("//test/qemu:kernel_variants.bzl", "LEGACY_6_12")
load("//test/qemu:labels.bzl", "own")
load(
    "//test/qemu:refusals.bzl",
    "fs_build_refusal",
    "guest_filesystem_refusal",
)
load("//test/qemu:tables.bzl", "TABLES")

# The image with no daemon, which serves every file system.
_NO_DAEMON_IMAGE = str(Label("@bedrock//test/qemu:initramfs"))

def guest_filesystem(name, daemons, images = {}, limits = None):
    """Describes a file system to the guest test macros.

    Args:
        name: the daemon's file name in the guest of a qemu_cc_test
            (/test/data/<name>).
        daemons: the daemon's label by build: "plain", the build that ships,
            and, where the file system has one, "checked", the testonly build
            that checks its own invariants.
        images: the e2e initramfs's label by build: one for each of `daemons`,
            and, where the file system has it, "sanitized" (the plain daemon
            under ASan and UBSan). With no image at all, only qemu_cc_test
            and a qemu_test with no_dcfs can test it.
        limits: the timeout class of each of its tests, by label, as rows of
            GUEST_LIMITS (guest_limits.bzl); None for a file system of this
            repository, whose tests have their rows there.

    Returns:
        The struct, for `fs`.
    """
    refusal = guest_filesystem_refusal(name, daemons, images)
    if refusal:
        fail(refusal)
    return struct(
        name = name,
        daemons = daemons,
        images = images,
        limits = limits,
    )

def fs_build(fs, size):
    """The daemon build a test of tier `size` runs when it names none.

    The fast and presubmit tiers (small, medium) run the checked build, where
    the file system has one, and the others the plain one.
    """
    if size in ("small", "medium") and "checked" in fs.daemons:
        return "checked"
    return "plain"

def fs_image(fs, build):
    """The label of the initramfs with the `build` daemon of `fs`."""
    images = dict({"none": _NO_DAEMON_IMAGE}, **fs.images)
    refusal = fs_build_refusal(fs.name, build, images)
    if refusal:
        fail(refusal)
    return images[build]

def fs_tables(fs, name):
    """The guest_tables of the tests of `fs`, for bedrock's macros."""
    tables = TABLES if fs.limits == None else guest_tables(limits = fs.limits)
    label = "//%s:%s" % (native.package_name(), name)
    if label in LEGACY_6_12:
        return tables
    not_on = dict(tables.not_on)
    not_on[label] = dict(
        not_on.get(label, {}),
        **{"6_12": "Linux 6.18 is the minimum supported kernel"}
    )
    return guest_tables(
        limits = tables.limits,
        needs = tables.needs,
        not_on = not_on,
        push = tables.push,
        unmeasured = tables.unmeasured,
    )

DCFS = guest_filesystem(
    name = "dcfs",
    daemons = {
        "plain": own("//test/qemu:daemon_plain"),
        "checked": own("//test/qemu:daemon_checked"),
    },
    images = {
        "plain": own("//test/qemu:initramfs"),
        "checked": own("//test/qemu:initramfs_checked"),
        "sanitized": own("//test/qemu:initramfs_sanitized"),
    },
)
