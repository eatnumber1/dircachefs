# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Pins every refusal of qemu_test, qemu_test_matrix and qemu_cc_test.

One skylib unit test per refusal, each asserting the exact message
(test/qemu/refusals.bzl); the macros pass that message to fail().
"""

load("@bazel_skylib//lib:unittest.bzl", "asserts", "unittest")
load(
    "//test/qemu:refusals.bzl",
    "block_size_refusal",
    "cpus_refusal",
    "device_refusal",
    "expected_skips_args",
    "expect_hang_refusal",
    "expected_skips_refusal",
    "host_sh_env_refusal",
    "initramfs_refusal",
    "matrix_skips_refusal",
    "kernel_refusal",
    "mem_refusal",
    "needs_refusal",
    "qemu_cc_test_refusal",
    "qemu_test_matrix_refusal",
    "qemu_test_refusal",
    "qemu_test_targets",
    "scripts_cpio_name",
    "scripts_cpio_refusal",
    "shard_refusal",
    "time_travel_refusal",
    "time_travel_request_log_refusal",
    "time_travel_schedule_refusal",
    "uml_boots_refusal",
    "uml_seed_refusal",
    "uml_shell_boots_refusal",
    "uml_sanitizers_refusal",
    "uml_qemu_test_refusal",
    "uml_refusal",
    "uml_time_travel_args",
    "virtio_devices",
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

_TIER = "size is required (the test tier; see test/qemu/README.md)"
_ONE_LIMIT = (
    "timeout is not a test's to set: every guest test has the one limit, " +
    "\"eternal\" (test/qemu/README.md, \"Guest timeout\")"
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

def _kernel_failure_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test(t): kernel_failure must be None or \"expected\"",
        _qemu_test(kernel_failure = "yes"),
    )
    return unittest.end(env)

def _systemd_and_rootfs_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test(t): systemd_image and rootfs exclude each other",
        _qemu_test(systemd_image = ":s", rootfs = ":r"),
    )
    return unittest.end(env)

def _boots_impl(ctx):
    env = unittest.begin(ctx)
    expected = "qemu_test(t): boots is 1 or more, and excludes power_cut"
    asserts.equals(env, expected, _qemu_test(boots = 0))
    asserts.equals(env, expected, _qemu_test(boots = 2, power_cut = ["x"]))
    return unittest.end(env)

_ONE_PROGRAM = "qemu_test(t): exactly one of guest_script and guest_binary"
_BINARY = (
    "qemu_test(t): guest_binary is a program in the systemd image: it " +
    "needs systemd_image and an absolute path"
)

def _guest_program_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, _ONE_PROGRAM, _qemu_test(guest_script = None))
    asserts.equals(
        env,
        _ONE_PROGRAM,
        _qemu_test(guest_binary = "/usr/local/bin/t", systemd_image = ":s"),
    )
    asserts.equals(
        env,
        None,
        _qemu_test(
            guest_script = None,
            guest_binary = "/usr/local/bin/t",
            systemd_image = ":s",
        ),
    )
    asserts.equals(
        env,
        _BINARY,
        _qemu_test(guest_script = None, guest_binary = "/usr/local/bin/t"),
    )
    asserts.equals(
        env,
        _BINARY,
        _qemu_test(guest_script = None, guest_binary = "t", systemd_image = ":s"),
    )
    return unittest.end(env)

def _ram_disks_exclusions_impl(ctx):
    env = unittest.begin(ctx)
    expected = (
        "qemu_test(t): ram_disks excludes power_cut, boots, rootfs and " +
        "systemd_image (the disks are in the guest's RAM)"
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
        "qemu_test(t): ram_disks disks carry no mkfs options",
        _qemu_test(disks = [("vdb", "ext4", "64", "-O x")], **_RAM),
    )
    return unittest.end(env)

def _ram_disks_needs_mem_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test(t): ram_disks needs an explicit mem (the guest holds " +
        "its disks; size it from the MEM line, README.md \"Guest memory\")",
        _qemu_test(ram_disks = True),
    )
    return unittest.end(env)

def _ram_disks_vda_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test(t): a ram_disks disk cannot be named vda " +
        "(the coverage disk's name)",
        _qemu_test(disks = [("vda", "ext4", "64")], **_RAM),
    )
    return unittest.end(env)

def _ram_disks_scsi_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "qemu_test(t): a ram_disks disk cannot be a SCSI disk",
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
        "plain_dcfs and checked_dcfs exclude each other",
        initramfs_refusal(True, True),
    )
    asserts.equals(env, None, initramfs_refusal(True, False))
    asserts.equals(env, None, initramfs_refusal(False, True))
    asserts.equals(env, None, initramfs_refusal(False, False))
    for plain, checked in [(True, False), (False, True)]:
        asserts.equals(
            env,
            "no_dcfs excludes plain_dcfs and checked_dcfs",
            initramfs_refusal(plain, checked, True),
        )
    asserts.equals(env, None, initramfs_refusal(False, False, True))
    return unittest.end(env)

def _mem_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        "asan_mem (256) is smaller than mem (512)",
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
        "(the backing source disk, vdb, whose fstype is varied)",
        qemu_test_matrix_refusal("m", [], "small", "medium", None),
    )
    return unittest.end(env)

def _matrix_tiers_impl(ctx):
    env = unittest.begin(ctx)
    expected = "qemu_test_matrix(m): size and other_size are required"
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
        "qemu_test(t): expected_skips[a] has no reason",
        expected_skips_refusal("qemu_test", "t", {"a": ""}),
    )
    asserts.equals(
        env,
        "qemu_test(t): a is in expected_skips and in expected_skips_asan",
        expected_skips_refusal("qemu_test", "t", {"a": "r"}, {"a": "r"}),
    )
    asserts.equals(
        env,
        "qemu_test(t): expected_skips[b] has no reason",
        expected_skips_refusal("qemu_test", "t", {}, {"b": ""}),
    )
    for bad in ["a,b", "a b", " a", "a\n", ""]:
        asserts.equals(
            env,
            ("qemu_test(t): expected_skips name '%s' is empty or has a " +
             "comma or white space") % bad,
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
        "of a may-pass name",
        expected_skips_refusal("qemu_test", "t", {"?a": "why"}),
    )
    return unittest.end(env)

def _matrix_skips_impl(ctx):
    env = unittest.begin(ctx)
    fstypes = ["ext4", "xfs"]
    asserts.equals(env, None, matrix_skips_refusal("m", {"a": "r"}, {"xfs": {"b": "r"}}, fstypes))
    asserts.equals(
        env,
        "qemu_test_matrix(m): expected_skips_by_fstype key btrfs is not in fstypes",
        matrix_skips_refusal("m", {}, {"btrfs": {}}, fstypes),
    )
    asserts.equals(
        env,
        "qemu_test_matrix(m): a is in expected_skips and in expected_skips_by_fstype[xfs]",
        matrix_skips_refusal("m", {"a": "r"}, {"xfs": {"a": "r"}}, fstypes),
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
        "test/qemu/device_limit.bzl: lower the entry to 5",
        device_refusal("//t:x", five, {"//t:x": 6}),
    )
    asserts.equals(
        env,
        "//t:x needs 5 virtio-mmio devices (vda filler, vdb, vdc, rootfs, " +
        "coverage disk), more than the 4 a microvm guest has: the fifth " +
        "collides with the RTC (genirq: Flags mismatch irq 8); move disks " +
        "behind the virtio-scsi controller, or list the target in " +
        "test/qemu/device_limit.bzl",
        device_refusal("//t:x", five, {}),
    )
    asserts.equals(
        env,
        "//t:x needs 6 virtio-mmio devices, more than the 5 the known list " +
        "(test/qemu/device_limit.bzl) allows it: the list only shrinks; " +
        "fix: move disks behind the virtio-scsi controller until it needs " +
        "5 or fewer",
        device_refusal("//t:x", five + ["more"], {"//t:x": 5}),
    )
    asserts.equals(
        env,
        "//t:x needs 4 virtio-mmio devices and is listed in " +
        "test/qemu/device_limit.bzl: remove it from the list",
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
            "qemu_cc_test(c): cpus must be a positive integer, got %d" % bad,
            cpus_refusal("qemu_cc_test", "c", bad),
        )
    asserts.equals(
        env,
        "qemu_test(q): cpus must be a positive integer, got 0",
        cpus_refusal("qemu_test", "q", 0),
    )
    return unittest.end(env)

def _needs_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, needs_refusal("qemu_test", "q", [], 1))
    asserts.equals(env, None, needs_refusal("qemu_test", "q", ["smp"], 2))
    asserts.equals(
        env,
        "qemu_cc_test(c): unknown need \"gpu\", the allowed ones are [\"smp\"]",
        needs_refusal("qemu_cc_test", "c", ["gpu"], 2),
    )
    asserts.equals(
        env,
        "qemu_test(q): needs = [\"smp\"] requires cpus >= 2, got 1",
        needs_refusal("qemu_test", "q", ["smp"], 1),
    )
    return unittest.end(env)

def _uml_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(
        env,
        None,
        uml_refusal("c", 1, None, None, None, {}, None, False),
    )
    for what, args in [
        ("cpus > 1", (2, None, None, None, {}, None, False)),
        ("flight_check", (1, "//x:y", None, None, {}, None, False)),
        ("kill_on", (1, None, "WORD", None, {}, None, False)),
        ("rootfs", (1, None, None, "//x:r", {}, None, False)),
        ("env", (1, None, None, None, {"DCFS_FORCE_TCG": "1"}, None, False)),
        ("flight_recorder", (1, None, None, None, {}, "off", False)),
        ("cost_attribution", (1, None, None, None, {}, None, True)),
    ]:
        asserts.equals(
            env,
            "qemu_cc_test(c): uml = True does not support %s yet" % what,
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
        "guest has no time travel)",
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
        "guest has no time travel)",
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
        "its guest has a seed to leave out)",
        uml_seed_refusal("c", True, None, 2),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_seed = None needs time_travel = \"ext\" (only " +
        "its guest has a seed to leave out)",
        uml_seed_refusal("c", False, None, 1),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_seed = None says the guest's boots differ, " +
        "which needs uml_boots = 2 or more",
        uml_seed_refusal("c", "ext", None, 1),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_seed = \"xyz\" is not 1 to 16 lowercase " +
        "hexadecimal digits",
        uml_seed_refusal("c", "ext", "xyz", 1),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_seed = \"\" is not 1 to 16 lowercase " +
        "hexadecimal digits",
        uml_seed_refusal("c", "ext", "", 1),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_seed needs time_travel = \"ext\" (only its " +
        "guest is deterministic)",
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
        "(only its guest's disk completions are scheduled)",
        time_travel_schedule_refusal("c", True, "order 1 before 0"),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel_schedule needs time_travel = \"ext\" " +
        "(only its guest's disk completions are scheduled)",
        time_travel_schedule_refusal("c", False, "order 1 before 0"),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel_schedule holds a quote, which the " +
        "runner's argument is quoted with",
        time_travel_schedule_refusal("c", "ext", "order 1 before 0'"),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel_schedule = 3 is not a string",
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
                "images it leaves and checks them",
                time_travel_schedule_refusal("c", "ext", schedule, boots = boots),
            )
        asserts.equals(
            env,
            "qemu_cc_test(c): time_travel_schedule has a `cut` rule, whose " +
            "boots are not compared, so uml_seed = None shows nothing",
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
        "(only its guest's disk completions are scheduled)",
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
            "\"ext\" (only its host serves the disk)",
            time_travel_request_log_refusal("c", time_travel, True),
        )
    asserts.equals(
        env,
        "qemu_test(c): time_travel_request_log = 1 is not a bool",
        time_travel_request_log_refusal("c", "ext", 1, "qemu_test"),
    )
    return unittest.end(env)

def _time_travel_ext_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, time_travel_refusal("c", True, "ext"))
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel = \"ext\" needs uml = True (the QEMU " +
        "guest has no time travel)",
        time_travel_refusal("c", False, "ext"),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): time_travel = \"inf\" is not False, True or " +
        "\"ext\"",
        time_travel_refusal("c", True, "inf"),
    )
    asserts.equals(env, None, uml_boots_refusal("c", "ext", 2))
    asserts.equals(env, None, uml_boots_refusal("c", True, 1))
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_boots = 2 needs time_travel = \"ext\" (only " +
        "its boots can be compared)",
        uml_boots_refusal("c", True, 2),
    )
    asserts.equals(
        env,
        "qemu_cc_test(c): uml_boots = 0 is not a count",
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
        "compared on; see test/qemu/README.md, \"A UML guest with time " +
        "travel\"",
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
        "the UML target runs in the sanitizer builds)",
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
            "qemu_cc_test(c): shard_count must be an integer of 2 or more, " +
            "or None, got %s" % repr(bad),
            shard_refusal("c", bad, False),
        )
    asserts.equals(
        env,
        "qemu_cc_test(c): shard_count does not work with uml = True (the " +
        "UML runner runs the whole test in every shard)",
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
            "expand as a make variable or an escape and this rule does not: " +
            "only $(location), $(rootpath), $(execpath) and their plurals " +
            "are expanded",
            host_sh_env_refusal("c", {"V": bad}),
        )
    return unittest.end(env)

def _expect_hang_impl(ctx):
    env = unittest.begin(ctx)
    refused = (
        "qemu_cc_test(c): expect_hang needs a normal QEMU boot (no " +
        "kill_on, no uml) and env TIMEOUT over 20 s: a boot without the " +
        "dump of its tasks cannot pass"
    )
    asserts.equals(env, None, expect_hang_refusal("c", None, False, {"TIMEOUT": "21"}))
    asserts.equals(env, None, expect_hang_refusal("c", None, False, {"TIMEOUT": "120"}))
    asserts.equals(env, refused, expect_hang_refusal("c", None, False, {"TIMEOUT": "20"}))
    asserts.equals(env, refused, expect_hang_refusal("c", None, False, {"TIMEOUT": "2.5"}))
    asserts.equals(env, refused, expect_hang_refusal("c", None, False, {"TIMEOUT": "abc"}))
    asserts.equals(env, refused, expect_hang_refusal("c", None, False, {}))
    asserts.equals(env, refused, expect_hang_refusal("c", "marker", False, {"TIMEOUT": "21"}))
    asserts.equals(env, refused, expect_hang_refusal("c", None, True, {"TIMEOUT": "21"}))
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
        "that one)",
        kernel_refusal("c", "//test/env:kernel_no_nfs", True),
    )
    return unittest.end(env)

def _uml_qemu_test_impl(ctx):
    env = unittest.begin(ctx)
    disks = [("vda", "ext4", "1G")]
    ok = ("q", 1, [], None, [], 1, False, None, False, "", disks)
    asserts.equals(env, None, uml_qemu_test_refusal(*ok))
    for what, index, value in [
        ("cpus > 1", 1, 2),
        ("needs", 2, ["smp"]),
        ("kernel_failure", 3, "expected"),
        ("power_cut", 4, ["a"]),
        ("boots > 1", 5, 2),
        ("ram_disks", 6, True),
        ("systemd_image", 7, "//x:image"),
        ("read_attribution", 8, True),
        ("a cmdline with a quote", 9, "a='b c'"),
        ("SCSI disks", 10, [("sda", "ext4", "1G")]),
    ]:
        args = list(ok)
        args[index] = value
        asserts.equals(
            env,
            "qemu_test(q): uml = True does not support %s" % what,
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
            "m(t): block_size does not work with %s" % what,
            block_size_refusal("m", "t", 4096, disks, uml, ram_disks),
        )
    return unittest.end(env)

def _scripts_cpio_names_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, "scripts_cancel", scripts_cpio_name("cancel.sh", False, False))
    asserts.equals(env, "scripts__none__systemd", scripts_cpio_name("", False, True))
    asserts.equals(env, "scripts_idle__ram", scripts_cpio_name("idle.sh", True, False))
    systemd_of_mount = scripts_cpio_name("mount_dcfs.sh", False, True)
    plain_of_systemd_mount = scripts_cpio_name("mount_dcfs_systemd.sh", False, False)
    asserts.equals(env, "scripts_mount_dcfs__systemd", systemd_of_mount)
    asserts.equals(env, "scripts_mount_dcfs_systemd", plain_of_systemd_mount)
    asserts.false(env, systemd_of_mount == plain_of_systemd_mount)
    return unittest.end(env)

def _scripts_cpio_refusals_impl(ctx):
    env = unittest.begin(ctx)
    asserts.equals(env, None, scripts_cpio_refusal("cancel.sh", None, "a"))
    asserts.equals(env, None, scripts_cpio_refusal("cancel.sh", "a", "a"))
    asserts.equals(
        env,
        "the archive of cancel.sh is declared with another command: a != b; " +
        "fix: give this test the declared command: its archive name is set " +
        "by script, ram_disks and systemd (scripts_cpio_name)",
        scripts_cpio_refusal("cancel.sh", "a", "b"),
    )
    asserts.equals(
        env,
        "guest_script a__b.sh: a guest script's name ends .sh and holds no __",
        scripts_cpio_refusal("a__b.sh", None, "a"),
    )
    return unittest.end(env)

# unittest.make calls rule(), which only works at the top of a .bzl.
_scripts_cpio_names_test = unittest.make(_scripts_cpio_names_impl)
_scripts_cpio_refusals_test = unittest.make(_scripts_cpio_refusals_impl)
_accepts_plain_call_test = unittest.make(_accepts_plain_call_impl)
_accepts_ram_disk_call_test = unittest.make(_accepts_ram_disk_call_impl)
_size_required_test = unittest.make(_size_required_impl)
_timeout_refused_test = unittest.make(_timeout_refused_impl)
_kernel_failure_test = unittest.make(_kernel_failure_impl)
_systemd_and_rootfs_test = unittest.make(_systemd_and_rootfs_impl)
_boots_test = unittest.make(_boots_impl)
_guest_program_test = unittest.make(_guest_program_impl)
_ram_disks_exclusions_test = unittest.make(_ram_disks_exclusions_impl)
_ram_disks_mkfs_options_test = unittest.make(_ram_disks_mkfs_options_impl)
_ram_disks_needs_mem_test = unittest.make(_ram_disks_needs_mem_impl)
_ram_disks_vda_test = unittest.make(_ram_disks_vda_impl)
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
_expect_hang_test = unittest.make(_expect_hang_impl)
_qemu_test_targets_test = unittest.make(_qemu_test_targets_impl)
_uml_shell_boots_test = unittest.make(_uml_shell_boots_impl)
_uml_sanitizers_test = unittest.make(_uml_sanitizers_impl)
_uml_qemu_test_test = unittest.make(_uml_qemu_test_impl)
_devices_test = unittest.make(_devices_impl)
_device_limit_test = unittest.make(_device_limit_impl)
_block_size_test = unittest.make(_block_size_impl)

_TESTS = {
    "accepts_plain_call": _accepts_plain_call_test,
    "scripts_cpio_names": _scripts_cpio_names_test,
    "scripts_cpio_refusals": _scripts_cpio_refusals_test,
    "accepts_ram_disk_call": _accepts_ram_disk_call_test,
    "size_required": _size_required_test,
    "timeout_refused": _timeout_refused_test,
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
    "cpus": _cpus_test,
    "needs": _needs_test,
    "uml": _uml_test,
    "shard": _shard_test,
    "host_sh_env": _host_sh_env_test,
    "kernel": _kernel_test,
    "expect_hang": _expect_hang_test,
    "time_travel": _time_travel_test,
    "time_travel_ext": _time_travel_ext_test,
    "qemu_test_targets": _qemu_test_targets_test,
    "uml_shell_boots": _uml_shell_boots_test,
    "uml_sanitizers": _uml_sanitizers_test,
    "uml_qemu_test": _uml_qemu_test_test,
    "block_size": _block_size_test,
    "devices": _devices_test,
    "device_limit": _device_limit_test,
}

def refusals_test_suite(name):
    """Declares one small test per refusal and a test_suite `name` of them."""
    names = []
    for test, test_rule in _TESTS.items():
        test_name = name + "_" + test
        test_rule(name = test_name, size = "small")
        names.append(test_name)
    native.test_suite(name = name, tests = names)
