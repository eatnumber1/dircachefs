# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""qemu_test: bedrock's end-to-end guest test, with a file system's image.

The macro is bedrock's (@bedrock//test/qemu:qemu_test.bzl, which says what
every other attribute does). This one chooses the image by the test's tier, and
adds the timeout classes and kernel variants of this repository's tests.
"""

load("@bedrock//test/qemu:qemu_test.bzl", bedrock_qemu_test = "qemu_test")
load(
    "//test/qemu:guest_filesystem.bzl",
    "DCFS",
    "fs_build",
    "fs_image",
    "fs_tables",
)
load("//test/qemu:refusals.bzl", "sanitized_image_refusal")

def qemu_test(
        name,
        size = None,
        fs = DCFS,
        no_dcfs = False,
        checked_dcfs = False,
        sanitized = False,
        tags = [],
        time_travel = False,
        kernel_series = None,
        **kwargs):
    """Declares a QEMU end-to-end test.

    Args:
        name: the test target's name.
        size: the test's tier (test/qemu/README.md, "Test tiers"): a small or
            medium test boots the checking build of the daemon, where the file
            system has one, and the others the plain one.
        fs: the file system under test (guest_filesystem.bzl).
        no_dcfs: boot an image with no daemon, for a test that runs on the
            backing file system alone: a change to dcfs then leaves its inputs
            as they were.
        checked_dcfs: boot the checking build at a tier that has the plain one.
        sanitized: boot the image whose daemon is built under ASan and UBSan
            whatever --config the invocation has (sanitized.bzl).
        tags: bedrock's.
        time_travel: bedrock's.
        kernel_series: bedrock's.
        **kwargs: the rest of bedrock's qemu_test.
    """
    refusal = sanitized_image_refusal(
        name,
        sanitized,
        no_dcfs,
        checked_dcfs,
        size,
    )
    if refusal:
        fail(refusal)
    build = "checked" if checked_dcfs else fs_build(fs, size)
    if no_dcfs:
        build = "none"
    if no_dcfs and kernel_series == None:
        kernel_series = "a native oracle run: the guest holds no dcfs"

    # An xfstests shard is run by the CI job of its file system
    # (ci_test_driver --tag=xfstests-<fstype>) as the QEMU target: its UML
    # target is `manual`, run by name, not a second way of the same behaviour.
    # A time_travel test has no QEMU target, so its UML one is the only way.
    by_name = not time_travel and [t for t in tags if t.startswith("xfstests")]
    bedrock_qemu_test(
        name = name,
        size = size,
        initramfs = fs_image(fs, "sanitized" if sanitized else build),
        # Under `bazel coverage`, the daemon that wrote the profiles: the one
        # this guest boots.
        cov_objects = [] if no_dcfs else [fs.daemons[build]],
        sanitized = sanitized,
        tables = fs_tables(fs, name),
        tags = tags,
        time_travel = time_travel,
        uml_tags = ["manual"] if by_name else [],
        kernel_series = kernel_series,
        **kwargs
    )
