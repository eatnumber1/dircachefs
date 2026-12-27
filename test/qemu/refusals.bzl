# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The calls qemu_test, qemu_test_matrix, qemu_cc_test and
wrapped_qemu_cc_test refuse.

Each *_refusal function returns the refusal message, or None for an acceptable
call; the macros pass it to fail(). A fail() in a macro cannot be caught by
Bazel's analysis tests, but a function that returns the message can be called
from a skylib unit test (test/qemu/refusals_test.bzl), which pins every
message.

Every message is made by refusal(what, fix, rule), so it says what is wrong,
what the author changes and where the requirement is stated (russ,
2026-12-17: a refusal says how to fix it or cites its rule).
//tools/repo_shape:declared_files_test reads this file and fails a *_refusal
function that returns anything else, and a rule that names no file.
"""

def _join(what, fix, rule):
    return "%s; fix: %s; see %s" % (what, fix, rule)

def refusal_problem(what, fix, rule):
    """The message refusal() fails with for these arguments, or None.

    Starlark can check that the three are non-empty strings and that `rule`
    starts with the path of a .md or .bzl file (then, optionally, a #anchor,
    or a comma and a quoted section). It cannot check that the file exists
    or holds the anchor or section: //tools/repo_shape:declared_files_test
    checks that of every `rule` written as a string literal.
    """
    fix_it = _join(
        "refusal(): %s",
        "give what, fix and a rule path such as " +
        "docs/rules/style/test-tiers.md",
        "test/qemu/refusals.bzl, \"refusal: rule\"",
    )
    for argument, value in [("what", what), ("fix", fix), ("rule", rule)]:
        if type(value) != "string" or not value.strip():
            return fix_it % ("%s is not a non-empty string" % argument)
    path = rule.split(" ")[0].rstrip(",").split("#")[0]
    if not path.endswith((".md", ".bzl")) or path[0] == "/" or ".." in path:
        return fix_it % (
            "rule %s does not start with a relative .md or .bzl path" % rule
        )
    return None

def refusal(what, fix, rule):
    """The message of a refusal: "WHAT; fix: FIX; see RULE".

    Args:
        what: what is wrong with the call.
        fix: what the author changes: the attribute, the value, the list and
            the entry.
        rule: the file that states the requirement: a path under docs/rules
            or the README or .bzl that does, then optionally `#anchor` or
            `, "Section"` (a heading of the README, or `macro: arg` for an
            argument the .bzl documents).

    Returns:
        The message, for fail().
    """
    problem = refusal_problem(what, fix, rule)
    if problem:
        fail(problem)
    return _join(what, fix, rule)

def initramfs_refusal(plain_dcfs, checked_dcfs, no_dcfs = False):
    """Why initramfs_for refuses these arguments, or None."""
    if plain_dcfs and checked_dcfs:
        return refusal(
            "plain_dcfs and checked_dcfs exclude each other",
            "drop plain_dcfs or checked_dcfs from the call",
            "test/qemu/qemu_test.bzl, \"qemu_test: plain_dcfs\"",
        )
    if no_dcfs and (plain_dcfs or checked_dcfs):
        return refusal(
            "no_dcfs excludes plain_dcfs and checked_dcfs",
            "drop no_dcfs, or drop plain_dcfs and checked_dcfs",
            "test/qemu/qemu_test.bzl, \"qemu_test: no_dcfs\"",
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

def mem_refusal(mem, asan_mem):
    """Why resolve_mem refuses the resolved allowances, or None."""
    if asan_mem < mem:
        return refusal(
            "asan_mem (%d) is smaller than mem (%d)" % (asan_mem, mem),
            "raise asan_mem to mem or more, or lower mem: the sanitizer " +
            "build needs at least what the plain build does",
            "test/qemu/qemu_test.bzl, \"qemu_test: asan_mem\"",
        )
    return None

# russ, 2026-12-19, shown seven days of measurements: "Limit class, sizes
# kept": each test's `size` (its tier) stays, and its `timeout` class comes
# from its measurement, twice its worst passing run
# (test/qemu/guest_limits.bzl). This replaces his 2026-12-11 "One generous
# limit" (every guest test "eternal", no test sets its own): a test still
# sets none, the table does.
def guest_limit_refusal(label, limits, unmeasured):
    """Why the table has no usable class for `label`, or None.

    Args:
        label: the test's label, "//package:name".
        limits: the measured table (GUEST_LIMITS, a dict by label).
        unmeasured: the unmeasured list (UNMEASURED).

    Returns:
        The refusal message, or None for a label in exactly one of them.
    """
    measured = label in limits
    unmeasured = label in unmeasured
    if measured and unmeasured:
        return refusal(
            "%s is in GUEST_LIMITS and in UNMEASURED" % label,
            "delete it from UNMEASURED and " +
            "test/qemu/guest_limits_unmeasured.txt (a test with a " +
            "measured class has left the list)",
            "test/qemu/README.md, \"Guest timeout\"",
        )
    if not measured and not unmeasured:
        return refusal(
            "%s has no timeout class" % label,
            "add the label to GUEST_LIMITS in test/qemu/guest_limits.bzl " +
            "as one line of six fields, (class, runs, median s, max s, " +
            "date, build), e.g. \"//x:t\": (\"short\", 5, 3.0, 12.0, " +
            "\"2026-12-20\", \"plain\"), where max is the longest passing " +
            "run over the builds, build is the one that gave it (plain, " +
            "asan, ubsan or coverage) and the class is the smallest whose " +
            "guest limit is twice the max, or, for a test with no " +
            "measurement yet, to UNMEASURED there and to " +
            "test/qemu/guest_limits_unmeasured.txt (class eternal; a " +
            "growth of that list needs a Grows: trailer)",
            "test/qemu/README.md, \"Guest timeout\"",
        )
    return None

def qemu_test_refusal(
        name,
        size,
        timeout,
        kernel_failure,
        systemd_image,
        rootfs,
        boots,
        power_cut,
        ram_disks,
        mem,
        disks,
        guest_script,
        guest_binary):
    """Why qemu_test(name, ...) refuses this call, or None."""
    prefix = "qemu_test(%s): " % name
    if (guest_script == None) == (guest_binary == None):
        return refusal(
            prefix + "exactly one of guest_script and guest_binary",
            "give guest_script (guest/<name>.sh) or guest_binary (a program " +
            "in the test's image), not both and not neither",
            "test/qemu/qemu_test.bzl, \"qemu_test: guest_binary\"",
        )
    if guest_binary != None and not (
        (systemd_image or rootfs) and guest_binary.startswith("/")
    ):
        return refusal(
            prefix + "guest_binary is a program in the test's image",
            "set systemd_image or rootfs, and an absolute guest_binary path, " +
            "or use guest_script instead",
            "test/qemu/qemu_test.bzl, \"qemu_test: guest_binary\"",
        )
    if size == None:
        return refusal(
            prefix + "size is required (the test tier)",
            "set size to the test's tier: small, medium, large or enormous",
            "docs/rules/style/test-tiers.md",
        )
    if timeout != None:
        return refusal(
            prefix + "timeout is not a test's to set",
            "delete the timeout attribute: its class is the entry of the " +
            "test's label in GUEST_LIMITS, test/qemu/guest_limits.bzl",
            "test/qemu/README.md, \"Guest timeout\"",
        )
    if kernel_failure not in (None, "expected"):
        return refusal(
            prefix + "kernel_failure must be None or \"expected\"",
            "set kernel_failure = \"expected\", or drop it",
            "test/qemu/qemu_test.bzl, \"qemu_test: kernel_failure\"",
        )
    if systemd_image and rootfs:
        return refusal(
            prefix + "systemd_image and rootfs exclude each other",
            "keep one of systemd_image and rootfs",
            "test/qemu/qemu_test.bzl, \"qemu_test: systemd_image\"",
        )
    if boots < 1 or (boots > 1 and power_cut):
        return refusal(
            prefix + "boots is 1 or more, and excludes power_cut",
            "set boots to 1 or more, and drop power_cut from a test of " +
            "more than one boot",
            "test/qemu/qemu_test.bzl, \"qemu_test: boots\"",
        )
    if ram_disks and (power_cut or boots > 1 or rootfs or systemd_image):
        return refusal(
            prefix + "ram_disks excludes power_cut, boots, rootfs and " +
            "systemd_image (the disks are in the guest's RAM)",
            "drop ram_disks, or drop power_cut, boots, rootfs and " +
            "systemd_image from the call",
            "test/qemu/qemu_test.bzl, \"qemu_test: ram_disks\"",
        )
    if ram_disks and [d for d in disks if len(d) > 3]:
        return refusal(
            prefix + "ram_disks disks carry no mkfs options",
            "drop the mkfs options (the fourth entry) of each disk, or " +
            "drop ram_disks",
            "test/qemu/qemu_test.bzl, \"qemu_test: ram_disks\"",
        )

    # The guest holds its disks: the 256 MiB default has no room for them, and
    # a test that forgot to size it would run with a warning every time.
    if ram_disks and mem == None:
        return refusal(
            prefix + "ram_disks needs an explicit mem (the guest holds its " +
            "disks)",
            "set mem, sized from the MEM line in the guest's serial log",
            "test/qemu/qemu_test.bzl, \"qemu_test: ram_disks\"",
        )

    # The profile disk of `bazel coverage` is /dev/vda when no virtio disk is
    # attached, so a RAM disk of that name would collide with it.
    if ram_disks and [d for d in disks if d[0] == "vda"]:
        return refusal(
            prefix + "a ram_disks disk cannot be named vda (the coverage " +
            "disk's name)",
            "rename the disk vdb or a later letter",
            "test/qemu/qemu_test.bzl, \"qemu_test: ram_disks\"",
        )
    if ram_disks and [d for d in disks if d[0].startswith("sd")]:
        return refusal(
            prefix + "a ram_disks disk cannot be a SCSI disk",
            "name the disk vd<letter>, not sd<letter>",
            "test/qemu/qemu_test.bzl, \"qemu_test: ram_disks\"",
        )
    return None

def qemu_test_matrix_refusal(name, disks, size, other_size, timeout):
    """Why qemu_test_matrix(name, ...) refuses this call, or None."""
    prefix = "qemu_test_matrix(%s): " % name
    if not disks:
        return refusal(
            prefix + "disks must have at least one entry " +
            "(the backing source disk, vdb, whose fstype is varied)",
            "add the backing source disk, vdb, as the first entry of disks",
            "test/qemu/qemu_test.bzl, \"qemu_test_matrix: disks\"",
        )
    if size == None or other_size == None:
        return refusal(
            prefix + "size and other_size are required",
            "set size and other_size to tiers: small, medium, large or " +
            "enormous",
            "docs/rules/style/test-tiers.md",
        )
    if timeout != None:
        return refusal(
            prefix + "timeout is not a test's to set",
            "delete the timeout attribute: its class is the entry of the " +
            "test's label in GUEST_LIMITS, test/qemu/guest_limits.bzl",
            "test/qemu/README.md, \"Guest timeout\"",
        )
    return None

def expected_skips_refusal(macro, name, expected_skips, asan = {}):
    """Why macro(name, expected_skips, expected_skips_asan) refuses it, or None.

    A skip is a reviewed decision, so each has its reason.
    """
    for check in asan:
        if check in expected_skips:
            return refusal(
                "%s(%s): %s is in expected_skips and in expected_skips_asan" % (
                    macro,
                    name,
                    check,
                ),
                ("list %s in expected_skips or in expected_skips_asan, " +
                 "not both") % check,
                "test/qemu/qemu_test.bzl, \"qemu_test: expected_skips_asan\"",
            )
    for check, reason in dict(expected_skips, **asan).items():
        # The names travel as one comma-joined, space-tokenised argument.
        if not check or "," in check or check != check.strip() or any([
            c in check
            for c in [" ", "\n", "\t"]
        ]):
            return refusal(
                ("%s(%s): expected_skips name '%s' is empty or has a " +
                 "comma or white space") % (macro, name, check),
                "rename the entry to the check's name, which is not empty " +
                "and has no comma or white space",
                "test/qemu/qemu_test.bzl, \"qemu_test: expected_skips\"",
            )
        if check.startswith("?"):
            return refusal(
                ("%s(%s): expected_skips name '%s' starts with '?', the " +
                 "mark of a may-pass name") % (macro, name, check),
                "drop the '?' and start the reason with \"may pass: \"",
                "test/qemu/qemu_test.bzl, \"qemu_test: expected_skips\"",
            )
        if not reason:
            return refusal(
                "%s(%s): expected_skips[%s] has no reason" % (
                    macro,
                    name,
                    check,
                ),
                "write the reason the check may skip as the value of " +
                "expected_skips[%s]" % check,
                "test/qemu/qemu_test.bzl, \"qemu_test: expected_skips\"",
            )
    return None

def matrix_skips_refusal(name, expected_skips, by_fstype, fstypes):
    """Why qemu_test_matrix(name, ...) refuses its expected skips, or None."""
    prefix = "qemu_test_matrix(%s): " % name
    for fstype, skips in by_fstype.items():
        if fstype not in fstypes:
            return refusal(
                prefix + ("expected_skips_by_fstype key %s is not in " +
                          "fstypes") % fstype,
                "use a key that is in fstypes, or add %s to fstypes" % fstype,
                "test/qemu/qemu_test.bzl, \"qemu_test_matrix: expected_skips_by_fstype\"",
            )
        for check in skips:
            if check in expected_skips:
                return refusal(
                    prefix + (
                        "%s is in expected_skips and in " +
                        "expected_skips_by_fstype[%s]"
                    ) % (check, fstype),
                    "list %s in expected_skips or in " % check +
                    "expected_skips_by_fstype[%s], not both" % fstype,
                    "test/qemu/qemu_test.bzl, \"qemu_test_matrix: expected_skips_by_fstype\"",
                )
    return None

def kernel_skips_refusal(name, expected_skips, by_kernel, kernels):
    """Why kernel_facts_test(name, ...) refuses its expected skips, or None."""
    prefix = "kernel_facts_test(%s): " % name
    for kernel, skips in by_kernel.items():
        if kernel not in kernels:
            return refusal(
                prefix + ("expected_skips_by_kernel key %s is not in " +
                          "kernels") % kernel,
                "use a key that is in kernels, or add %s to kernels" % kernel,
                "test/qemu/kernel_facts.bzl, \"kernel_facts_test: expected_skips_by_kernel\"",
            )
        for check in skips:
            if check in expected_skips:
                return refusal(
                    prefix + (
                        "%s is in expected_skips and in " +
                        "expected_skips_by_kernel[%s]"
                    ) % (check, kernel),
                    "list %s in expected_skips or in " % check +
                    "expected_skips_by_kernel[%s], not both" % kernel,
                    "test/qemu/kernel_facts.bzl, \"kernel_facts_test: expected_skips_by_kernel\"",
                )
    return None

MAY_PASS = "may pass: "

def expected_skips_args(expected_skips):
    """run-qemu.sh's --expected-skips=, always: the sorted names.

    A name whose reason starts with MAY_PASS is written "?NAME": the kernel's
    caches choose whether its check meets the device, so it may skip or pass.
    """
    return ["--expected-skips=" + ",".join([
        ("?" if expected_skips[n].startswith(MAY_PASS) else "") + n
        for n in sorted(expected_skips)
    ])]

def cpus_refusal(macro, name, cpus):
    """Why macro(name, cpus = ...) refuses the vCPU count, or None.

    The count becomes the `cpu:N` tag. qemu_test passes it to run-qemu.sh
    as --cpus (QEMU's -smp) always, so there a count below 1 would reach
    QEMU; qemu_cc_test passes --cpus only above 1 (cpus_args in
    test/qemu/qemu_cc_test.bzl), so there it would reach the tag alone.
    Neither macro accepts a count below 1 without this refusal.
    """
    if cpus < 1:
        return refusal(
            "%s(%s): cpus must be a positive integer, got %d" % (
                macro,
                name,
                cpus,
            ),
            "set cpus to 1 or more",
            "test/qemu/qemu_test.bzl, \"qemu_test: cpus\"",
        )
    return None

# The needs a test can declare (the `needs` attribute of qemu_test,
# qemu_test_matrix and qemu_cc_test). "smp": the test needs two or more vCPUs
# running at the same time; race tests require KVM, so the macro tags it
# `no-remote-exec` (and `needs-smp`, which //tools:no_remote_exec_budgets_test
# reads).
NEEDS = ["smp"]

def needs_refusal(macro, name, needs, cpus):
    """Why macro(name, needs = ...) refuses the declared needs, or None."""
    for need in needs:
        if need not in NEEDS:
            return refusal(
                "%s(%s): unknown need %r, the allowed ones are %s" % (
                    macro,
                    name,
                    need,
                    NEEDS,
                ),
                "use one of the allowed needs, %s, in needs" % NEEDS,
                "test/qemu/qemu_test.bzl, \"qemu_test: needs\"",
            )
    if "smp" in needs and cpus < 2:
        return refusal(
            "%s(%s): needs = [\"smp\"] requires cpus >= 2, got %d" % (
                macro,
                name,
                cpus,
            ),
            "set cpus to 2 or more, or drop \"smp\" from needs",
            "test/qemu/qemu_test.bzl, \"qemu_test: needs\"",
        )
    return None

def uml_refusal(
        name,
        cpus,
        flight_check,
        kill_on,
        env,
        flight_recorder):
    """Why qemu_cc_test(name, uml = True, ...) refuses this call, or None.

    What uml_runner.cc does not carry into the guest or the run: the guest
    has one CPU and no virtio-serial port, the runner has no --kill-on, the
    test's `env` is that of the QEMU target (and the
    runner honours none of it), the kernel command-line word of
    `flight_recorder` never reaches UML.

    `modules` is not refused: the guest has none, and every module of the
    bundle is a `module_<name>` row of test_needs.txt, which the runner checks
    against uml_provides.txt (a module the UML kernel does not build in
    refuses the run). `dmsetup` needs nothing carried: the same initramfs
    holds it.
    """
    for what, given in [
        ("cpus > 1", cpus > 1),
        ("flight_check", flight_check),
        ("kill_on", kill_on),
        ("env", env),
        ("flight_recorder", flight_recorder),
    ]:
        if given:
            return refusal(
                "qemu_cc_test(%s): uml = True does not support %s yet" % (
                    name,
                    what,
                ),
                "drop %s from the call, or set uml = False" % what,
                "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: uml\"",
            )
    return None

def block_size_refusal(macro, name, block_size, disks, uml, ram_disks):
    """Why macro(name, block_size = ...) refuses this call, or None.

    block_size sets the logical block size of the virtio-blk disks of `disks`
    (run-qemu.sh $DCFS_BLOCK_SIZE). run-qemu.sh formats those images on the
    host: mkfs.xfs with 512-byte sectors and mke2fs with 1 KiB blocks on a
    small image do not mount on a 4096-byte logical device, so only btrfs
    disks may ask. UML's ubd disks have no such setting, and RAM disks are
    not virtio-blk images.
    """
    if not block_size:
        return None
    for what, given in [
        ("uml = True", uml),
        ("ram_disks", ram_disks),
        ("a disk that is not btrfs", [d for d in disks if d[1] != "btrfs"]),
    ]:
        if given:
            return refusal(
                "%s(%s): block_size does not work with %s" % (
                    macro,
                    name,
                    what,
                ),
                "drop block_size, or drop %s" % what,
                "test/qemu/qemu_test.bzl, \"qemu_test: block_size\"",
            )
    return None

def shard_refusal(name, shard_count, uml):
    """Why qemu_cc_test(name, shard_count = ...) refuses this call, or None.

    Bazel runs the test once per shard; the guest's gtest takes its share of
    the cases (run-qemu.sh carries the shard in). The UML runner carries
    nothing of it, so every shard would run every case.
    """
    if shard_count == None:
        return None
    if type(shard_count) != "int" or shard_count < 2:
        return refusal(
            ("qemu_cc_test(%s): shard_count must be an integer of 2 or " +
             "more, or None, got %s") % (name, repr(shard_count)),
            "set shard_count to an integer of 2 or more, or to None",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: shard_count\"",
        )
    if uml:
        return refusal(
            ("qemu_cc_test(%s): shard_count does not work with uml = True " +
             "(the UML runner runs the whole test in every shard)") % name,
            "drop shard_count, or set uml = False",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: shard_count\"",
        )
    return None

DEFAULT_KERNEL = "//test/env:kernel"

def kernel_refusal(name, kernel, uml):
    """Why qemu_cc_test(name, kernel = ...) refuses this call, or None.

    A kernel other than the default is one with a need of its own (no NFS
    client: need no_nfs_client), which the UML kernel does not provide: the
    `_uml` target would run on a kernel with the client.
    """
    if kernel != DEFAULT_KERNEL and uml:
        return refusal(
            ("qemu_cc_test(%s): kernel = %s does not work with uml = True " +
             "(the UML target runs on the UML kernel, not on that one)") % (
                name,
                kernel,
            ),
            ("drop kernel to use the default (%s), or set uml = False" %
             DEFAULT_KERNEL),
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: kernel\"",
        )
    return None

def power_cut_refusal(name, power_cut, kill_on, uml):
    """Why qemu_cc_test(name, power_cut = [...]) refuses this call, or None."""
    if power_cut and (kill_on or uml):
        return refusal(
            "qemu_cc_test(%s): power_cut excludes kill_on and uml" % name,
            "drop power_cut, or drop kill_on and uml (a time-travel test " +
            "cuts by a time_travel_schedule)",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: power_cut\"",
        )
    return None

def cc_kernel_failure_refusal(name, kernel_failure, uml):
    """Why qemu_cc_test(name, kernel_failure = ...) refuses this, or None.

    Only the QEMU runner tolerates a kernel's failure.
    """
    if kernel_failure not in (None, "expected"):
        return refusal(
            "qemu_cc_test(%s): kernel_failure must be None or " % name +
            "\"expected\"",
            "set kernel_failure = \"expected\", or drop it",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: kernel_failure\"",
        )
    if kernel_failure and uml:
        return refusal(
            "qemu_cc_test(%s): kernel_failure excludes uml" % name,
            "drop kernel_failure or uml",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: kernel_failure\"",
        )
    return None

def expect_hang_refusal(name, kill_on, env):
    """Why qemu_cc_test(name, expect_hang = True) refuses this call, or None.

    The dump of the hung guest's tasks (test/qemu/sysrq_dump.h, and for UML
    test/qemu/uml_mconsole.h) is made by a normal boot with a limit over 20 s:
    kill mode has none, and a limit of 20 s or less has no keys. A test that
    cannot get the dump can never pass.
    """
    limit = env.get("TIMEOUT", "0")
    if kill_on or not limit.isdigit() or int(limit) <= 20:
        return refusal(
            ("qemu_cc_test(%s): expect_hang needs a normal boot (no " +
             "kill_on) and env TIMEOUT over 20 s: a boot without " +
             "the dump of its tasks cannot pass") % name,
            "drop kill_on, and set env TIMEOUT to a number of " +
            "seconds over 20",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: expect_hang\"",
        )
    return None

def time_travel_refusal(name, uml, time_travel, macro = "qemu_cc_test"):
    """Why macro(name, time_travel = True) refuses this call, or None.

    Time travel is the UML kernel's (`time-travel` on its command line); the
    QEMU guest has none, so a time-travel test has no QEMU target.
    `time_travel` is False, True (plain `time-travel`) or "ext"
    (`time-travel=ext:`, the disk served by uml_time_travel_host).
    """
    if time_travel not in (False, True, "ext"):
        return refusal(
            "%s(%s): time_travel = %r is not False, True or \"ext\"" % (
                macro,
                name,
                time_travel,
            ),
            "set time_travel to False, True or \"ext\"",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: time_travel\"",
        )
    if time_travel and not uml:
        return refusal(
            ("%s(%s): time_travel = %r needs uml = True (the QEMU " +
             "guest has no time travel)") % (macro, name, time_travel),
            "set uml = True, or drop time_travel",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: time_travel\"",
        )
    return None

def qemu_test_targets(uml, time_travel):
    """Which targets qemu_test(name, uml, time_travel) declares.

    The QEMU target `<name>` (not for a time-travel test, which is UML's
    alone) and the UML one `<name>_uml`.
    """
    return {"qemu": not time_travel, "uml": uml}

def uml_boots_refusal(name, time_travel, boots, macro = "qemu_cc_test"):
    """Why macro(name, uml_boots = boots) refuses this call, or None.

    A guest boots once, or `boots` times to have the logs of its boots
    compared, which only a time-travel=ext guest's are (its clock is a
    function of its inputs).
    """
    if type(boots) != "int" or boots < 1:
        return refusal(
            "%s(%s): uml_boots = %r is not a count" % (macro, name, boots),
            "set uml_boots to a whole number of 1 or more",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: uml_boots\"",
        )
    if boots > 1 and time_travel != "ext":
        return refusal(
            ("%s(%s): uml_boots = %d needs time_travel = \"ext\" (only " +
             "its boots can be compared)") % (macro, name, boots),
            "set time_travel = \"ext\", or uml_boots = 1",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: uml_boots\"",
        )
    return None

def uml_shell_boots_refusal(name, boots, request_log):
    """Why qemu_test(name, uml_boots = boots) refuses this call, or None.

    A shell test prints no TT-LOG lines, so the boots of one can be compared
    only on the host's request log (uml_runner compares its TT-REQ lines).
    """
    if boots > 1 and not request_log:
        return refusal(
            ("qemu_test(%s): uml_boots = %d has nothing to compare, " +
             "because a shell test prints no TT-LOG lines") % (name, boots),
            "set time_travel_request_log = True, whose TT-REQ lines the " +
            "boots are compared on",
            "test/qemu/qemu_test.bzl, \"qemu_test: uml_boots\"",
        )
    return None

# The seed of a time-travel=ext guest's randomness (a hexadecimal number: the
# kernel's `dcfs_seed=` word, third_party/linux/0002-um-seeded-random.patch)
# unless the target says another.
UML_DEFAULT_SEED = "dcf5"

def uml_seed_refusal(name, time_travel, seed, boots, macro = "qemu_cc_test"):
    """Why macro(name, uml_seed = seed) refuses this call, or None.

    The seed is for a time-travel=ext guest only (the one whose boots can be
    compared): a hexadecimal number of at most 16 digits, or None for a
    guest that takes the host's randomness, which only a target of two or
    more boots can show (they must differ).
    """
    if seed == None:
        if time_travel != "ext":
            return refusal(
                ("%s(%s): uml_seed = None needs time_travel = \"ext\" " +
                 "(only its guest has a seed to leave out)") % (macro, name),
                "set time_travel = \"ext\", or drop uml_seed",
                "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: uml_seed\"",
            )
        if boots < 2:
            return refusal(
                ("%s(%s): uml_seed = None says the guest's boots differ, " +
                 "which needs uml_boots = 2 or more") % (macro, name),
                "set uml_boots = 2 or more, or give uml_seed a value",
                "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: uml_seed\"",
            )
        return None
    if type(seed) != "string" or not seed or len(seed) > 16 or any(
        [c not in "0123456789abcdef" for c in seed.elems()],
    ):
        return refusal(
            ("%s(%s): uml_seed = %r is not 1 to 16 lowercase " +
             "hexadecimal digits") % (macro, name, seed),
            "write uml_seed as 1 to 16 characters of 0-9 and a-f",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: uml_seed\"",
        )
    if seed != UML_DEFAULT_SEED and time_travel != "ext":
        return refusal(
            ("%s(%s): uml_seed needs time_travel = \"ext\" (only its " +
             "guest is deterministic)") % (macro, name),
            "set time_travel = \"ext\", or drop uml_seed",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: uml_seed\"",
        )
    return None

def time_travel_schedule_refusal(
        name,
        time_travel,
        schedule,
        macro = "qemu_cc_test",
        boots = 1,
        seed = UML_DEFAULT_SEED):
    """Why macro(name, time_travel_schedule = schedule) refuses this call, or None.

    The schedule is the completion order of a time-travel=ext guest's disk
    requests (uml_time_travel_host, `order N before M` rules): only that
    guest has a controller to decide it. "" is no schedule. A `cut` rule
    ends the first boot as a power loss, and the second (`boots` = 2) starts
    from the images it left, with no schedule (uml_runner, row F1540 b2).
    """
    if type(schedule) != "string":
        return refusal(
            "%s(%s): time_travel_schedule = %r is not a string" % (
                macro,
                name,
                schedule,
            ),
            "set time_travel_schedule to a string of rules",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: time_travel_schedule\"",
        )
    if schedule and time_travel != "ext":
        return refusal(
            ("%s(%s): time_travel_schedule needs time_travel = \"ext\" " +
             "(only its guest's disk completions are scheduled)") % (
                macro,
                name,
            ),
            "set time_travel = \"ext\", or drop time_travel_schedule",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: time_travel_schedule\"",
        )
    if "'" in schedule:
        return refusal(
            ("%s(%s): time_travel_schedule holds a quote, which the " +
             "runner's argument is quoted with") % (macro, name),
            "remove the quote from time_travel_schedule",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: time_travel_schedule\"",
        )

    # Only the boot after the cut checks what it left; a cut boot's logs are
    # not compared, so there is nothing for uml_seed = None to show.
    for rule in schedule.replace("\n", ";").split(";"):
        if rule.split("#")[0].strip().split(" ")[0] != "cut":
            continue
        if boots != 2:
            return refusal(
                ("%s(%s): time_travel_schedule has a `cut` rule, which " +
                 "needs uml_boots = 2: the second boot starts from the " +
                 "images it leaves and checks them") % (macro, name),
                "set uml_boots = 2, or drop the `cut` rule",
                "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: time_travel_schedule\"",
            )
        if seed == None:
            return refusal(
                ("%s(%s): time_travel_schedule has a `cut` rule, whose " +
                 "boots are not compared, so uml_seed = None shows " +
                 "nothing") % (macro, name),
                "give uml_seed a value, or drop the `cut` rule",
                "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: time_travel_schedule\"",
            )
    return None

def time_travel_request_log_refusal(name, time_travel, request_log, macro = "qemu_cc_test"):
    """Why macro(name, time_travel_request_log = request_log) refuses this call, or None.

    The log is the time-travel host's (uml_time_travel_host, TT-REQ lines):
    only a time_travel = "ext" guest has that host.
    """
    if type(request_log) != "bool":
        return refusal(
            "%s(%s): time_travel_request_log = %r is not a bool" % (
                macro,
                name,
                request_log,
            ),
            "set time_travel_request_log to True or False",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: time_travel_request_log\"",
        )
    if request_log and time_travel != "ext":
        return refusal(
            ("%s(%s): time_travel_request_log needs time_travel = " +
             "\"ext\" (only its host serves the disk)") % (macro, name),
            "set time_travel = \"ext\", or drop time_travel_request_log",
            "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: time_travel_request_log\"",
        )
    return None

def uml_time_travel_args(
        time_travel,
        boots = 1,
        host = None,
        seed = UML_DEFAULT_SEED,
        schedule = "",
        request_log = False):
    """The uml_runner arguments a time-travel guest gets.

    Args:
        time_travel: False, True or "ext".
        boots: how many times the guest boots (uml_boots_refusal).
        host: the label expression of uml_time_travel_host, for "ext".
        seed: the guest's random seed, for "ext" (uml_seed_refusal), or
            None to leave the host's randomness in: the runner then fails a
            run whose boots agree.
        schedule: the completion order of the disk requests, for "ext"
            (time_travel_schedule_refusal); "" for none.
        request_log: whether the host prints a TT-REQ line per request
            (time_travel_request_log_refusal).
    """
    if time_travel == "ext":
        return ["--time-travel=ext", "--time-travel-host", host] + (
            ["--boots", str(boots)] if boots > 1 else []
        ) + (["--seed", seed] if seed else ["--unseeded"]) + (
            # Bazel splits `args` at spaces unless quoted.
            ["--schedule", "'" + schedule + "'"] if schedule else []
        ) + (["--time-travel-request-log", "1"] if request_log else [])
    return ["--time-travel"] if time_travel else []

def uml_sanitizers_refusal(name, uml, uml_sanitizers):
    """Why qemu_test(name, uml_sanitizers = True) refuses this call, or None."""
    if uml_sanitizers and not uml:
        return refusal(
            ("qemu_test(%s): uml_sanitizers = True needs uml = True (it " +
             "says the UML target runs in the sanitizer builds)") % name,
            "set uml = True, or drop uml_sanitizers",
            "test/qemu/qemu_test.bzl, \"qemu_test: uml_sanitizers\"",
        )
    return None

def uml_qemu_test_refusal(
        name,
        cpus,
        needs,
        kernel_failure,
        power_cut,
        boots,
        ram_disks,
        systemd_image,
        cmdline,
        disks):
    """Why qemu_test(name, uml = True, ...) refuses this call, or None.

    What uml_runner.cc does not carry into a shell-driven guest: the guest
    has one CPU (and so no `smp` need), the runner does not expect a kernel
    failure, cut the power, boot twice, hold the disks in RAM, boot a systemd
    image, it names no SCSI
    disk (ubd disks only), and a command line with a quote would split the
    words it passes to the guest.
    """
    for what, given in [
        ("cpus > 1", cpus > 1),
        ("needs", needs),
        ("kernel_failure", kernel_failure),
        ("power_cut", power_cut),
        ("boots > 1", boots > 1),
        ("ram_disks", ram_disks),
        ("systemd_image", systemd_image),
        ("a cmdline with a quote", "'" in cmdline),
        ("SCSI disks", [d for d in disks if d[0].startswith("sd")]),
    ]:
        if given:
            return refusal(
                "qemu_test(%s): uml = True does not support %s" % (
                    name,
                    what,
                ),
                "drop %s from the call, or set uml = False" % what,
                "test/qemu/qemu_test.bzl, \"qemu_test: uml\"",
            )
    return None

def qemu_cc_test_refusal(name, size, timeout):
    """Why qemu_cc_test(name, ...) refuses this call, or None."""
    if size == None:
        return refusal(
            "qemu_cc_test(%s): size is required (the test tier)" % name,
            "set size to the test's tier: small, medium, large or enormous",
            "docs/rules/style/test-tiers.md",
        )
    if timeout != None:
        return refusal(
            "qemu_cc_test(%s): timeout is not a test's to set" % name,
            "delete the timeout attribute: its class is the entry of the " +
            "test's label in GUEST_LIMITS, test/qemu/guest_limits.bzl",
            "test/qemu/README.md, \"Guest timeout\"",
        )
    return None

_LETTERS = "abcdefghijklmnopqrstuvwxyz"

def virtio_devices(disks, ram_disks, rootfs, systemd_image, flight_check):
    """The virtio-mmio devices a guest receives, in slot order.

    The microvm machine has four usable virtio-mmio slots (the fifth shares
    IRQ 8 with the RTC: genirq "Flags mismatch irq 8"). Every guest gets the
    coverage disk's slot, which only `bazel coverage` fills but every target
    must leave free (test/qemu/coverage.bzl:coverage_args). A vd<letter> spec
    takes the slot of its letter, with fillers below the highest letter
    (test/qemu/scripts/run-qemu.sh); sd<letter> specs share one virtio-scsi
    controller; ram_disks guests have no vd devices.
    """
    devices = []
    letters = {}
    scsi = False
    for d in disks:
        # A name that is neither vd<letter> nor sd<letter> is counted as
        # nothing here because run-qemu.sh refuses the call (the `case "$dev"`
        # over the disk specs: "is not a disk name").
        name = d[0]
        if len(name) == 3 and name[2].isalpha():
            if name.startswith("vd"):
                letters[name[2]] = name
            elif name.startswith("sd"):
                scsi = True
    if letters and not ram_disks:
        highest = sorted(letters.keys())[-1]
        for index in range(_LETTERS.index(highest) + 1):
            letter = _LETTERS[index]
            if letter in letters:
                devices.append(letters[letter])
            elif index == 0:
                devices.append("vda filler")
            else:
                devices.append("filler%d" % index)
    if scsi:
        devices.append("virtio-scsi controller")
    if rootfs:
        devices.append("rootfs")
    if systemd_image:
        devices.append("systemd image")
    if flight_check:
        devices.append("virtio console")
    devices.append("coverage disk")
    return devices

_MAX_VIRTIO_DEVICES = 4

def device_refusal(label, devices, known):
    """Why a target needing `devices` is refused, or None.

    `known` maps the labels of targets that already exceed the limit to the
    count each may not exceed (test/qemu/device_limit.bzl); it only shrinks.
    """
    count = len(devices)
    allowed = known.get(label)
    if allowed == None:
        if count <= _MAX_VIRTIO_DEVICES:
            return None
        return refusal(
            ("%s needs %d virtio-mmio devices (%s), more than the %d a " +
             "microvm guest has: the fifth collides with the RTC (genirq: " +
             "Flags mismatch irq 8)") % (
                label,
                count,
                ", ".join(devices),
                _MAX_VIRTIO_DEVICES,
            ),
            "move disks behind the virtio-scsi controller, or list the " +
            "target in test/qemu/device_limit.bzl",
            "docs/rules/design/design-virtio-device-limit.md",
        )
    if count <= _MAX_VIRTIO_DEVICES:
        return refusal(
            ("%s needs %d virtio-mmio devices and is listed in " +
             "test/qemu/device_limit.bzl") % (label, count),
            "remove %s from the list in test/qemu/device_limit.bzl" % label,
            "docs/rules/design/design-virtio-device-limit.md",
        )
    if count < allowed:
        return refusal(
            ("%s needs %d virtio-mmio devices and is listed at %d in " +
             "test/qemu/device_limit.bzl") % (label, count, allowed),
            "lower the entry of %s in test/qemu/device_limit.bzl to %d" % (
                label,
                count,
            ),
            "docs/rules/design/design-virtio-device-limit.md",
        )
    if count > allowed:
        return refusal(
            ("%s needs %d virtio-mmio devices, more than the %d the known " +
             "list (test/qemu/device_limit.bzl) allows it: the list only " +
             "shrinks") % (label, count, allowed),
            ("move disks behind the virtio-scsi controller until %s " +
             "needs %d or fewer") % (label, allowed),
            "docs/rules/design/design-virtio-device-limit.md",
        )
    return None

def scripts_cpio_name(script, ram_disks, systemd):
    """The name of the archive of a test's guest scripts (qemu_test.bzl).

    A double underscore, which no script's name holds, sets off each
    variation, so that two tests whose scripts and variations differ never
    get one name (a systemd test of power.sh and a plain test of
    power_systemd.sh).

    Args:
        script: the guest script's file name, e.g. "cancel.sh"; "" for a
            test whose program is a binary in its image.
        ram_disks: whether the test's disks are the guest's RAM.
        systemd: whether the test boots a systemd image.

    Returns:
        The rule's name, without the `_cpio`.
    """
    return "scripts_" + (script[:-len(".sh")] if script else "_none") + (
        "__ram" if ram_disks else ""
    ) + ("__systemd" if systemd else "")

def scripts_cpio_refusal(script, existing_cmd, cmd):
    """Why qemu_test refuses to share an archive rule, or None.

    Args:
        script: the guest script's file name; it ends .sh and holds no `__`,
            which scripts_cpio_name sets off each variation with.
        existing_cmd: the cmd of the rule of that name already declared, or
            None. One archive rule has one command: a test whose cmd
            differs from the declared one is refused.
        cmd: the cmd this test computes for it.

    Returns:
        The message for fail(), or None.
    """
    if script and (not script.endswith(".sh") or "__" in script):
        return refusal(
            ("guest_script %s: a guest script's name ends .sh and holds " +
             "no __") % script,
            "rename the script so it ends .sh and holds no __",
            "test/qemu/refusals.bzl, \"scripts_cpio_refusal: script\"",
        )
    if existing_cmd != None and existing_cmd != cmd:
        return refusal(
            ("the archive of %s is declared with another command: " +
             "%s != %s") % (script, existing_cmd, cmd),
            "give this test the declared command: its archive name is set " +
            "by script, ram_disks and systemd (scripts_cpio_name)",
            "test/qemu/refusals.bzl, \"scripts_cpio_refusal: existing_cmd\"",
        )
    return None

def guest_helpers_refusal(by_script, rare, staged):
    """Why guest_helpers.bzl's lists are refused, or None.

    Args:
        by_script: GUEST_HELPERS_OF_SCRIPT, the rare helpers of each script's
            guest.
        rare: RARE_GUEST_HELPERS.
        staged: the names the guest_bin rule stages (GUEST_BIN in BUILD).

    Returns:
        The message for fail(), or None.
    """
    used = {h: True for hs in by_script.values() for h in hs}
    for helper in rare:
        if helper not in used:
            return refusal(
                "%s is a rare helper no script's guest holds: it is never " %
                helper + "installed",
                "add it to a script's entry of GUEST_HELPERS_OF_SCRIPT, or " +
                "delete it from RARE_GUEST_HELPERS",
                "test/qemu/guest_helpers.bzl",
            )
        if helper not in staged:
            return refusal(
                "%s is in RARE_GUEST_HELPERS and not in GUEST_BIN" % helper,
                "stage it in GUEST_BIN in test/qemu/BUILD.bazel",
                "test/qemu/guest_helpers.bzl",
            )
    for script, helpers in by_script.items():
        for helper in helpers:
            if helper not in rare:
                return refusal(
                    "%s: %s is not in RARE_GUEST_HELPERS" % (script, helper),
                    "add it to RARE_GUEST_HELPERS",
                    "test/qemu/guest_helpers.bzl",
                )
    return None

_EXPANSIONS = [
    "location",
    "locations",
    "rootpath",
    "rootpaths",
    "execpath",
    "execpaths",
]

def host_sh_env_refusal(name, env):
    """The message for a host_sh_test env that sh_test would expand differently.

    sh_test expands make variables ($(CC), $(COMPILATION_MODE), ...) and $$ in
    env; host_sh_test expands only labels' paths. A value with anything else
    would silently differ, so it is refused.

    Args:
        name: the test's name.
        env: the test's env dict.

    Returns:
        The message, or None.
    """
    for key, value in sorted(env.items()):
        found = None
        if "$$" in value:
            found = "$$"
        for part in value.split("$(")[1:]:
            word = part.split(" ")[0].split(")")[0]
            if found == None and word not in _EXPANSIONS:
                found = "$(" + word + ")"
        if found:
            return refusal(
                ("host_sh_test(%s): env %s holds %s, which sh_test would " +
                 "expand as a make variable or an escape and this rule " +
                 "does not") % (name, key, found),
                "write only $(location), $(rootpath), $(execpath) or their " +
                "plurals in env %s" % key,
                "test/qemu/host_sh.bzl, \"host_sh_test: env\"",
            )
    return None

def sanitized_refusal(
        name,
        sanitized,
        uml,
        no_dcfs,
        checked_dcfs,
        size):
    """Why qemu_test(name, sanitized = True, ...) refuses this call, or None."""
    if sanitized and (
        uml or no_dcfs or checked_dcfs or
        size != "enormous"
    ):
        return refusal(
            "qemu_test(%s): sanitized needs enormous :initramfs" % name,
            "set size = \"enormous\" and drop uml, no_dcfs and " +
            "checked_dcfs, or drop sanitized",
            "test/qemu/qemu_test.bzl, \"qemu_test: sanitized\"",
        )
    return None

def uml_only_refusal(name, uml_only, uml):
    """Why qemu_test(name, uml_only = True) refuses this call, or None."""
    if uml_only and not uml:
        return refusal(
            "qemu_test(%s): uml_only = True needs uml = True" % name,
            "set uml = True, or drop uml_only",
            "test/qemu/qemu_test.bzl, \"qemu_test: uml_only\"",
        )
    return None

def tags_by_fstype_refusal(name, tags_by_fstype, fstypes):
    """Why qemu_test_matrix(name, tags_by_fstype = ...) refuses its keys."""
    for fstype in tags_by_fstype:
        if fstype not in fstypes:
            return refusal(
                "%s: tags_by_fstype key %s is not in fstypes" % (
                    name,
                    fstype,
                ),
                "use a key that is in fstypes, or add %s to fstypes" % fstype,
                "test/qemu/qemu_test.bzl, \"qemu_test_matrix: tags_by_fstype\"",
            )
    return None

def host_sh_srcs_refusal(name, srcs):
    """Why host_sh_test(name, srcs = srcs) refuses the number of scripts."""
    if len(srcs) != 1:
        return refusal(
            "host_sh_test %s: one script in srcs" % name,
            "list exactly one script in srcs",
            "test/qemu/host_sh.bzl, \"host_sh_test: srcs\"",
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

def guest_margin_label_refusal(label):
    """Why guest_margin_test refuses a label that is not of this package."""
    if not label.startswith(":"):
        return refusal(
            "%s is not in this package" % label,
            "name the archive by a label of this package, such as :name",
            "test/qemu/README.md, \"Guest image margin\"",
        )
    return None

def guest_margin_row_refusal(name, mem, cpus, image, modules):
    """Why guest_margin_test refuses a guest whose arguments lack a field."""
    if not mem:
        return refusal(
            "%s: no --mem for the default build in its arguments" % name,
            "give the guest's args a --mem for the default build",
            "test/qemu/README.md, \"Guest image margin\"",
        )
    for what, value in (("image", image), ("modules", modules)):
        if not value:
            return refusal(
                "%s: no %s archive in its arguments" % (name, what),
                "give the guest's args the %s archive" % what,
                "test/qemu/README.md, \"Guest image margin\"",
            )
    if not cpus:
        return refusal(
            "%s: no --cpus in its arguments" % name,
            "give the guest's args a --cpus",
            "test/qemu/README.md, \"Guest image margin\"",
        )
    return None

def guest_margin_kind_refusal(name, kind):
    """The refusal of an e2e guest of a kind guest_margin_test cannot read."""
    return refusal(
        ("%s: an e2e guest of kind %s, which guest_margin_test does not " +
         "know how to read the archives and memory of") % (name, kind),
        "give it a kind it reads (_host_sh_test or _tla_trace_test), or " +
        "teach guest_margin_test to read the new kind",
        "test/qemu/README.md, \"Guest image margin\"",
    )

def kernel_series_refusal(name, off):
    """Why kernel_series = `off` of the test `name` is refused, or None."""
    if off != None and (type(off) != "string" or not off):
        return refusal(
            "%s: kernel_series is %s" % (
                name,
                "empty" if off == "" else str(off),
            ),
            "give the reason the test has no variants on the other " +
            "kernels, or delete kernel_series",
            "test/qemu/kernel_variants.bzl",
        )
    return None

def kernel_tables_refusal(package, rules, push, not_on, kernels, push_tag):
    """Why the tables of kernel_variants.bzl name something the package lacks.

    manual_guest_tests_suite calls it last in a package, with its rules, so
    that an entry cannot go stale. A push entry is a variant that exists,
    carries the push tag and can be run by it: ci_test_driver --tag=TAG
    --include-manual leaves out a test tagged llvm_static_analyzer.

    Args:
        package: the package being loaded.
        rules: its rules, name -> tags.
        push: the PUSH table (label -> kernel -> reason).
        not_on: the NOT_ON table, of the same shape.
        kernels: the names of the variant kernels.
        push_tag: the tag of the push set.

    Returns:
        The refusal of the first entry in error, or None.
    """
    names = rules.keys()
    why = {
        "PUSH": "say in the entry why the test is on that kernel in every push",
        "NOT_ON": "name the kernel and the change behind it, or the reason " +
                  "the test cannot run there",
    }
    for table_name, table in [("PUSH", push), ("NOT_ON", not_on)]:
        for label, entries in table.items():
            if not label.startswith("//%s:" % package):
                continue
            base = label.split(":")[1]
            if base not in names:
                return refusal(
                    "%s names %s, which is not a test declared in package %s" %
                    (table_name, label, package),
                    "name a declared test, or delete the entry",
                    "test/qemu/kernel_variants.bzl",
                )
            for kernel, reason in entries.items():
                if kernel not in kernels:
                    return refusal(
                        ("%s names kernel %s of %s, which is not a variant " +
                         "kernel (%s)") % (
                            table_name,
                            kernel,
                            label,
                            ", ".join(kernels),
                        ),
                        "use one of them, or delete the entry",
                        "test/qemu/kernel_variants.bzl",
                    )
                if not reason:
                    return refusal(
                        "%s gives %s on %s no reason" %
                        (table_name, label, kernel),
                        why[table_name],
                        "test/qemu/kernel_variants.bzl",
                    )
                if table_name == "PUSH" and kernel in not_on.get(label, {}):
                    return refusal(
                        "%s is on kernel %s in PUSH and in NOT_ON" %
                        (label, kernel),
                        "delete one of the entries",
                        "test/qemu/kernel_variants.bzl",
                    )
                if table_name == "PUSH" and base + "_" + kernel not in names:
                    return refusal(
                        "PUSH has %s on %s, but the package declares no %s_%s" %
                        (label, kernel, base, kernel),
                        "remove the entry, or declare the test with the " +
                        "default kernel and no kernel_series",
                        "test/qemu/kernel_variants.bzl",
                    )
                if table_name == "PUSH":
                    tags = rules[base + "_" + kernel]
                    if push_tag not in tags:
                        return refusal(
                            "PUSH has %s on %s, but %s_%s lacks the tag %s" %
                            (label, kernel, base, kernel, push_tag),
                            "declare the variant from the PUSH table, so " +
                            "that it carries the tag CI selects it by",
                            "test/qemu/kernel_variants.bzl",
                        )
                    if "llvm_static_analyzer" in tags:
                        return refusal(
                            "PUSH has %s on %s, but %s_%s is tagged " %
                            (label, kernel, base, kernel) +
                            "llvm_static_analyzer, which ci_test_driver " +
                            "never runs by another tag",
                            "remove the entry",
                            "test/qemu/kernel_variants.bzl",
                        )
    return None

def kernel_missing_refusal(
        package,
        rules,
        not_on,
        kernels,
        default_tag,
        off_tag):
    """Why a guest test of the package is on the default kernel alone, or None.

    manual_guest_tests_suite calls it last in a package: a test tagged with
    the default kernel has a variant on each other kernel, or the opt-out
    marker, or an entry in NOT_ON for the kernel.

    Args:
        package: the package being loaded.
        rules: its rules, name -> tags.
        not_on: the NOT_ON table.
        kernels: the names of the variant kernels.
        default_tag: the tag of a test on the default kernel.
        off_tag: the tag of a test that gave a reason for having no variants.

    Returns:
        The refusal for the first test that lacks one, or None.
    """
    for name, tags in rules.items():
        if default_tag not in tags or off_tag in tags:
            continue
        label = "//%s:%s" % (package, name)
        for kernel in kernels:
            if kernel in not_on.get(label, {}) or name + "_" + kernel in rules:
                continue
            return refusal(
                "%s is on the default kernel only: it has no %s_%s, no " %
                (label, name, kernel) +
                "opt-out and no NOT_ON entry",
                "declare it by a macro that makes its variants, or give " +
                "kernel_series the reason it has none",
                "test/qemu/kernel_variants.bzl",
            )
    return None

def wrappers_refusal(name, wrappers):
    """Why wrapped_qemu_cc_test(name) refuses `wrappers`, or None."""
    if wrappers in ["suite", "scenario", "off"]:
        return None
    return refusal(
        "%s: wrappers is suite, scenario or off: %s" % (name, wrappers),
        "set wrappers to \"suite\", \"scenario\" or \"off\"",
        "test/qemu/wrapper_calls.bzl, \"wrapped_qemu_cc_test: wrappers\"",
    )
