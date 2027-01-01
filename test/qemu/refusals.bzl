# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What the macros of this directory refuse, beside what bedrock's refuse.

Each *_refusal function returns the refusal message, or None for an acceptable
call; the macros pass it to fail(). A fail() in a macro cannot be caught by
Bazel's analysis tests, but a function that returns the message can be called
from a skylib unit test (test/qemu/refusals_test.bzl), which pins every
message. bedrock's macros have theirs in @bedrock//test/qemu:refusals.bzl.

Every message is made by refusal(what, fix, rule), so it says what is wrong,
what the author changes and where the requirement is stated (russ,
2026-12-17: a refusal says how to fix it or cites its rule).
//tools/repo_shape:declared_files_test reads this file and fails a *_refusal
function that returns anything else, and a rule that names no file.
"""

load("@bedrock//test/qemu:refusals.bzl", "refusal")

def sanitized_image_refusal(name, sanitized, no_dcfs, checked_dcfs, size):
    """Why qemu_test(name, sanitized = True, ...) refuses this call, or None."""
    if sanitized and (no_dcfs or checked_dcfs or size != "enormous"):
        return refusal(
            "qemu_test(%s): sanitized needs enormous :initramfs" % name,
            "set size = \"enormous\" and drop no_dcfs and checked_dcfs, or " +
            "drop sanitized",
            "test/qemu/qemu_test.bzl, \"qemu_test: sanitized\"",
        )
    if no_dcfs and checked_dcfs:
        return refusal(
            "qemu_test(%s): no_dcfs excludes checked_dcfs" % name,
            "drop no_dcfs or checked_dcfs",
            "test/qemu/qemu_test.bzl, \"qemu_test: no_dcfs\"",
        )
    return None

def booted_daemon_refusal(name, released, built_by_release):
    """Why booted_daemon refuses its binary, or None."""
    if released and not built_by_release:
        return refusal(
            "booted_daemon(%s): binary is not built as the release is" % name,
            "give a release_binary target",
            "tools/release_build.bzl",
        )
    return None

def guest_filesystem_refusal(name, daemons, images):
    """Why guest_filesystem refuses this description, or None."""
    if not name or "/" in name:
        return refusal(
            "guest_filesystem(): name \"%s\" is not a file name" % name,
            "give the daemon's file name in the guest, with no slash",
            "test/qemu/guest_filesystem.bzl, \"guest_filesystem: name\"",
        )
    if "plain" not in daemons:
        return refusal(
            "guest_filesystem(%s): daemons has no \"plain\"" % name,
            "give the build that ships as daemons[\"plain\"]",
            "test/qemu/guest_filesystem.bzl, \"guest_filesystem: daemons\"",
        )
    for build in daemons:
        if images and build not in images:
            return refusal(
                "guest_filesystem(%s): images has no \"%s\"" % (name, build),
                "give every build of daemons an image, or drop the daemon",
                "test/qemu/guest_filesystem.bzl, \"guest_filesystem: images\"",
            )
    return None

def fs_build_refusal(name, build, images):
    """Why fs_image refuses the `build` of the file system `name`, or None."""
    if build not in images:
        return refusal(
            "the file system %s has no %s image, only %s" % (
                name,
                build,
                ", ".join(sorted(images)) or "none",
            ),
            "name a build it has, or give it that image in images",
            "test/qemu/guest_filesystem.bzl, \"guest_filesystem: images\"",
        )
    return None

def not_daily_reason_refusal(name, test):
    """The refusal of a not_daily entry of a manual suite with no reason."""
    return refusal(
        "%s: not_daily[%s] has no reason" % (name, test),
        "write why %s is left out of the daily run as the value of " % test +
        "not_daily[%s]" % test,
        "test/qemu/manual_tests.bzl, \"daily_manual_tests_suite: not_daily\"",
    )

def not_daily_names_refusal(name, left):
    """Why a manual suite refuses the not_daily names it did not use, or None.

    Args:
        name: the suite's name.
        left: the not_daily names that are no manual test of the package
            without `postsubmit`.
    """
    if left:
        return refusal(
            ("%s: not_daily names %s, not manual tests of this package " +
             "without `postsubmit`") % (name, sorted(left)),
            "remove those names from not_daily",
            "test/qemu/manual_tests.bzl, \"daily_manual_tests_suite: not_daily\"",
        )
    return None

# What a target's name may carry after its file system: the kernel it runs on
# and the runner.
_FS_SUFFIXES = ["_uml", "_tcg", "_6_12", "_7_3", "_latest", "_journal"]

def fs_names_in(name, filesystems):
    """The file systems a target's name carries, with where each starts."""
    found = []
    for fs in filesystems:
        at = (name + "_").find("_" + fs + "_")
        if at >= 0:
            found.append((fs, at))
    return found

