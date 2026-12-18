# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The calls qemu_test, qemu_test_matrix and qemu_cc_test refuse.

Each function returns the refusal message, or None for an acceptable call; the
macros pass it to fail(). A fail() in a macro cannot be caught by Bazel's
analysis tests, but a function that returns the message can be called from a
skylib unit test (test/qemu/refusals_test.bzl), which pins every message.
"""

def initramfs_refusal(plain_dcfs, checked_dcfs, no_dcfs = False):
    """Why initramfs_for refuses these arguments, or None."""
    if plain_dcfs and checked_dcfs:
        return "plain_dcfs and checked_dcfs exclude each other"
    if no_dcfs and (plain_dcfs or checked_dcfs):
        return "no_dcfs excludes plain_dcfs and checked_dcfs"
    return None

def mem_refusal(mem, asan_mem):
    """Why resolve_mem refuses the resolved allowances, or None."""
    if asan_mem < mem:
        return "asan_mem (%d) is smaller than mem (%d)" % (asan_mem, mem)
    return None

_TIER = "size is required (the test tier; see test/qemu/README.md)"

# russ, 2026-12-11: "One generous limit". A limit guards against a hang and
# tests no correctness, so no test sets its own.
ONE_LIMIT = "eternal"
_ONE_LIMIT = (
    "timeout is not a test's to set: every guest test has the one limit, " +
    "\"eternal\" (test/qemu/README.md, \"Guest timeout\")"
)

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
        return prefix + "exactly one of guest_script and guest_binary"
    if guest_binary != None and not (
        systemd_image and guest_binary.startswith("/")
    ):
        return prefix + (
            "guest_binary is a program in the systemd image: it needs " +
            "systemd_image and an absolute path"
        )
    if size == None:
        return prefix + _TIER
    if timeout != None:
        return prefix + _ONE_LIMIT
    if kernel_failure not in (None, "expected"):
        return prefix + "kernel_failure must be None or \"expected\""
    if systemd_image and rootfs:
        return prefix + "systemd_image and rootfs exclude each other"
    if boots < 1 or (boots > 1 and power_cut):
        return prefix + "boots is 1 or more, and excludes power_cut"
    if ram_disks and (power_cut or boots > 1 or rootfs or systemd_image):
        return prefix + (
            "ram_disks excludes power_cut, boots, rootfs and systemd_image " +
            "(the disks are in the guest's RAM)"
        )
    if ram_disks and [d for d in disks if len(d) > 3]:
        return prefix + "ram_disks disks carry no mkfs options"

    # The guest holds its disks: the 256 MiB default has no room for them, and
    # a test that forgot to size it would run with a warning every time.
    if ram_disks and mem == None:
        return prefix + (
            "ram_disks needs an explicit mem (the guest holds its disks; " +
            "size it from the MEM line, README.md \"Guest memory\")"
        )

    # The profile disk of `bazel coverage` is /dev/vda when no virtio disk is
    # attached, so a RAM disk of that name would collide with it.
    if ram_disks and [d for d in disks if d[0] == "vda"]:
        return prefix + (
            "a ram_disks disk cannot be named vda (the coverage disk's name)"
        )
    if ram_disks and [d for d in disks if d[0].startswith("sd")]:
        return prefix + "a ram_disks disk cannot be a SCSI disk"
    return None

def qemu_test_matrix_refusal(name, disks, size, other_size, timeout):
    """Why qemu_test_matrix(name, ...) refuses this call, or None."""
    prefix = "qemu_test_matrix(%s): " % name
    if not disks:
        return prefix + (
            "disks must have at least one entry " +
            "(the backing source disk, vdb, whose fstype is varied)"
        )
    if size == None or other_size == None:
        return prefix + "size and other_size are required"
    if timeout != None:
        return prefix + _ONE_LIMIT
    return None

def expected_skips_refusal(macro, name, expected_skips, asan = {}):
    """Why macro(name, expected_skips, expected_skips_asan) refuses it, or None.

    A skip is a reviewed decision, so each has its reason.
    """
    for check in asan:
        if check in expected_skips:
            return "%s(%s): %s is in expected_skips and in expected_skips_asan" % (
                macro,
                name,
                check,
            )
    for check, reason in dict(expected_skips, **asan).items():
        # The names travel as one comma-joined, space-tokenised argument.
        if not check or "," in check or check != check.strip() or any([
            c in check
            for c in [" ", "\n", "\t"]
        ]):
            return (
                "%s(%s): expected_skips name '%s' is empty or has a " +
                "comma or white space"
            ) % (macro, name, check)
        if check.startswith("?"):
            return (
                "%s(%s): expected_skips name '%s' starts with '?', the mark " +
                "of a may-pass name"
            ) % (macro, name, check)
        if not reason:
            return "%s(%s): expected_skips[%s] has no reason" % (
                macro,
                name,
                check,
            )
    return None

def matrix_skips_refusal(name, expected_skips, by_fstype, fstypes):
    """Why qemu_test_matrix(name, ...) refuses its expected skips, or None."""
    prefix = "qemu_test_matrix(%s): " % name
    for fstype, skips in by_fstype.items():
        if fstype not in fstypes:
            return prefix + "expected_skips_by_fstype key %s is not in fstypes" % fstype
        for check in skips:
            if check in expected_skips:
                return prefix + (
                    "%s is in expected_skips and in expected_skips_by_fstype[%s]" %
                    (check, fstype)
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
        return "%s(%s): cpus must be a positive integer, got %d" % (
            macro,
            name,
            cpus,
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
            return "%s(%s): unknown need %r, the allowed ones are %s" % (
                macro,
                name,
                need,
                NEEDS,
            )
    if "smp" in needs and cpus < 2:
        return "%s(%s): needs = [\"smp\"] requires cpus >= 2, got %d" % (
            macro,
            name,
            cpus,
        )
    return None

def uml_refusal(
        name,
        cpus,
        flight_check,
        kill_on,
        rootfs,
        env,
        flight_recorder,
        cost_attribution):
    """Why qemu_cc_test(name, uml = True, ...) refuses this call, or None.

    What uml_runner.cc does not carry into the guest or the run: the guest
    has one CPU and no virtio-serial port, the runner has no --kill-on and
    no rootfs disk, the test's `env` is that of the QEMU target (and the
    runner honours none of it), the kernel command-line word of
    `flight_recorder` never reaches UML, and the cost attribution needs
    kprobes, which UML has none of.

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
        ("rootfs", rootfs),
        ("env", env),
        ("flight_recorder", flight_recorder),
        ("cost_attribution", cost_attribution),
    ]:
        if given:
            return "qemu_cc_test(%s): uml = True does not support %s yet" % (
                name,
                what,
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
            return "%s(%s): block_size does not work with %s" % (
                macro,
                name,
                what,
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
        return (
            "qemu_cc_test(%s): shard_count must be an integer of 2 or more, " +
            "or None, got %s"
        ) % (name, repr(shard_count))
    if uml:
        return (
            "qemu_cc_test(%s): shard_count does not work with uml = True " +
            "(the UML runner runs the whole test in every shard)"
        ) % name
    return None

DEFAULT_KERNEL = "//test/env:kernel"

def kernel_refusal(name, kernel, uml):
    """Why qemu_cc_test(name, kernel = ...) refuses this call, or None.

    A kernel other than the default is one with a need of its own (no NFS
    client: need no_nfs_client), which the UML kernel does not provide: the
    `_uml` target would run on a kernel with the client.
    """
    if kernel != DEFAULT_KERNEL and uml:
        return (
            "qemu_cc_test(%s): kernel = %s does not work with uml = True " +
            "(the UML target runs on the UML kernel, not on that one)"
        ) % (name, kernel)
    return None

def expect_hang_refusal(name, kill_on, uml, env):
    """Why qemu_cc_test(name, expect_hang = True) refuses this call, or None.

    The dump of the hung guest's tasks (test/qemu/sysrq_dump.h) is made by a
    normal QEMU boot with a limit over 20 s: kill mode has none, a UML guest
    has no sysrq, and a limit of 20 s or less has no keys. A test that cannot
    get the dump can never pass.
    """
    limit = env.get("TIMEOUT", "0")
    if kill_on or uml or not limit.isdigit() or int(limit) <= 20:
        return (
            "qemu_cc_test(%s): expect_hang needs a normal QEMU boot (no " +
            "kill_on, no uml) and env TIMEOUT over 20 s: a boot without " +
            "the dump of its tasks cannot pass"
        ) % name
    return None

def time_travel_refusal(name, uml, time_travel, macro = "qemu_cc_test"):
    """Why macro(name, time_travel = True) refuses this call, or None.

    Time travel is the UML kernel's (`time-travel` on its command line); the
    QEMU guest has none, so a time-travel test has no QEMU target.
    `time_travel` is False, True (plain `time-travel`) or "ext"
    (`time-travel=ext:`, the disk served by uml_time_travel_host).
    """
    if time_travel not in (False, True, "ext"):
        return (
            "%s(%s): time_travel = %r is not False, True or \"ext\""
        ) % (macro, name, time_travel)
    if time_travel and not uml:
        return (
            "%s(%s): time_travel = %r needs uml = True (the QEMU " +
            "guest has no time travel)"
        ) % (macro, name, time_travel)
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
        return "%s(%s): uml_boots = %r is not a count" % (macro, name, boots)
    if boots > 1 and time_travel != "ext":
        return (
            "%s(%s): uml_boots = %d needs time_travel = \"ext\" (only its " +
            "boots can be compared)"
        ) % (macro, name, boots)
    return None

def uml_shell_boots_refusal(name, boots, request_log):
    """Why qemu_test(name, uml_boots = boots) refuses this call, or None.

    A shell test prints no TT-LOG lines, so the boots of one can be compared
    only on the host's request log (uml_runner compares its TT-REQ lines).
    """
    if boots > 1 and not request_log:
        return (
            "qemu_test(%s): uml_boots = %d has nothing to compare, because " +
            "a shell test prints no TT-LOG lines; fix: set " +
            "time_travel_request_log = True, whose TT-REQ lines the boots " +
            "are compared on; see test/qemu/README.md, \"A UML guest with " +
            "time travel\""
        ) % (name, boots)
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
            return (
                "%s(%s): uml_seed = None needs time_travel = \"ext\" (only " +
                "its guest has a seed to leave out)"
            ) % (macro, name)
        if boots < 2:
            return (
                "%s(%s): uml_seed = None says the guest's boots differ, " +
                "which needs uml_boots = 2 or more"
            ) % (macro, name)
        return None
    if type(seed) != "string" or not seed or len(seed) > 16 or any(
        [c not in "0123456789abcdef" for c in seed.elems()],
    ):
        return (
            "%s(%s): uml_seed = %r is not 1 to 16 lowercase hexadecimal " +
            "digits"
        ) % (macro, name, seed)
    if seed != UML_DEFAULT_SEED and time_travel != "ext":
        return (
            "%s(%s): uml_seed needs time_travel = \"ext\" (only its guest " +
            "is deterministic)"
        ) % (macro, name)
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
        return "%s(%s): time_travel_schedule = %r is not a string" % (
            macro,
            name,
            schedule,
        )
    if schedule and time_travel != "ext":
        return (
            "%s(%s): time_travel_schedule needs time_travel = \"ext\" " +
            "(only its guest's disk completions are scheduled)"
        ) % (macro, name)
    if "'" in schedule:
        return (
            "%s(%s): time_travel_schedule holds a quote, which the runner's " +
            "argument is quoted with"
        ) % (macro, name)

    # Only the boot after the cut checks what it left; a cut boot's logs are
    # not compared, so there is nothing for uml_seed = None to show.
    for rule in schedule.replace("\n", ";").split(";"):
        if rule.split("#")[0].strip().split(" ")[0] != "cut":
            continue
        if boots != 2:
            return (
                "%s(%s): time_travel_schedule has a `cut` rule, which needs " +
                "uml_boots = 2: the second boot starts from the images it " +
                "leaves and checks them"
            ) % (macro, name)
        if seed == None:
            return (
                "%s(%s): time_travel_schedule has a `cut` rule, whose boots " +
                "are not compared, so uml_seed = None shows nothing"
            ) % (macro, name)
    return None

def time_travel_request_log_refusal(name, time_travel, request_log, macro = "qemu_cc_test"):
    """Why macro(name, time_travel_request_log = request_log) refuses this call, or None.

    The log is the time-travel host's (uml_time_travel_host, TT-REQ lines):
    only a time_travel = "ext" guest has that host.
    """
    if type(request_log) != "bool":
        return "%s(%s): time_travel_request_log = %r is not a bool" % (
            macro,
            name,
            request_log,
        )
    if request_log and time_travel != "ext":
        return (
            "%s(%s): time_travel_request_log needs time_travel = \"ext\" " +
            "(only its host serves the disk)"
        ) % (macro, name)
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
        return (
            "qemu_test(%s): uml_sanitizers = True needs uml = True (it " +
            "says the UML target runs in the sanitizer builds)"
        ) % name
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
        read_attribution,
        cmdline,
        disks):
    """Why qemu_test(name, uml = True, ...) refuses this call, or None.

    What uml_runner.cc does not carry into a shell-driven guest: the guest
    has one CPU (and so no `smp` need), the runner does not expect a kernel
    failure, cut the power, boot twice, hold the disks in RAM, boot a systemd
    image or make the read attribution of the checking build, it names no SCSI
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
        ("read_attribution", read_attribution),
        ("a cmdline with a quote", "'" in cmdline),
        ("SCSI disks", [d for d in disks if d[0].startswith("sd")]),
    ]:
        if given:
            return "qemu_test(%s): uml = True does not support %s" % (
                name,
                what,
            )
    return None

def qemu_cc_test_refusal(name, size, timeout):
    """Why qemu_cc_test(name, ...) refuses this call, or None."""
    if size == None:
        return "qemu_cc_test(%s): %s" % (name, _TIER)
    if timeout != None:
        return "qemu_cc_test(%s): %s" % (name, _ONE_LIMIT)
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
        return (
            "%s needs %d virtio-mmio devices (%s), more than the %d a " +
            "microvm guest has: the fifth collides with the RTC (genirq: " +
            "Flags mismatch irq 8); move disks behind the virtio-scsi " +
            "controller, or list the target in test/qemu/device_limit.bzl"
        ) % (label, count, ", ".join(devices), _MAX_VIRTIO_DEVICES)
    if count <= _MAX_VIRTIO_DEVICES:
        return (
            "%s needs %d virtio-mmio devices and is listed in " +
            "test/qemu/device_limit.bzl: remove it from the list"
        ) % (label, count)
    if count < allowed:
        return (
            "%s needs %d virtio-mmio devices and is listed at %d in " +
            "test/qemu/device_limit.bzl: lower the entry to %d"
        ) % (label, count, allowed, count)
    if count > allowed:
        return (
            "%s needs %d virtio-mmio devices, more than the %d the known " +
            "list (test/qemu/device_limit.bzl) allows it: the list only " +
            "shrinks; fix: move disks behind the virtio-scsi controller " +
            "until it needs %d or fewer"
        ) % (label, count, allowed, allowed)
    return None

def scripts_cpio_name(script, ram_disks, systemd):
    """The name of the archive of a test's guest scripts (qemu_test.bzl).

    A double underscore, which no script's name holds, sets off each
    variation, so that two tests whose scripts and variations differ never
    get one name (a systemd test of mount_dcfs.sh and a plain test of
    mount_dcfs_systemd.sh).

    Args:
        script: the guest script's file name, e.g. "cancel.sh"; "" for a
            test whose program is a binary in its systemd image.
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
        script: the guest script's file name.
        existing_cmd: the cmd of the rule of that name already declared, or
            None.
        cmd: the cmd this test computes for it.

    Returns:
        The message for fail(), or None.
    """
    if script and (not script.endswith(".sh") or "__" in script):
        return ("guest_script %s: a guest script's name ends .sh and " +
                "holds no __") % script
    if existing_cmd != None and existing_cmd != cmd:
        return ("the archive of %s is declared with another command: " +
                "%s != %s; fix: give this test the declared command: its " +
                "archive name is set by script, ram_disks and systemd " +
                "(scripts_cpio_name)") % (
            script,
            existing_cmd,
            cmd,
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
            return ("host_sh_test(%s): env %s holds %s, which sh_test would " +
                    "expand as a make variable or an escape and this rule " +
                    "does not: only $(location), $(rootpath), $(execpath) " +
                    "and their plurals are expanded") % (name, key, found)
    return None
