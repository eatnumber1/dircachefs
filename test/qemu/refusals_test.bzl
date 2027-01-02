# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Pins every refusal of refusals.bzl.

One skylib unit test per refusal, each asserting the exact message; the macros
pass that message to fail(). bedrock's own refusals are pinned there.
"""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")
load(
    "//test/qemu:filesystems.bzl",
    "NIGHTLY_TAGS",
    "fs_variants",
    "with_mkfs_options",
)
load(
    "//test/qemu:refusals.bzl",
    "booted_daemon_refusal",
    "fs_families_refusal",
    "fs_family_of",
    "fs_variants_refusal",
    "not_daily_names_refusal",
    "not_daily_reason_refusal",
    "sanitized_image_refusal",
)

def _sanitized_image_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        None,
        sanitized_image_refusal("q", True, False, False, "enormous"),
    )
    for no_dcfs, checked in [(False, False), (True, False), (False, True)]:
        asserts.equals(
            env,
            None,
            sanitized_image_refusal("q", False, no_dcfs, checked, "small"),
        )
    for no_dcfs, checked, size in [
        (False, False, "small"),
        (True, False, "enormous"),
        (False, True, "enormous"),
    ]:
        asserts.equals(
            env,
            "qemu_test(q): sanitized needs enormous :initramfs; fix: set " +
            "size = \"enormous\" and drop no_dcfs and checked_dcfs, or " +
            "drop sanitized; see test/qemu/qemu_test.bzl, " +
            "\"qemu_test: sanitized\"",
            sanitized_image_refusal("q", True, no_dcfs, checked, size),
        )
    asserts.equals(
        env,
        "qemu_test(q): no_dcfs excludes checked_dcfs; fix: drop no_dcfs or " +
        "checked_dcfs; see test/qemu/qemu_test.bzl, \"qemu_test: no_dcfs\"",
        sanitized_image_refusal("q", False, True, True, "small"),
    )
    return unittest.end(env)

def _booted_daemon_impl(ctx):
    env = unittest.begin(ctx)
    for released, built_by_release in [(False, False), (True, True)]:
        asserts.equals(
            env,
            None,
            booted_daemon_refusal("d", released, built_by_release),
        )
    asserts.equals(
        env,
        "booted_daemon(d): binary is not built as the release is; fix: give " +
        "a release_binary target; see tools/release_build.bzl",
        booted_daemon_refusal("d", True, False),
    )
    return unittest.end(env)

def _not_daily_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "s: not_daily[t] has no reason; fix: write why t is left out of " +
        "the daily run as the value of not_daily[t]; see " +
        "test/qemu/manual_tests.bzl, \"daily_manual_tests_suite: not_daily\"",
        not_daily_reason_refusal("s", "t"),
    )
    asserts.equals(env, None, not_daily_names_refusal("s", []))
    asserts.equals(
        env,
        "s: not_daily names [\"a\", \"b\"], not manual tests of this " +
        "package without `postsubmit`; fix: remove those names from " +
        "not_daily; see test/qemu/manual_tests.bzl, \"daily_manual_tests_suite: not_daily\"",
        not_daily_names_refusal("s", ["b", "a"]),
    )
    return unittest.end(env)

def _fs_families_impl(ctx):
    env = unittest.begin(ctx)
    fss = ["ext4", "xfs", "btrfs"]
    asserts.equals(env, ("a", "xfs"), fs_family_of("a_xfs", fss))
    asserts.equals(env, ("a", "xfs"), fs_family_of("a_xfs_6_12_uml", fss))
    asserts.equals(env, ("t_x", "ext4"), fs_family_of("t_ext4_x", fss))
    asserts.equals(env, ("t_x", "ext4"), fs_family_of("t_ext4_journal_x", fss))
    asserts.equals(env, ("t", "ext4"), fs_family_of("t_ext4_journal_uml", fss))
    asserts.equals(env, None, fs_family_of("a", fss))
    asserts.equals(env, None, fs_family_of("a_ext4_xfs", fss))
    twofold = fs_families_refusal(["a_ext4_xfs"], fss, [], [], [], [])
    asserts.true(env, twofold.startswith(
        "test names with two file systems, which no family can be " +
        "declared by: [\"a_ext4_xfs\"]",
    ))
    names = ["a_ext4", "a_xfs", "b_ext4", "c_ext4", "c_btrfs"]
    asserts.equals(
        env,
        None,
        fs_families_refusal(names, fss, ["a"], ["a"], ["c"], []),
    )

    # A family on one file system needs no declaration.
    asserts.equals(
        env,
        None,
        fs_families_refusal(names, fss, ["a"], [], ["c"], []),
    )
    undeclared = fs_families_refusal(names, fss, ["a"], [], [], [])
    asserts.true(env, undeclared.startswith(
        "tests on several file systems that test/qemu/filesystems.bzl " +
        "does not say what they are: [\"c\"]; fix: add each undeclared " +
        "family to GENERAL_FAMILIES",
    ))
    stale = fs_families_refusal(names, fss, ["a", "b"], [], ["c"], [])
    asserts.true(env, "no test on several file systems: [\"b\"]" in stale)
    twice = fs_families_refusal(names, fss, ["a"], [], ["a", "c"], [])
    asserts.true(env, "families declared twice: [\"a\"]" in twice)
    moved = fs_families_refusal(names, fss, ["a"], ["c"], ["c"], [])
    asserts.true(env, "NOT_YET_MOVED names that are not in " +
                      "GENERAL_FAMILIES: [\"c\"]" in moved)
    return unittest.end(env)

def _fs_variants_impl(ctx):
    env = unittest.begin(ctx)
    fss = ["ext4", "xfs", "btrfs"]
    asserts.equals(
        env,
        [(fs, fs, True, []) for fs in fss],
        fs_variants("a", fss, moved = False),
    )
    asserts.equals(
        env,
        [
            ("ext4", "ext4", False, []),
            ("ext4_journal", "ext4", True, NIGHTLY_TAGS),
            ("xfs", "xfs", True, NIGHTLY_TAGS),
            ("btrfs", "btrfs", True, NIGHTLY_TAGS),
        ],
        fs_variants("a", fss, moved = True),
    )
    asserts.equals(env, None, fs_variants_refusal("a", ["ext4", "xfs"], "ext4"))
    asserts.equals(
        env,
        "a is general and has moved, and has no ext4 target for a landing; " +
        "fix: declare the family with a ext4 target, or move it to " +
        "STAYING_FAMILIES; see test/qemu/filesystems.bzl",
        fs_variants_refusal("a", ["xfs", "btrfs"], "ext4"),
    )
    asserts.equals(
        env,
        ("vdb", "ext4", "64M", "-O ^has_journal"),
        with_mkfs_options(("vdb", "ext4", "64M"), "-O ^has_journal"),
    )
    asserts.equals(
        env,
        ("vdb", "ext4", "64M", "-b 1024 -O ^has_journal"),
        with_mkfs_options(("vdb", "ext4", "64M", "-b 1024"), "-O ^has_journal"),
    )
    return unittest.end(env)

_sanitized_image_test = unittest.make(_sanitized_image_impl)
_booted_daemon_test = unittest.make(_booted_daemon_impl)
_not_daily_test = unittest.make(_not_daily_impl)
_fs_families_test = unittest.make(_fs_families_impl)
_fs_variants_test = unittest.make(_fs_variants_impl)

_TESTS = {
    "sanitized_image": _sanitized_image_test,
    "booted_daemon": _booted_daemon_test,
    "not_daily": _not_daily_test,
    "fs_families": _fs_families_test,
    "fs_variants": _fs_variants_test,
}

def refusals_test_suite(name):
    """Declares one small test per refusal and a test_suite `name` of them."""
    names = []
    for test, test_rule in _TESTS.items():
        test_name = name + "_" + test
        test_rule(name = test_name, size = "small", timeout = "short")
        names.append(test_name)
    native.test_suite(name = name, tests = names)