def fs_family_of(name, filesystems):
    """The family and the file system of a test's name, or None.

    A family is the targets of one test on several file systems, named
    <name>_<file system> with the kernel and runner suffixes left off.

    Args:
        name: the target's name.
        filesystems: the file systems a name may carry, one of them.

    Returns:
        (family, file system), or None for a name that carries none or two.
    """
    found = fs_names_in(name, filesystems)
    if len(found) != 1:
        return None
    fs, at = found[0]
    rest = name[at + len(fs) + 1:]
    if rest.startswith("_journal"):
        rest = rest[len("_journal"):]
    family = name[:at] + rest
    for _ in range(len(_FS_SUFFIXES)):
        for suffix in _FS_SUFFIXES:
            if family.endswith(suffix):
                family = family[:-len(suffix)]
    return (family, fs)

def fs_variants_refusal(family, filesystems, landing):
    """Why a general family that moved cannot have its landing target, or None.

    Args:
        family: the family's name.
        filesystems: the file systems it has.
        landing: the file system a landing runs a general family on.
    """
    if landing not in filesystems:
        return refusal(
            ("%s is general and has moved, and has no %s target for a " +
             "landing") % (family, landing),
            ("declare the family with a %s target, or move it to " +
             "STAYING_FAMILIES") % landing,
            "test/qemu/filesystems.bzl",
        )
    return None

def fs_families_refusal(names, filesystems, general, not_yet, staying, nightly):
    """Why a package's families are not all declared, or None.

    Args:
        names: the names of the package's tests.
        filesystems: the supported file systems.
        general: the names of the general families.
        not_yet: the general families not moved yet: a subset of general.
        staying: the names of the staying families.
        nightly: the names of the families that only run at night.
    """
    families = {}
    two = sorted([n for n in names if len(fs_names_in(n, filesystems)) > 1])
    for name in names:
        parsed = fs_family_of(name, filesystems)
        if parsed:
            families.setdefault(parsed[0], {})[parsed[1]] = True
    declared = {}
    twice = []
    for group in [general, staying, nightly]:
        for family in group:
            if family in declared:
                twice.append(family)
            declared[family] = True
    undeclared = sorted([
        family
        for family, systems in families.items()
        if len(systems) > 1 and family not in declared
    ])
    stale = sorted([
        family
        for family in declared
        if len(families.get(family, {})) < 2
    ])
    not_general = sorted([f for f in not_yet if f not in general])
    problems = []
    if two:
        problems.append("test names with two file systems, which no family " +
                        "can be declared by: %s" % two)
    if undeclared:
        problems.append("tests on several file systems that " +
                        "test/qemu/filesystems.bzl does not say what they " +
                        "are: %s" % undeclared)
    if stale:
        problems.append("families declared there that are no test on " +
                        "several file systems: %s" % stale)
    if twice:
        problems.append("families declared twice: %s" % sorted(twice))
    if not_general:
        problems.append("NOT_YET_MOVED names that are not in " +
                        "GENERAL_FAMILIES: %s" % not_general)
    if problems:
        return refusal(
            "; ".join(problems),
            ("add each undeclared family to GENERAL_FAMILIES (its checks " +
             "are the same on every file system: a landing runs it on " +
             "ext4 without a journal, every night on all), or under its " +
             "reason in STAYING_FAMILIES (it needs every file system " +
             "before a landing: say why), or to NIGHTLY_FAMILIES (manual); " +
             "take a stale name out; name a test of two file systems with " +
             "one, <name>_<file system>"),
            "test/qemu/filesystems.bzl",
        )
    return None
