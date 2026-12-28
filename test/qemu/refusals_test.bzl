# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Pins every refusal of qemu_test, qemu_test_matrix and qemu_cc_test.

One skylib unit test per refusal, each asserting the exact message
(test/qemu/refusals.bzl); the macros pass that message to fail().
"""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")
load(
    "//test/qemu:filesystems.bzl",
    "NIGHTLY_TAGS",
    "fs_variants",
    "with_mkfs_options",
)
load("//test/qemu:guest_limits.bzl", "guest_class")
load(
    "//test/qemu:refusals.bzl",
    "block_size_refusal",
    "cc_kernel_failure_refusal",
    "cpus_refusal",
    "device_refusal",
    "expect_hang_refusal",
    "expected_skips_args",
    "expected_skips_refusal",
    "fs_families_refusal",
    "fs_family_of",
    "fs_variants_refusal",
    "guest_helpers_refusal",
    "guest_limit_refusal",
    "guest_margin_kind_refusal",
    "guest_margin_label_refusal",
    "guest_margin_row_refusal",
    "host_sh_env_refusal",
    "host_sh_srcs_refusal",
    "initramfs_refusal",
    "kernel_refusal",
    "kernel_skips_refusal",
    "matrix_skips_refusal",
    "mem_refusal",
    "needs_refusal",
    "not_daily_names_refusal",
    "not_daily_reason_refusal",
    "power_cut_refusal",
    "qemu_cc_test_refusal",
    "qemu_test_matrix_refusal",
    "qemu_test_refusal",
    "qemu_test_targets",
    "refusal",
    "refusal_problem",
    "sanitized_refusal",
    "scripts_cpio_name",
    "scripts_cpio_refusal",
    "shard_refusal",
    "tags_by_fstype_refusal",
    "time_travel_refusal",
    "time_travel_request_log_refusal",
    "time_travel_schedule_refusal",
    "uml_boots_refusal",
    "uml_only_refusal",
    "uml_qemu_test_refusal",
    "uml_refusal",
    "uml_sanitizers_refusal",
    "uml_seed_refusal",
    "uml_shell_boots_refusal",
    "uml_time_travel_args",
    "virtio_devices",
    "wrappers_refusal",
)

_OK = {
    "boots": 1,
    "guest_binary": None,
    "guest_script": "t.sh",
    "disks": [],
    "kernel_failure": None,
    "mem": None,
    "name": "t",
    "power_cut": [],
    "ram_disks": False,
    "rootfs": None,
    "size": "small",
    "systemd_image": None,
    "timeout": None,
}

_TIER = (
    "size is required (the test tier); fix: set size to the test's tier: " +
    "small, medium, large or enormous; see docs/rules/style/test-tiers.md"
)
_ONE_LIMIT = (
    "timeout is not a test's to set; fix: delete the timeout attribute: " +
    "its class is the entry of the test's label in GUEST_LIMITS, " +
    "test/qemu/guest_limits.bzl; see test/qemu/README.md, \"Guest timeout\""
)
_NO_LIMIT = (
    "//test/qemu:t has no timeout class; fix: add the label to " +
    "GUEST_LIMITS in test/qemu/guest_limits.bzl as one line of six " +
    "fields, (class, runs, median s, max s, date, build), e.g. " +
    "\"//x:t\": (\"short\", 5, 3.0, 12.0, \"2026-12-20\", \"plain\"), " +
    "where max is the longest passing run over the builds, build is the " +
    "one that gave it (plain, asan, ubsan or coverage) and the class is " +
    "the smallest whose guest limit is twice the max, or, for a test " +
    "with no measurement yet, to UNMEASURED there and to " +
    "test/qemu/guest_limits_unmeasured.txt (class eternal; a growth of " +
    "that list needs a Grows: trailer); see test/qemu/README.md, " +
    "\"Guest timeout\""
)
_TWO_LIMITS = (
    "//test/qemu:t is in GUEST_LIMITS and in UNMEASURED; fix: delete it " +
    "from UNMEASURED and test/qemu/guest_limits_unmeasured.txt (a test " +
    "with a measured class has left the list); see test/qemu/README.md, " +
    "\"Guest timeout\""
)
_SEE_TT = (
    "; see test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: time_travel\""
)
_SEE_SEED = (
    "; see test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: uml_seed\""
)
_SEE_SCHEDULE = (
    "; see test/qemu/qemu_cc_test.bzl, " +
    "\"qemu_cc_test: time_travel_schedule\""
)
_SEE_REQUEST_LOG = (
    "; see test/qemu/qemu_cc_test.bzl, " +
    "\"qemu_cc_test: time_travel_request_log\""
)
_SEE_CC_BOOTS = (
    "; see test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: uml_boots\""
)
_SEE_BOOTS = "; see test/qemu/qemu_test.bzl, \"qemu_test: uml_boots\""
_SEE_SANITIZERS = (
    "; see test/qemu/qemu_test.bzl, \"qemu_test: uml_sanitizers\""
)
_RAM = {"ram_disks": True, "mem": 512}
_VDB = ("vdb", "ext4", "64")

def _qemu_test(**overrides):
    args = dict(_OK)
    args.update(overrides)
    return qemu_test_refusal(**args)

def _accepts_plain_call_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, _qemu_test())
    asserts.equals(env, None, _qemu_test(kernel_failure = "expected"))
    return unittest.end(env)

def _accepts_ram_disk_call_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, _qemu_test(disks = [_VDB], **_RAM))
    return unittest.end(env)

def _size_required_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, "qemu_test(t): " + _TIER, _qemu_test(size = None))
    return unittest.end(env)

def _timeout_refused_impl(ctx):
    env = unittest.begin(ctx)
    for timeout in ["short", "eternal"]:
        asserts.equals(
            env,
            "qemu_test(t): " + _ONE_LIMIT,
            _qemu_test(timeout = timeout),
        )
    return unittest.end(env)

def _guest_limit_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, guest_limit_refusal("//test/qemu:t", {"//test/qemu:t": ()}, []))
    asserts.equals(env, None, guest_limit_refusal("//test/qemu:t", {}, ["//test/qemu:t"]))
    asserts.equals(
        env,
        _NO_LIMIT,
        guest_limit_refusal("//test/qemu:t", {}, []),
    )
    asserts.equals(
        env,
        _TWO_LIMITS,
        guest_limit_refusal("//test/qemu:t", {"//test/qemu:t": ()}, ["//test/qemu:t"]),
    )
    return unittest.end(env)

def _guest_limit_lookup_impl(ctx):
    env = unittest.begin(ctx)
    limits = {"//p:a": ("long", 9, 4.0, 90.0, "2026-12-19", "plain")}
    unmeasured = ["//p:b"]
    asserts.equals(
        env,
        None,
        guest_limit_refusal("//p:a", limits, unmeasured),
    )
    asserts.equals(
        env,
        None,
        guest_limit_refusal("//p:b", limits, unmeasured),
    )

    # A test in neither gets the refusal, not "eternal" and not "short".
    asserts.equals(
        env,
        guest_limit_refusal("//p:c", {}, []),
        guest_limit_refusal("//p:c", limits, unmeasured),
    )
    asserts.equals(
        env,
        guest_limit_refusal("//p:a", {"//p:a": ()}, ["//p:a"]),
        guest_limit_refusal("//p:a", limits, ["//p:a"]),
    )
    asserts.equals(env, "long", guest_class("//p:a", limits))
    asserts.equals(env, "eternal", guest_class("//p:b", limits))
    return unittest.end(env)

def _kernel_failure_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test(t): kernel_failure must be None or \"expected\"; fix: " +
        "set kernel_failure = \"expected\", or drop it; see " +
        "test/qemu/qemu_test.bzl, \"qemu_test: kernel_failure\"",
        _qemu_test(kernel_failure = "yes"),
    )
    return unittest.end(env)

def _systemd_and_rootfs_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test(t): systemd_image and rootfs exclude each other; fix: " +
        "keep one of systemd_image and rootfs; see " +
        "test/qemu/qemu_test.bzl, \"qemu_test: systemd_image\"",
        _qemu_test(systemd_image = ":s", rootfs = ":r"),
    )
    return unittest.end(env)

def _boots_impl(ctx):
    env = unittest.begin(ctx)
    expected = (
        "qemu_test(t): boots is 1 or more, and excludes power_cut; fix: " +
        "set boots to 1 or more, and drop power_cut from a test of more " +
        "than one boot; see test/qemu/qemu_test.bzl, \"qemu_test: boots\""
    )
    asserts.equals(env, expected, _qemu_test(boots = 0))
    asserts.equals(env, expected, _qemu_test(boots = 2, power_cut = ["x"]))
    return unittest.end(env)

_ONE_PROGRAM = (
    "qemu_test(t): exactly one of guest_script and guest_binary; fix: give " +
    "guest_script (guest/<name>.sh) or guest_binary (a program in the " +
    "test's image), not both and not neither; see " +
    "test/qemu/qemu_test.bzl, \"qemu_test: guest_binary\""
)
_BINARY = (
    "qemu_test(t): guest_binary is a program in the test's image; fix: " +
    "set systemd_image or rootfs, and an absolute guest_binary path, or " +
    "use guest_script instead; see test/qemu/qemu_test.bzl, " +
    "\"qemu_test: guest_binary\""
)

def _guest_program_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, _ONE_PROGRAM, _qemu_test(guest_script = None))
    asserts.equals(
        env,
        _ONE_PROGRAM,
        _qemu_test(guest_binary = "/usr/local/bin/t", systemd_image = ":s"),
    )
    for image in ["systemd_image", "rootfs"]:
        asserts.equals(
            env,
            None,
            _qemu_test(
                guest_script = None,
                guest_binary = "/usr/local/bin/t",
                **{image: ":s"}
            ),
        )
        asserts.equals(
            env,
            _BINARY,
            _qemu_test(
                guest_script = None,
                guest_binary = "t",
                **{image: ":s"}
            ),
        )
    asserts.equals(
        env,
        _BINARY,
        _qemu_test(guest_script = None, guest_binary = "/usr/local/bin/t"),
    )
    return unittest.end(env)

def _ram_disks_exclusions_impl(ctx):
    env = unittest.begin(ctx)
    expected = (
        "qemu_test(t): ram_disks excludes power_cut, boots, rootfs and " +
        "systemd_image (the disks are in the guest's RAM); fix: drop " +
        "ram_disks, or drop power_cut, boots, rootfs and systemd_image " +
        "from the call; see test/qemu/qemu_test.bzl, \"qemu_test: ram_disks\""
    )
    for overrides in [
        {"power_cut": ["x"]},
        {"boots": 2},
        {"rootfs": ":r"},
        {"systemd_image": ":s"},
    ]:
        asserts.equals(env, expected, _qemu_test(**dict(_RAM, **overrides)))
    return unittest.end(env)

def _ram_disks_mkfs_options_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test(t): ram_disks disks carry no mkfs options; fix: drop " +
        "the mkfs options (the fourth entry) of each disk, or drop " +
        "ram_disks; see test/qemu/qemu_test.bzl, \"qemu_test: ram_disks\"",
        _qemu_test(disks = [("vdb", "ext4", "64", "-O x")], **_RAM),
    )
    return unittest.end(env)

def _ram_disks_needs_mem_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test(t): ram_disks needs an explicit mem (the guest holds " +
        "its disks); fix: set mem, sized from the MEM line in the guest's " +
        "serial log; see test/qemu/qemu_test.bzl, \"qemu_test: ram_disks\"",
        _qemu_test(ram_disks = True),
    )
    return unittest.end(env)

def _ram_disks_vda_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test(t): a ram_disks disk cannot be named vda " +
        "(the coverage disk's name); fix: rename the disk vdb or a later " +
        "letter; see test/qemu/qemu_test.bzl, \"qemu_test: ram_disks\"",
        _qemu_test(disks = [("vda", "ext4", "64")], **_RAM),
    )
    return unittest.end(env)

def _ram_disks_scsi_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test(t): a ram_disks disk cannot be a SCSI disk; fix: name " +
        "the disk vd<letter>, not sd<letter>; see " +
        "test/qemu/qemu_test.bzl, \"qemu_test: ram_disks\"",
        _qemu_test(disks = [("sda", "ext4", "64")], **_RAM),
    )
    return unittest.end(env)

def _disk_names_only_matter_for_ram_disks_impl(ctx):
    env = unittest.begin(ctx)
    disks = [("vda", "ext4", "64"), ("sda", "ext4", "64")]
    asserts.equals(env, None, _qemu_test(disks = disks))
    return unittest.end(env)

def _initramfs_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "plain_dcfs and checked_dcfs exclude each other; fix: drop " +
        "plain_dcfs or checked_dcfs from the call; see " +
        "test/qemu/qemu_test.bzl, \"qemu_test: plain_dcfs\"",
        initramfs_refusal(True, True),
    )
    asserts.equals(env, None, initramfs_refusal(True, False))
    asserts.equals(env, None, initramfs_refusal(False, True))
    asserts.equals(env, None, initramfs_refusal(False, False))
    for plain, checked in [(True, False), (False, True)]:
        asserts.equals(
            env,
            "no_dcfs excludes plain_dcfs and checked_dcfs; fix: drop " +
            "no_dcfs, or drop plain_dcfs and checked_dcfs; see " +
            "test/qemu/qemu_test.bzl, \"qemu_test: no_dcfs\"",
            initramfs_refusal(plain, checked, True),
        )
    asserts.equals(env, None, initramfs_refusal(False, False, True))
    return unittest.end(env)

def _mem_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "asan_mem (256) is smaller than mem (512); fix: raise asan_mem to " +
        "mem or more, or lower mem: the sanitizer build needs at least " +
        "what the plain build does; see " +
        "test/qemu/qemu_test.bzl, \"qemu_test: asan_mem\"",
        mem_refusal(512, 256),
    )
    asserts.equals(env, None, mem_refusal(512, 512))
    asserts.equals(env, None, mem_refusal(512, 1024))
    return unittest.end(env)

def _matrix_no_disks_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test_matrix(m): disks must have at least one entry " +
        "(the backing source disk, vdb, whose fstype is varied); fix: add " +
        "the backing source disk, vdb, as the first entry of disks; see " +
        "test/qemu/qemu_test.bzl, \"qemu_test_matrix: disks\"",
        qemu_test_matrix_refusal("m", [], "small", "medium", None),
    )
    return unittest.end(env)

def _matrix_tiers_impl(ctx):
    env = unittest.begin(ctx)
    expected = (
        "qemu_test_matrix(m): size and other_size are required; fix: set " +
        "size and other_size to tiers: small, medium, large or enormous; " +
        "see docs/rules/style/test-tiers.md"
    )
    disks = [_VDB]
    asserts.equals(
        env,
        None,
        qemu_test_matrix_refusal("m", disks, "small", "medium", None),
    )
    asserts.equals(
        env,
        expected,
        qemu_test_matrix_refusal("m", disks, None, "medium", None),
    )
    asserts.equals(
        env,
        expected,
        qemu_test_matrix_refusal("m", disks, "small", None, None),
    )
    asserts.equals(
        env,
        "qemu_test_matrix(m): " + _ONE_LIMIT,
        qemu_test_matrix_refusal("m", disks, "small", "medium", "short"),
    )
    return unittest.end(env)

def _cc_test_tier_impl(ctx):
    env = unittest.begin(ctx)
    expected = "qemu_cc_test(c): " + _TIER
    asserts.equals(env, None, qemu_cc_test_refusal("c", "small", None))
    asserts.equals(env, expected, qemu_cc_test_refusal("c", None, None))
    asserts.equals(
        env,
        "qemu_cc_test(c): " + _ONE_LIMIT,
        qemu_cc_test_refusal("c", "small", "short"),
    )
    return unittest.end(env)

def _expected_skips_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, expected_skips_refusal("qemu_test", "t", {}))
    asserts.equals(env, None, expected_skips_refusal("qemu_test", "t", {"a": "why"}))
    asserts.equals(
        env,
        "qemu_test(t): expected_skips[a] has no reason; fix: write the " +
        "reason the check may skip as the value of expected_skips[a]; see " +
        "test/qemu/qemu_test.bzl, \"qemu_test: expected_skips\"",
        expected_skips_refusal("qemu_test", "t", {"a": ""}),
    )
    asserts.equals(
        env,
        "qemu_test(t): a is in expected_skips and in expected_skips_asan; " +
        "fix: list a in expected_skips or in expected_skips_asan, not both; " +
        "see test/qemu/qemu_test.bzl, \"qemu_test: expected_skips_asan\"",
        expected_skips_refusal("qemu_test", "t", {"a": "r"}, {"a": "r"}),
    )
    asserts.equals(
        env,
        "qemu_test(t): expected_skips[b] has no reason; fix: write the " +
        "reason the check may skip as the value of expected_skips[b]; see " +
        "test/qemu/qemu_test.bzl, \"qemu_test: expected_skips\"",
        expected_skips_refusal("qemu_test", "t", {}, {"b": ""}),
    )
    for bad in ["a,b", "a b", " a", "a\n", ""]:
        asserts.equals(
            env,
            ("qemu_test(t): expected_skips name '%s' is empty or has a " +
             "comma or white space; fix: rename the entry to the check's " +
             "name, which is not empty and has no comma or white space; " +
             "see test/qemu/qemu_test.bzl, \"qemu_test: expected_skips\"") % bad,
            expected_skips_refusal("qemu_test", "t", {bad: "why"}),
        )
    asserts.equals(env, ["--expected-skips="], expected_skips_args({}))
    asserts.equals(
        env,
        ["--expected-skips=a,b"],
        expected_skips_args({"b": "x", "a": "y"}),
    )
    asserts.equals(
        env,
        ["--expected-skips=a,?b,c"],
        expected_skips_args({"c": "x", "b": "may pass: y", "a": "z"}),
    )
    asserts.equals(
        env,
        "qemu_test(t): expected_skips name '?a' starts with '?', the mark " +
        "of a may-pass name; fix: drop the '?' and start the reason with " +
        "\"may pass: \"; see test/qemu/qemu_test.bzl, " +
        "\"qemu_test: expected_skips\"",
        expected_skips_refusal("qemu_test", "t", {"?a": "why"}),
    )
    return unittest.end(env)

def _matrix_skips_impl(ctx):
    env = unittest.begin(ctx)
    fstypes = ["ext4", "xfs"]
    asserts.equals(env, None, matrix_skips_refusal("m", {"a": "r"}, {"xfs": {"b": "r"}}, fstypes))
    asserts.equals(
        env,
        "qemu_test_matrix(m): expected_skips_by_fstype key btrfs is not in " +
        "fstypes; fix: use a key that is in fstypes, or add btrfs to " +
        "fstypes; see test/qemu/qemu_test.bzl, " +
        "\"qemu_test_matrix: expected_skips_by_fstype\"",
        matrix_skips_refusal("m", {}, {"btrfs": {}}, fstypes),
    )
    asserts.equals(
        env,
        "qemu_test_matrix(m): a is in expected_skips and in " +
        "expected_skips_by_fstype[xfs]; fix: list a in expected_skips or " +
        "in expected_skips_by_fstype[xfs], not both; see " +
        "test/qemu/qemu_test.bzl, " +
        "\"qemu_test_matrix: expected_skips_by_fstype\"",
        matrix_skips_refusal("m", {"a": "r"}, {"xfs": {"a": "r"}}, fstypes),
    )
    return unittest.end(env)

def _kernel_skips_impl(ctx):
    env = unittest.begin(ctx)
    kernels = ["6_18", "6_12"]
    asserts.equals(env, None, kernel_skips_refusal("k", {"a": "r"}, {"6_12": {"b": "r"}}, kernels))
    asserts.equals(
        env,
        "kernel_facts_test(k): expected_skips_by_kernel key latest is not " +
        "in kernels; fix: use a key that is in kernels, or add latest to " +
        "kernels; see test/qemu/kernel_facts.bzl, " +
        "\"kernel_facts_test: expected_skips_by_kernel\"",
        kernel_skips_refusal("k", {}, {"latest": {}}, kernels),
    )
    asserts.equals(
        env,
        "kernel_facts_test(k): a is in expected_skips and in " +
        "expected_skips_by_kernel[6_12]; fix: list a in expected_skips or " +
        "in expected_skips_by_kernel[6_12], not both; see " +
        "test/qemu/kernel_facts.bzl, " +
        "\"kernel_facts_test: expected_skips_by_kernel\"",
        kernel_skips_refusal("k", {"a": "r"}, {"6_12": {"a": "r"}}, kernels),
    )
    return unittest.end(env)

_VDC = ("vdc", "ext4", "64")
_SDA = ("sda", "ext4", "64")

def _devices(**overrides):
    args = {
        "disks": [],
        "flight_check": None,
        "ram_disks": False,
        "rootfs": None,
        "systemd_image": None,
    }
    args.update(overrides)
    return virtio_devices(**args)

def _devices_impl(ctx):
    env = unittest.begin(ctx)

    # The coverage disk is on every target (coverage.bzl:coverage_args).
    asserts.equals(env, ["coverage disk"], _devices())
    asserts.equals(
        env,
        ["vda filler", "vdb", "coverage disk"],
        _devices(disks = [_VDB]),
    )
    asserts.equals(
        env,
        ["vda filler", "vdb", "vdc", "rootfs", "coverage disk"],
        _devices(disks = [_VDB, _VDC], rootfs = "//:r"),
    )
    asserts.equals(
        env,
        ["vda filler", "filler1", "vdc", "coverage disk"],
        _devices(disks = [_VDC]),
    )
    asserts.equals(
        env,
        [
            "virtio-scsi controller",
            "systemd image",
            "virtio console",
            "coverage disk",
        ],
        _devices(
            disks = [_SDA],
            systemd_image = "//:s",
            flight_check = "//:f",
        ),
    )
    asserts.equals(
        env,
        ["coverage disk"],
        _devices(disks = [_VDB], ram_disks = True),
    )
    return unittest.end(env)

def _device_limit_impl(ctx):
    env = unittest.begin(ctx)
    four = ["a", "b", "c", "coverage disk"]
    five = ["vda filler", "vdb", "vdc", "rootfs", "coverage disk"]
    asserts.equals(env, None, device_refusal("//t:x", four, {}))
    asserts.equals(env, None, device_refusal("//t:x", five, {"//t:x": 5}))
    asserts.equals(
        env,
        "//t:x needs 5 virtio-mmio devices and is listed at 6 in " +
        "test/qemu/device_limit.bzl; fix: lower the entry of //t:x in " +
        "test/qemu/device_limit.bzl to 5; see " +
        "docs/rules/design/design-virtio-device-limit.md",
        device_refusal("//t:x", five, {"//t:x": 6}),
    )
    asserts.equals(
        env,
        "//t:x needs 5 virtio-mmio devices (vda filler, vdb, vdc, rootfs, " +
        "coverage disk), more than the 4 a microvm guest has: the fifth " +
        "collides with the RTC (genirq: Flags mismatch irq 8); fix: move " +
        "disks behind the virtio-scsi controller, or list the target in " +
        "test/qemu/device_limit.bzl; see " +
        "docs/rules/design/design-virtio-device-limit.md",
        device_refusal("//t:x", five, {}),
    )
    asserts.equals(
        env,
        "//t:x needs 6 virtio-mmio devices, more than the 5 the known list " +
        "(test/qemu/device_limit.bzl) allows it: the list only shrinks; " +
        "fix: move disks behind the virtio-scsi controller until //t:x " +
        "needs 5 or fewer; see " +
        "docs/rules/design/design-virtio-device-limit.md",
        device_refusal("//t:x", five + ["more"], {"//t:x": 5}),
    )
    asserts.equals(
        env,
        "//t:x needs 4 virtio-mmio devices and is listed in " +
        "test/qemu/device_limit.bzl; fix: remove //t:x from the list in " +
        "test/qemu/device_limit.bzl; see " +
        "docs/rules/design/design-virtio-device-limit.md",
        device_refusal("//t:x", four, {"//t:x": 5}),
    )
    return unittest.end(env)

def _cpus_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, cpus_refusal("qemu_cc_test", "c", 1))
    asserts.equals(env, None, cpus_refusal("qemu_test", "q", 4))
    for bad in [0, -1]:
        asserts.equals(
            env,
            ("qemu_cc_test(c): cpus must be a positive integer, got %d; " +
             "fix: set cpus to 1 or more; see test/qemu/qemu_test.bzl, " +
             "\"qemu_test: cpus\"") % bad,
            cpus_refusal("qemu_cc_test", "c", bad),
        )
    asserts.equals(
        env,
        "qemu_test(q): cpus must be a positive integer, got 0; fix: set " +
        "cpus to 1 or more; see test/qemu/qemu_test.bzl, " +
        "\"qemu_test: cpus\"",
        cpus_refusal("qemu_test", "q", 0),
    )
    return unittest.end(env)

def _needs_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, needs_refusal("qemu_test", "q", [], 1))
    asserts.equals(env, None, needs_refusal("qemu_test", "q", ["smp"], 2))
    asserts.equals(
        env,
        "qemu_cc_test(c): unknown need \"gpu\", the allowed ones are " +
        "[\"smp\"]; fix: use one of the allowed needs, [\"smp\"], in needs; " +
        "see test/qemu/qemu_test.bzl, \"qemu_test: needs\"",
        needs_refusal("qemu_cc_test", "c", ["gpu"], 2),
    )
    asserts.equals(
        env,
        "qemu_test(q): needs = [\"smp\"] requires cpus >= 2, got 1; fix: " +
        "set cpus to 2 or more, or drop \"smp\" from needs; see " +
        "test/qemu/qemu_test.bzl, \"qemu_test: needs\"",
        needs_refusal("qemu_test", "q", ["smp"], 1),
    )
    return unittest.end(env)

def _uml_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        None,
        uml_refusal("c", 1, None, None, {}, None),
    )
    for what, args in [
        ("cpus > 1", (2, None, None, {}, None)),
        ("flight_check", (1, "//x:y", None, {}, None)),
        ("kill_on", (1, None, "WORD", {}, None)),
        ("env", (1, None, None, {"DCFS_FORCE_TCG": "1"}, None)),
        ("flight_recorder", (1, None, None, {}, "off")),
    ]:
        asserts.equals(
            env,
            ("qemu_cc_test(c): uml = True does not support %s yet; fix: " +
             "drop %s from the call, or set uml = False; see " +
             "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: uml\"") % (what, what),
            uml_refusal("c", *args),
        )
    return unittest.end(env)

def _time_travel_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, time_travel_refusal("c", True, True))
    asserts.equals(env, None, time_travel_refusal("c", True, False))
    asserts.equals(env, None, time_travel_refusal("c", False, False))
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel = True needs uml = True (the QEMU " +
        "guest has no time travel); fix: set uml = True, or drop " +
        "time_travel" + _SEE_TT,
        time_travel_refusal("c", False, True),
    )

    # qemu_test names itself in the message.
    asserts.equals(
        env,
        None,
        time_travel_refusal("q", True, True, "qemu_test"),
    )
    asserts.equals(
        env,
        "qemu_test(q): time_travel = True needs uml = True (the QEMU " +
        "guest has no time travel); fix: set uml = True, or drop " +
        "time_travel" + _SEE_TT,
        time_travel_refusal("q", False, True, "qemu_test"),
    )
    return unittest.end(env)

def _qemu_test_targets_impl(ctx):
    env = unittest.begin(ctx)

    # What qemu_test declares: the QEMU target `<name>` and, for uml = True,
    # `<name>_uml`; a time-travel test is UML's alone, and its UML guest gets
    # the runner's --time-travel.
    asserts.equals(
        env,
        {"qemu": True, "uml": False},
        qemu_test_targets(False, False),
    )
    asserts.equals(
        env,
        {"qemu": True, "uml": True},
        qemu_test_targets(True, False),
    )
    asserts.equals(
        env,
        {"qemu": False, "uml": True},
        qemu_test_targets(True, True),
    )
    asserts.equals(env, ["--time-travel"], uml_time_travel_args(True))
    asserts.equals(env, [], uml_time_travel_args(False))

    # time_travel = "ext": the runner gets the host program, --boots only
    # for more than one, and the seed (the default one unless told).
    asserts.equals(
        env,
        [
            "--time-travel=ext",
            "--time-travel-host",
            "$(rootpath //h)",
            "--seed",
            "dcf5",
        ],
        uml_time_travel_args("ext", 1, "$(rootpath //h)"),
    )
    asserts.equals(
        env,
        [
            "--time-travel=ext",
            "--time-travel-host",
            "H",
            "--boots",
            "2",
            "--seed",
            "dcf5",
        ],
        uml_time_travel_args("ext", 2, "H"),
    )
    asserts.equals(
        env,
        ["--time-travel=ext", "--time-travel-host", "H", "--seed", "1f"],
        uml_time_travel_args("ext", 1, "H", "1f"),
    )
    asserts.equals(
        env,
        [
            "--time-travel=ext",
            "--time-travel-host",
            "H",
            "--boots",
            "2",
            "--unseeded",
        ],
        uml_time_travel_args("ext", 2, "H", None),
    )

    # uml_seed: hexadecimal, 1 to 16 digits; None needs two boots to compare.
    asserts.equals(env, None, uml_seed_refusal("c", "ext", "dcf5", 1))
    asserts.equals(env, None, uml_seed_refusal("c", "ext", None, 2))
    asserts.equals(env, None, uml_seed_refusal("c", False, "dcf5", 1))
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_seed = None needs time_travel = \"ext\" (only " +
        "its guest has a seed to leave out); fix: set time_travel = " +
        "\"ext\", or drop uml_seed" + _SEE_SEED,
        uml_seed_refusal("c", True, None, 2),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_seed = None needs time_travel = \"ext\" (only " +
        "its guest has a seed to leave out); fix: set time_travel = " +
        "\"ext\", or drop uml_seed" + _SEE_SEED,
        uml_seed_refusal("c", False, None, 1),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_seed = None says the guest's boots differ, " +
        "which needs uml_boots = 2 or more; fix: set uml_boots = 2 or " +
        "more, or give uml_seed a value" + _SEE_SEED,
        uml_seed_refusal("c", "ext", None, 1),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_seed = \"xyz\" is not 1 to 16 lowercase " +
        "hexadecimal digits; fix: write uml_seed as 1 to 16 characters of " +
        "0-9 and a-f" + _SEE_SEED,
        uml_seed_refusal("c", "ext", "xyz", 1),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_seed = \"\" is not 1 to 16 lowercase " +
        "hexadecimal digits; fix: write uml_seed as 1 to 16 characters of " +
        "0-9 and a-f" + _SEE_SEED,
        uml_seed_refusal("c", "ext", "", 1),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_seed needs time_travel = \"ext\" (only its " +
        "guest is deterministic); fix: set time_travel = \"ext\", or drop " +
        "uml_seed" + _SEE_SEED,
        uml_seed_refusal("c", True, "1f", 1),
    )

    # time_travel_schedule: the completion order of an "ext" guest's disk
    # requests, passed to the runner as one argument.
    asserts.equals(
        env,
        [
            "--time-travel=ext",
            "--time-travel-host",
            "H",
            "--seed",
            "dcf5",
            "--schedule",
            "'order 1 before 0'",
        ],
        uml_time_travel_args("ext", 1, "H", "dcf5", "order 1 before 0"),
    )
    asserts.equals(env, None, time_travel_schedule_refusal("c", "ext", "order 1 before 0"))
    asserts.equals(env, None, time_travel_schedule_refusal("c", False, ""))
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel_schedule needs time_travel = \"ext\" " +
        "(only its guest's disk completions are scheduled); fix: set " +
        "time_travel = \"ext\", or drop time_travel_schedule" + _SEE_SCHEDULE,
        time_travel_schedule_refusal("c", True, "order 1 before 0"),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel_schedule needs time_travel = \"ext\" " +
        "(only its guest's disk completions are scheduled); fix: set " +
        "time_travel = \"ext\", or drop time_travel_schedule" + _SEE_SCHEDULE,
        time_travel_schedule_refusal("c", False, "order 1 before 0"),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel_schedule holds a quote, which the " +
        "runner's argument is quoted with; fix: remove the quote from " +
        "time_travel_schedule" + _SEE_SCHEDULE,
        time_travel_schedule_refusal("c", "ext", "order 1 before 0'"),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel_schedule = 3 is not a string; fix: " +
        "set time_travel_schedule to a string of rules" + _SEE_SCHEDULE,
        time_travel_schedule_refusal("c", "ext", 3),
    )
    for schedule in [
        "cut at 1 keep {}",
        "order 1 before 0; cut at 2 keep {disk 0 write 0}",
        "order 1 before 0\n  cut at 2 keep {} # a comment",
    ]:
        # The second boot checks what the cut left.
        asserts.equals(
            env,
            None,
            time_travel_schedule_refusal("c", "ext", schedule, boots = 2),
        )
        for boots in [1, 3]:
            asserts.equals(
                env,
                "qemu_cc_test(c): time_travel_schedule has a `cut` rule, " +
                "which needs uml_boots = 2: the second boot starts from the " +
                "images it leaves and checks them; fix: set uml_boots = 2, " +
                "or drop the `cut` rule" + _SEE_SCHEDULE,
                time_travel_schedule_refusal("c", "ext", schedule, boots = boots),
            )
        asserts.equals(
            env,
            "qemu_cc_test(c): time_travel_schedule has a `cut` rule, whose " +
            "boots are not compared, so uml_seed = None shows nothing; fix: " +
            "give uml_seed a value, or drop the `cut` rule" + _SEE_SCHEDULE,
            time_travel_schedule_refusal(
                "c",
                "ext",
                schedule,
                boots = 2,
                seed = None,
            ),
        )

    # A cut on a guest that is not time-travel=ext has no host to cut.
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel_schedule needs time_travel = \"ext\" " +
        "(only its guest's disk completions are scheduled); fix: set " +
        "time_travel = \"ext\", or drop time_travel_schedule" + _SEE_SCHEDULE,
        time_travel_schedule_refusal("c", True, "cut at 1 keep {}", boots = 2),
    )
    asserts.equals(
        env,
        None,
        time_travel_schedule_refusal("c", "ext", "order 1 before 0 # no cut"),
    )

    # time_travel_request_log: the host's TT-REQ lines, for "ext" only.
    asserts.equals(
        env,
        [
            "--time-travel=ext",
            "--time-travel-host",
            "H",
            "--seed",
            "dcf5",
            "--time-travel-request-log",
            "1",
        ],
        uml_time_travel_args("ext", 1, "H", "dcf5", "", True),
    )
    asserts.equals(env, None, time_travel_request_log_refusal("c", "ext", True))
    asserts.equals(env, None, time_travel_request_log_refusal("c", False, False))
    for time_travel in [False, True]:
        asserts.equals(
            env,
            "qemu_cc_test(c): time_travel_request_log needs time_travel = " +
            "\"ext\" (only its host serves the disk); fix: set " +
            "time_travel = \"ext\", or drop time_travel_request_log" +
            _SEE_REQUEST_LOG,
            time_travel_request_log_refusal("c", time_travel, True),
        )
    asserts.equals(
        env,
        "qemu_test(c): time_travel_request_log = 1 is not a bool; fix: " +
        "set time_travel_request_log to True or False" + _SEE_REQUEST_LOG,
        time_travel_request_log_refusal("c", "ext", 1, "qemu_test"),
    )
    return unittest.end(env)

def _time_travel_ext_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, time_travel_refusal("c", True, "ext"))
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel = \"ext\" needs uml = True (the QEMU " +
        "guest has no time travel); fix: set uml = True, or drop " +
        "time_travel" + _SEE_TT,
        time_travel_refusal("c", False, "ext"),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel = \"inf\" is not False, True or " +
        "\"ext\"; fix: set time_travel to False, True or \"ext\"" + _SEE_TT,
        time_travel_refusal("c", True, "inf"),
    )
    asserts.equals(env, None, uml_boots_refusal("c", "ext", 2))
    asserts.equals(env, None, uml_boots_refusal("c", True, 1))
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_boots = 2 needs time_travel = \"ext\" (only " +
        "its boots can be compared); fix: set time_travel = \"ext\", or " +
        "uml_boots = 1" + _SEE_CC_BOOTS,
        uml_boots_refusal("c", True, 2),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_boots = 0 is not a count; fix: set " +
        "uml_boots to a whole number of 1 or more" + _SEE_CC_BOOTS,
        uml_boots_refusal("c", "ext", 0),
    )
    return unittest.end(env)

def _uml_shell_boots_impl(ctx):
    env = unittest.begin(ctx)

    # One boot compares nothing; several compare the request log's lines.
    asserts.equals(env, None, uml_shell_boots_refusal("s", 1, False))
    asserts.equals(env, None, uml_shell_boots_refusal("s", 2, True))
    asserts.equals(
        env,
        "qemu_test(s): uml_boots = 2 has nothing to compare, because a " +
        "shell test prints no TT-LOG lines; fix: set " +
        "time_travel_request_log = True, whose TT-REQ lines the boots are " +
        "compared on" + _SEE_BOOTS,
        uml_shell_boots_refusal("s", 2, False),
    )
    return unittest.end(env)

def _uml_sanitizers_impl(ctx):
    env = unittest.begin(ctx)

    # A UML target may run in the sanitizer builds when the test says so.
    asserts.equals(env, None, uml_sanitizers_refusal("q", True, True))
    asserts.equals(env, None, uml_sanitizers_refusal("q", True, False))
    asserts.equals(env, None, uml_sanitizers_refusal("q", False, False))
    asserts.equals(
        env,
        "qemu_test(q): uml_sanitizers = True needs uml = True (it says " +
        "the UML target runs in the sanitizer builds); fix: set uml = " +
        "True, or drop uml_sanitizers" + _SEE_SANITIZERS,
        uml_sanitizers_refusal("q", False, True),
    )
    return unittest.end(env)

def _shard_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, shard_refusal("c", None, False))
    asserts.equals(env, None, shard_refusal("c", 3, False))
    asserts.equals(env, None, shard_refusal("c", None, True))
    for bad in [0, 1, -1, "2", 1.5, True]:
        asserts.equals(
            env,
            ("qemu_cc_test(c): shard_count must be an integer of 2 or more, " +
             "or None, got %s; fix: set shard_count to an integer of 2 or " +
             "more, or to None; see test/qemu/qemu_cc_test.bzl, " +
             "\"qemu_cc_test: shard_count\"") %
            repr(bad),
            shard_refusal("c", bad, False),
        )
    asserts.equals(
        env,
        "qemu_cc_test(c): shard_count does not work with uml = True (the " +
        "UML runner runs the whole test in every shard); fix: drop " +
        "shard_count, or set uml = False; see test/qemu/qemu_cc_test.bzl, " +
        "\"qemu_cc_test: shard_count\"",
        shard_refusal("c", 2, True),
    )
    return unittest.end(env)

def _host_sh_env_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, host_sh_env_refusal("c", {}))
    asserts.equals(env, None, host_sh_env_refusal("c", {
        "A": "plain",
        "B": "$(rootpath //x:y) $(location //x:y) $(execpaths //x:z)",
    }))
    for bad, word in [
        ("$(CC)", "$(CC)"),
        ("a$$b", "$$"),
        ("$(COMPILATION_MODE)", "$(COMPILATION_MODE)"),
        ("$(rootpath //x:y)$(BINDIR)", "$(BINDIR)"),
    ]:
        asserts.equals(
            env,
            "host_sh_test(c): env V holds %s, which sh_test would " % word +
            "expand as a make variable or an escape and this rule does not; " +
            "fix: write only $(location), $(rootpath), $(execpath) or " +
            "their plurals in env V; see test/qemu/host_sh.bzl, " +
            "\"host_sh_test: env\"",
            host_sh_env_refusal("c", {"V": bad}),
        )
    return unittest.end(env)

def _power_cut_impl(ctx):
    env = unittest.begin(ctx)
    refused = (
        "qemu_cc_test(c): power_cut excludes kill_on and uml; fix: drop " +
        "power_cut, or drop kill_on and uml (a time-travel test cuts by a " +
        "time_travel_schedule); see test/qemu/qemu_cc_test.bzl, " +
        "\"qemu_cc_test: power_cut\""
    )
    asserts.equals(env, None, power_cut_refusal("c", ["A"], None, False))
    asserts.equals(env, None, power_cut_refusal("c", [], "WORD", True))
    asserts.equals(env, refused, power_cut_refusal("c", ["A"], "WORD", False))
    asserts.equals(env, refused, power_cut_refusal("c", ["A"], None, True))
    return unittest.end(env)

def _cc_kernel_failure_impl(ctx):
    env = unittest.begin(ctx)
    see = "; see test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: kernel_failure\""
    asserts.equals(env, None, cc_kernel_failure_refusal("c", None, True))
    asserts.equals(env, None, cc_kernel_failure_refusal("c", "expected", False))
    asserts.equals(
        env,
        "qemu_cc_test(c): kernel_failure must be None or \"expected\"; fix: " +
        "set kernel_failure = \"expected\", or drop it" + see,
        cc_kernel_failure_refusal("c", "maybe", False),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): kernel_failure excludes uml; fix: drop " +
        "kernel_failure or uml" + see,
        cc_kernel_failure_refusal("c", "expected", True),
    )
    return unittest.end(env)

def _expect_hang_impl(ctx):
    env = unittest.begin(ctx)
    refused = (
        "qemu_cc_test(c): expect_hang needs a normal boot (no " +
        "kill_on) and env TIMEOUT over 20 s: a boot without the " +
        "dump of its tasks cannot pass; fix: drop kill_on, and " +
        "set env TIMEOUT to a number of seconds over 20; see " +
        "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: expect_hang\""
    )
    asserts.equals(env, None, expect_hang_refusal("c", None, {"TIMEOUT": "21"}))
    asserts.equals(env, None, expect_hang_refusal("c", None, {"TIMEOUT": "120"}))
    asserts.equals(env, refused, expect_hang_refusal("c", None, {"TIMEOUT": "20"}))
    asserts.equals(env, refused, expect_hang_refusal("c", None, {"TIMEOUT": "2.5"}))
    asserts.equals(env, refused, expect_hang_refusal("c", None, {"TIMEOUT": "abc"}))
    asserts.equals(env, refused, expect_hang_refusal("c", None, {}))
    asserts.equals(env, refused, expect_hang_refusal("c", "marker", {"TIMEOUT": "21"}))
    return unittest.end(env)

def _kernel_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, kernel_refusal("c", "//test/env:kernel", False))
    asserts.equals(env, None, kernel_refusal("c", "//test/env:kernel", True))
    asserts.equals(env, None, kernel_refusal("c", "//test/env:kernel_no_nfs", False))
    asserts.equals(
        env,
        "qemu_cc_test(c): kernel = //test/env:kernel_no_nfs does not work " +
        "with uml = True (the UML target runs on the UML kernel, not on " +
        "that one); fix: drop kernel to use the default " +
        "(//test/env:kernel), or set uml = False; see " +
        "test/qemu/qemu_cc_test.bzl, \"qemu_cc_test: kernel\"",
        kernel_refusal("c", "//test/env:kernel_no_nfs", True),
    )
    return unittest.end(env)

def _uml_qemu_test_impl(ctx):
    env = unittest.begin(ctx)
    disks = [("vda", "ext4", "1G")]
    ok = ("q", 1, [], None, [], 1, False, None, "", disks)
    asserts.equals(env, None, uml_qemu_test_refusal(*ok))
    for what, index, value in [
        ("cpus > 1", 1, 2),
        ("needs", 2, ["smp"]),
        ("kernel_failure", 3, "expected"),
        ("power_cut", 4, ["a"]),
        ("boots > 1", 5, 2),
        ("ram_disks", 6, True),
        ("systemd_image", 7, "//x:image"),
        ("a cmdline with a quote", 8, "a='b c'"),
        ("SCSI disks", 9, [("sda", "ext4", "1G")]),
    ]:
        args = list(ok)
        args[index] = value
        asserts.equals(
            env,
            ("qemu_test(q): uml = True does not support %s; fix: drop %s " +
             "from the call, or set uml = False; see " +
             "test/qemu/qemu_test.bzl, \"qemu_test: uml\"") % (what, what),
            uml_qemu_test_refusal(*args),
        )
    return unittest.end(env)

def _block_size_impl(ctx):
    env = unittest.begin(ctx)
    btrfs = [("vda", "btrfs", "1G"), ("vdb", "btrfs", "1G")]
    asserts.equals(env, None, block_size_refusal("m", "t", None, [_VDB], True, True))
    asserts.equals(env, None, block_size_refusal("m", "t", 4096, btrfs, False, False))
    for what, disks, uml, ram_disks in [
        ("uml = True", btrfs, True, False),
        ("ram_disks", btrfs, False, True),
        ("a disk that is not btrfs", btrfs + [_VDB], False, False),
        ("a disk that is not btrfs", [("vdb", "xfs", "1G")], False, False),
    ]:
        asserts.equals(
            env,
            ("m(t): block_size does not work with %s; fix: drop " +
             "block_size, or drop %s; see test/qemu/qemu_test.bzl, " +
             "\"qemu_test: block_size\"") % (what, what),
            block_size_refusal("m", "t", 4096, disks, uml, ram_disks),
        )
    return unittest.end(env)

def _scripts_cpio_names_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, "scripts_cancel", scripts_cpio_name("cancel.sh", False, False))
    asserts.equals(env, "scripts__none__systemd", scripts_cpio_name("", False, True))
    asserts.equals(env, "scripts_idle__ram", scripts_cpio_name("idle.sh", True, False))
    systemd_of_power = scripts_cpio_name("power.sh", False, True)
    plain_of_systemd_power = scripts_cpio_name("power_systemd.sh", False, False)
    asserts.equals(env, "scripts_power__systemd", systemd_of_power)
    asserts.equals(env, "scripts_power_systemd", plain_of_systemd_power)
    asserts.false(env, systemd_of_power == plain_of_systemd_power)
    return unittest.end(env)

def _scripts_cpio_refusals_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, scripts_cpio_refusal("cancel.sh", None, "a"))
    asserts.equals(env, None, scripts_cpio_refusal("cancel.sh", "a", "a"))
    asserts.equals(
        env,
        "the archive of cancel.sh is declared with another command: a != b; " +
        "fix: give this test the declared command: its archive name is set " +
        "by script, ram_disks and systemd (scripts_cpio_name); see " +
        "test/qemu/refusals.bzl, \"scripts_cpio_refusal: existing_cmd\"",
        scripts_cpio_refusal("cancel.sh", "a", "b"),
    )
    asserts.equals(
        env,
        "guest_script a__b.sh: a guest script's name ends .sh and holds " +
        "no __; fix: rename the script so it ends .sh and holds no __; " +
        "see test/qemu/refusals.bzl, \"scripts_cpio_refusal: script\"",
        scripts_cpio_refusal("a__b.sh", None, "a"),
    )
    return unittest.end(env)

def _guest_helpers_refusal_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, guest_helpers_refusal({"a.sh": ["x"]}, ["x"], ["x"]))
    asserts.equals(
        env,
        "x is a rare helper no script's guest holds: it is never installed; " +
        "fix: add it to a script's entry of GUEST_HELPERS_OF_SCRIPT, or " +
        "delete it from RARE_GUEST_HELPERS; see test/qemu/guest_helpers.bzl",
        guest_helpers_refusal({"a.sh": []}, ["x"], ["x"]),
    )
    asserts.equals(
        env,
        "x is in RARE_GUEST_HELPERS and not in GUEST_BIN; fix: stage it in " +
        "GUEST_BIN in test/qemu/BUILD.bazel; see test/qemu/guest_helpers.bzl",
        guest_helpers_refusal({"a.sh": ["x"]}, ["x"], []),
    )
    asserts.equals(
        env,
        "a.sh: y is not in RARE_GUEST_HELPERS; fix: add it to " +
        "RARE_GUEST_HELPERS; see test/qemu/guest_helpers.bzl",
        guest_helpers_refusal({"a.sh": ["x", "y"]}, ["x"], ["x"]),
    )
    return unittest.end(env)

def _refusal_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "w; fix: f; see docs/rules/style/test-tiers.md",
        refusal("w", "f", "docs/rules/style/test-tiers.md"),
    )
    asserts.equals(env, None, refusal_problem("w", "f", "a/b.md#x"))
    asserts.equals(env, None, refusal_problem("w", "f", "a/b.bzl, \"m: a\""))
    asserts.equals(
        env,
        "w; fix: f; see a/b.bzl, \"m: a\"",
        refusal("w", "f", "a/b.bzl, \"m: a\""),
    )

    # refusal() fails with refusal_problem's text.
    fix = (
        "; fix: give what, fix and a rule path such as " +
        "docs/rules/style/test-tiers.md; see test/qemu/refusals.bzl, " +
        "\"refusal: rule\""
    )
    for argument, args in [
        ("what", (None, "f", "a.md")),
        ("what", ("", "f", "a.md")),
        ("what", (" ", "f", "a.md")),
        ("fix", ("w", 3, "a.md")),
        ("fix", ("w", "", "a.md")),
        ("rule", ("w", "f", ["a.md"])),
        ("rule", ("w", "f", "")),
    ]:
        asserts.equals(
            env,
            "refusal(): %s is not a non-empty string" % argument + fix,
            refusal_problem(*args),
        )
    for rule in ["a.txt", "/a/b.md", "../a.md", "a/../b.md", "a md"]:
        asserts.equals(
            env,
            "refusal(): rule %s does not start with a relative .md or " % rule +
            ".bzl path" + fix,
            refusal_problem("w", "f", rule),
        )
    return unittest.end(env)

def _direct_fails_impl(ctx):
    env = unittest.begin(ctx)

    # The refusals that were literals in the macros' fail() calls.
    ok = ("q", True, False, False, False, "enormous")
    asserts.equals(env, None, sanitized_refusal(*ok))
    asserts.equals(
        env,
        None,
        sanitized_refusal("q", False, True, True, True, "small"),
    )
    for args in [
        (True, False, False, "small"),
        (True, True, False, "enormous"),
        (True, False, True, "enormous"),
    ]:
        asserts.equals(
            env,
            "qemu_test(q): sanitized needs enormous :initramfs; fix: set " +
            "size = \"enormous\" and drop uml, no_dcfs and checked_dcfs, " +
            "or drop sanitized; see " +
            "test/qemu/qemu_test.bzl, \"qemu_test: sanitized\"",
            sanitized_refusal(
                "q",
                args[0],
                args[1],
                args[2],
                False,
                args[3],
            ),
        )
    asserts.equals(
        env,
        "qemu_test(q): sanitized needs enormous :initramfs; fix: set " +
        "size = \"enormous\" and drop uml, no_dcfs and checked_dcfs, " +
        "or drop sanitized; see " +
        "test/qemu/qemu_test.bzl, \"qemu_test: sanitized\"",
        sanitized_refusal("q", True, False, False, True, "enormous"),
    )
    asserts.equals(env, None, uml_only_refusal("q", False, False))
    asserts.equals(env, None, uml_only_refusal("q", True, True))
    asserts.equals(
        env,
        "qemu_test(q): uml_only = True needs uml = True; fix: set uml = " +
        "True, or drop uml_only; see test/qemu/qemu_test.bzl, " +
        "\"qemu_test: uml_only\"",
        uml_only_refusal("q", True, False),
    )
    asserts.equals(env, None, tags_by_fstype_refusal("m", {"xfs": []}, ["xfs"]))
    asserts.equals(
        env,
        "m: tags_by_fstype key btrfs is not in fstypes; fix: use a key " +
        "that is in fstypes, or add btrfs to fstypes; see " +
        "test/qemu/qemu_test.bzl, \"qemu_test_matrix: tags_by_fstype\"",
        tags_by_fstype_refusal("m", {"btrfs": []}, ["xfs"]),
    )
    asserts.equals(env, None, host_sh_srcs_refusal("h", ["a.sh"]))
    for srcs in [[], ["a.sh", "b.sh"]]:
        asserts.equals(
            env,
            "host_sh_test h: one script in srcs; fix: list exactly one " +
            "script in srcs; see test/qemu/host_sh.bzl, " +
            "\"host_sh_test: srcs\"",
            host_sh_srcs_refusal("h", srcs),
        )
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
    asserts.equals(env, None, guest_margin_label_refusal(":a"))
    asserts.equals(
        env,
        "//x:a is not in this package; fix: name the archive by a label " +
        "of this package, such as :name; see test/qemu/README.md, " +
        "\"Guest image margin\"",
        guest_margin_label_refusal("//x:a"),
    )
    asserts.equals(env, None, guest_margin_row_refusal("g", "1", "2", "i", "m"))
    see = "; see test/qemu/README.md, \"Guest image margin\""
    asserts.equals(
        env,
        "g: no --mem for the default build in its arguments; fix: give " +
        "the guest's args a --mem for the default build" + see,
        guest_margin_row_refusal("g", "", "2", "i", "m"),
    )
    asserts.equals(
        env,
        "g: no image archive in its arguments; fix: give the guest's " +
        "args the image archive" + see,
        guest_margin_row_refusal("g", "1", "2", None, "m"),
    )
    asserts.equals(
        env,
        "g: no modules archive in its arguments; fix: give the guest's " +
        "args the modules archive" + see,
        guest_margin_row_refusal("g", "1", "2", "i", None),
    )
    asserts.equals(
        env,
        "g: no --cpus in its arguments; fix: give the guest's args a " +
        "--cpus" + see,
        guest_margin_row_refusal("g", "1", None, "i", "m"),
    )
    asserts.equals(
        env,
        "g: an e2e guest of kind k, which guest_margin_test does not know " +
        "how to read the archives and memory of; fix: give it a kind it " +
        "reads (_host_sh_test or _tla_trace_test), or teach " +
        "guest_margin_test to read the new kind" + see,
        guest_margin_kind_refusal("g", "k"),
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

# unittest.make calls rule(), which only works at the top of a .bzl.
_scripts_cpio_names_test = unittest.make(_scripts_cpio_names_impl)
_scripts_cpio_refusals_test = unittest.make(_scripts_cpio_refusals_impl)
_guest_helpers_refusal_test = unittest.make(_guest_helpers_refusal_impl)
_accepts_plain_call_test = unittest.make(_accepts_plain_call_impl)
_accepts_ram_disk_call_test = unittest.make(_accepts_ram_disk_call_impl)
_size_required_test = unittest.make(_size_required_impl)
_timeout_refused_test = unittest.make(_timeout_refused_impl)
_guest_limit_test = unittest.make(_guest_limit_impl)
_guest_limit_lookup_test = unittest.make(_guest_limit_lookup_impl)
_kernel_failure_test = unittest.make(_kernel_failure_impl)
_systemd_and_rootfs_test = unittest.make(_systemd_and_rootfs_impl)
_boots_test = unittest.make(_boots_impl)
_guest_program_test = unittest.make(_guest_program_impl)
_ram_disks_exclusions_test = unittest.make(_ram_disks_exclusions_impl)
_ram_disks_mkfs_options_test = unittest.make(_ram_disks_mkfs_options_impl)
_ram_disks_needs_mem_test = unittest.make(_ram_disks_needs_mem_impl)
_ram_disks_vda_test = unittest.make(_ram_disks_vda_impl)
_kernel_skips_test = unittest.make(_kernel_skips_impl)
_ram_disks_scsi_test = unittest.make(_ram_disks_scsi_impl)
_disk_names_test = unittest.make(_disk_names_only_matter_for_ram_disks_impl)
_initramfs_test = unittest.make(_initramfs_impl)
_mem_test = unittest.make(_mem_impl)
_matrix_no_disks_test = unittest.make(_matrix_no_disks_impl)
_matrix_tiers_test = unittest.make(_matrix_tiers_impl)
_cc_test_tier_test = unittest.make(_cc_test_tier_impl)
_expected_skips_test = unittest.make(_expected_skips_impl)
_matrix_skips_test = unittest.make(_matrix_skips_impl)
_cpus_test = unittest.make(_cpus_impl)
_needs_test = unittest.make(_needs_impl)
_uml_test = unittest.make(_uml_impl)
_time_travel_test = unittest.make(_time_travel_impl)
_time_travel_ext_test = unittest.make(_time_travel_ext_impl)
_shard_test = unittest.make(_shard_impl)
_host_sh_env_test = unittest.make(_host_sh_env_impl)
_kernel_test = unittest.make(_kernel_impl)
_cc_kernel_failure_test = unittest.make(_cc_kernel_failure_impl)
_expect_hang_test = unittest.make(_expect_hang_impl)
_power_cut_test = unittest.make(_power_cut_impl)
_qemu_test_targets_test = unittest.make(_qemu_test_targets_impl)
_uml_shell_boots_test = unittest.make(_uml_shell_boots_impl)
_uml_sanitizers_test = unittest.make(_uml_sanitizers_impl)
_uml_qemu_test_test = unittest.make(_uml_qemu_test_impl)
_devices_test = unittest.make(_devices_impl)
_device_limit_test = unittest.make(_device_limit_impl)
_block_size_test = unittest.make(_block_size_impl)
_direct_fails_test = unittest.make(_direct_fails_impl)
_refusal_test = unittest.make(_refusal_impl)
_fs_families_test = unittest.make(_fs_families_impl)
_fs_variants_test = unittest.make(_fs_variants_impl)

def _wrappers_impl(ctx):
    env = unittest.begin(ctx)
    for wrappers in ["suite", "scenario", "off"]:
        asserts.equals(env, None, wrappers_refusal("w", wrappers))
    asserts.equals(
        env,
        "w: wrappers is suite, scenario or off: all; fix: set wrappers to " +
        "\"suite\", \"scenario\" or \"off\"; see " +
        "test/qemu/wrapper_calls.bzl, " +
        "\"wrapped_qemu_cc_test: wrappers\"",
        wrappers_refusal("w", "all"),
    )
    return unittest.end(env)

_wrappers_test = unittest.make(_wrappers_impl)

_TESTS = {
    "accepts_plain_call": _accepts_plain_call_test,
    "scripts_cpio_names": _scripts_cpio_names_test,
    "guest_helpers_refusal": _guest_helpers_refusal_test,
    "scripts_cpio_refusals": _scripts_cpio_refusals_test,
    "accepts_ram_disk_call": _accepts_ram_disk_call_test,
    "size_required": _size_required_test,
    "timeout_refused": _timeout_refused_test,
    "guest_limit": _guest_limit_test,
    "guest_limit_lookup": _guest_limit_lookup_test,
    "kernel_failure": _kernel_failure_test,
    "systemd_and_rootfs": _systemd_and_rootfs_test,
    "boots": _boots_test,
    "guest_program": _guest_program_test,
    "ram_disks_exclusions": _ram_disks_exclusions_test,
    "ram_disks_mkfs_options": _ram_disks_mkfs_options_test,
    "ram_disks_needs_mem": _ram_disks_needs_mem_test,
    "ram_disks_vda": _ram_disks_vda_test,
    "ram_disks_scsi": _ram_disks_scsi_test,
    "disk_names": _disk_names_test,
    "initramfs": _initramfs_test,
    "mem": _mem_test,
    "matrix_no_disks": _matrix_no_disks_test,
    "matrix_tiers": _matrix_tiers_test,
    "cc_test_tier": _cc_test_tier_test,
    "expected_skips": _expected_skips_test,
    "matrix_skips": _matrix_skips_test,
    "kernel_skips": _kernel_skips_test,
    "cpus": _cpus_test,
    "needs": _needs_test,
    "uml": _uml_test,
    "shard": _shard_test,
    "host_sh_env": _host_sh_env_test,
    "kernel": _kernel_test,
    "cc_kernel_failure": _cc_kernel_failure_test,
    "expect_hang": _expect_hang_test,
    "power_cut": _power_cut_test,
    "time_travel": _time_travel_test,
    "time_travel_ext": _time_travel_ext_test,
    "qemu_test_targets": _qemu_test_targets_test,
    "uml_shell_boots": _uml_shell_boots_test,
    "uml_sanitizers": _uml_sanitizers_test,
    "uml_qemu_test": _uml_qemu_test_test,
    "block_size": _block_size_test,
    "devices": _devices_test,
    "device_limit": _device_limit_test,
    "direct_fails": _direct_fails_test,
    "refusal": _refusal_test,
    "fs_families": _fs_families_test,
    "fs_variants": _fs_variants_test,
    "wrappers": _wrappers_test,
}

def refusals_test_suite(name):
    """Declares one small test per refusal and a test_suite `name` of them."""
    names = []
    for test, test_rule in _TESTS.items():
        test_name = name + "_" + test
        test_rule(name = test_name, size = "small")
        names.append(test_name)
    native.test_suite(name = name, tests = names)
