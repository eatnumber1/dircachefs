# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""qemu_cc_test: bedrock's guest test, with the daemon of a file system in it.

The macro is bedrock's (@bedrock//test/qemu:qemu_cc_test.bzl, which says what
every other attribute does). This one adds the daemon under test, and the
timeout classes and kernel variants of this repository's tests.
"""

load("@bedrock//test/qemu:qemu_cc_test.bzl", bedrock_qemu_cc_test = "qemu_cc_test")
load("//test/qemu:guest_filesystem.bzl", "DCFS", "fs_build", "fs_tables")
load("//test/qemu:labels.bzl", "own")

def qemu_cc_test(
        name,
        size = None,
        fs = DCFS,
        dcfs = False,
        snapraid = False,
        data = [],
        programs = {},
        deps = [],
        **kwargs):
    """Declares a unit test that boots a QEMU guest to run it.

    Args:
        name: the test target's name.
        size: the test's tier (test/qemu/README.md, "Test tiers").
        fs: the file system under test (guest_filesystem.bzl).
        dcfs: put the daemon of `fs` in the guest at /test/data/<its name> (the
            checking build for the small and medium tiers, the plain one for
            the others), for a test that mounts it (guest/dcfs_mount.h). The
            target of the guest's copy is <name>_<its name>. A label string
            names another daemon build to put there
            instead (//dcfs:main_static_hold).
        snapraid: put the statically linked SnapRAID v15.2 (@snapraid//:snapraid)
            in the guest at /test/data/snapraid (F1613).
        data: bedrock's.
        programs: bedrock's.
        deps: dependencies of the guest test binary; the descriptor-leak census
            listener is appended.
        **kwargs: the rest of bedrock's qemu_cc_test.
    """
    if dcfs:
        daemon = dcfs if type(dcfs) == "string" else fs.daemons[fs_build(fs, size)]
        programs = dict(programs, **{fs.name: daemon})

    bedrock_qemu_cc_test(
        name = name,
        size = size,
        data = data + ([own("@snapraid//:snapraid")] if snapraid else []),
        deps = deps + [own("@bedrock//bedrock/testonly:fd_census_listener")],
        programs = programs,
        tables = fs_tables(fs, name),
        **kwargs
    )
