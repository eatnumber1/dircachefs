# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""tla_trace_test: trace validation of a QEMU guest run (formal/README.md).

Two halves. A build action (TlaTraceRecord, tools/trace_record_main.cc) boots a
guest whose dcfs records its protocol events (a qemu_cc_test's
initramfs whose test installs dcfs/testonly's recorder or starts the traced
daemon, or an e2e initramfs running a guest script) and writes its serial log
and, alone, the recorder's lines of it. The test (tools/trace_validate_main.cc)
collects the traces from those lines and
checks each with TLC against formal/Trace.tla (a file's trace against
formal/RevalTrace.tla, a nodeid's against formal/LifetimeTrace.tla and
formal/IdentTrace.tla). So a change of the model runs no guest, and a change of
dcfs after which a UML guest records the same lines runs no TLC on them. With
--//formal:trace_guest_in_test the test boots the guest itself. TLC
runs on the host on the pinned JDK; the guest under the pinned QEMU and
kernel, exactly as qemu_test/qemu_cc_test run them
(@bedrock//test/qemu:run_qemu). With `uml` the guest is the one of
test/qemu's `_uml` targets instead: the traced initramfs under UML with
time-travel=ext and seeded disks (uml_runner), whose console is the serial
log; the virtual clock, not the host's, drives writeback, so the traces
repeat byte for byte.
"""

load("@bazel_skylib//rules:common_settings.bzl", "BuildSettingInfo")
load("@bedrock//test/qemu:guest_limits.bzl", "guest_timeout")
load("@bedrock//test/qemu:guest_snapshot.bzl", "UNIT_MEM")
load("@bedrock//test/qemu:modules.bzl", "modules_cpio", "test_modules")
load("@bedrock//test/qemu:qemu_cc_test.bzl", "UNIT_ASAN_MEM")
load("@bedrock//test/qemu:qemu_test.bzl", "QEMU_OVERHEAD_MB", "mem_args_for", "resolve_mem", "uml_runner_args", "uml_runner_data")
load("@bedrock//test/qemu:refusals.bzl", "expected_skips_args", "expected_skips_refusal")
load("@bedrock//test/qemu:xfs_mkfs_options.bzl", "XFS_MKFS_WORD")
load("@rules_java//java/common:java_common.bzl", "java_common")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")
load("//test/qemu:tables.bzl", "TABLES")
load(
    ":refusals.bzl",
    "tla_trace_cut_list_refusal",
    "tla_trace_timeout_refusal",
)

def _validate_options(ctx, runtime, lines):
    """The options file of tools/trace_validate_main.cc (`key=value` lines).

    It names the files the validator reads by runfiles path (the program
    makes them absolute): the pinned JDK, TLC's classpath, the specs it
    stages beside TLC's output and the configuration of each kind of trace.
    """

    def sp(f):
        return f.short_path

    stage = [
        ctx.file._trace_tla,
        ctx.file._reval_trace_tla,
        ctx.file._reval_tla,
        ctx.file._life_trace_tla,
        ctx.file._lifetime_tla,
        ctx.file._ident_trace_tla,
        ctx.file._ident_tla,
    ]
    stage.extend(ctx.files._dcfs_tla)
    options = [
        "java=" + runtime.java_executable_runfiles_path,
        "classpath=" + ":".join([
            sp(ctx.file._overrides),
            sp(ctx.file._jar),
            sp(ctx.file._community_modules),
        ]),
        "lock=" + ("true" if ctx.attr.lock else "false"),
    ] + ["stage=" + sp(f) for f in stage] + [
        "trace_cfg=" + sp(_cfg_of(ctx, "trace_cfg", ctx.file._trace_cfg)),
        "reval_cfg=" + sp(_cfg_of(ctx, "reval_cfg", ctx.file._reval_trace_cfg)),
        "life_cfg=" + sp(_cfg_of(ctx, "life_cfg", ctx.file._life_trace_cfg)),
        "ident_cfg=" + sp(_cfg_of(ctx, "ident_cfg", ctx.file._ident_trace_cfg)),
    ] + lines
    if ctx.attr.expect_reject:
        options += [
            "reject_trace=" + ctx.attr.expect_reject,
            "reject_event=" + ctx.attr.expect_reject_event,
        ]
    if ctx.attr.root:
        options += [
            "root=" + ctx.attr.root,
            "root_cuts=" + ",".join(ctx.attr.root_cuts),
        ]
    options_file = ctx.actions.declare_file(ctx.label.name + ".options")
    ctx.actions.write(options_file, "\n".join(options) + "\n")
    return options_file, stage

def _cfg_of(ctx, name, default):
    # The configuration a known-bug variant replaces, if the rule has the
    # attribute and it is set (tla_trace_test has none of them).
    variant = getattr(ctx.file, name, None)
    return variant if variant else default

def _unquote(word):
    # A cc_test's `args` are tokenized by the shell, so a word with a space
    # carries quotes (uml_runner_args); here nothing tokenizes.
    if len(word) > 1 and word.startswith("'") and word.endswith("'"):
        return word[1:-1]
    return word

# Bazel's timeouts, in seconds: what TEST_TIMEOUT is in a test of each class
# (https://bazel.build/reference/test-encyclopedia, "timeout").
_TIMEOUT_SECONDS = {"short": 60, "moderate": 300, "long": 900, "eternal": 3600}

def _recording_resources(_os, _inputs):
    # What Bazel reserves for a guest that runs here. A function of a rule
    # knows no attribute, so it is the most that a trace test asks for
    # (asan_mem in dcfs/BUILD.bazel, with QEMU's own).
    return {"cpu": 1, "memory": 1600 + QEMU_OVERHEAD_MB}

def _qemu_args(ctx, wrapper, sp):
    """run_qemu's arguments, but for the guest script and the disks.

    `sp` gives the path of a file: short_path in a test, path in an action.
    """
    qemu_args = []
    qemu_args.append("--unit")
    qemu_args += ctx.attr.mem_args
    qemu_args += ["--cpus", str(ctx.attr.cpus)]
    qemu_args += expected_skips_args(ctx.attr.expected_skips)
    qemu_args += [
        "--mke2fs",
        sp(wrapper(ctx.files._mke2fs)),
        "--mke2fs-conf",
        sp(ctx.file._mke2fs_conf),
        "--mkfs-xfs",
        sp(wrapper(ctx.files._mkfs_xfs)),
        "--cmdline",
        XFS_MKFS_WORD,
        "--mkfs-btrfs",
        sp(wrapper(ctx.files._mkfs_btrfs)),
        "--qemu",
        sp(wrapper(ctx.files._qemu)),
        "--qboot",
        sp(ctx.file._qboot),
        "--modules",
        sp(ctx.file.modules),
        sp(ctx.file._kernel),
        sp(ctx.file.initramfs),
    ]
    return qemu_args

def _tla_trace_test_impl(ctx):
    runtime = ctx.attr._jdk[java_common.JavaRuntimeInfo]
    executable = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = executable,
        target_file = ctx.executable._validate,
        is_executable = True,
    )

    def sp(f):
        return f.short_path

    # A wrapper of @bedrock//third_party/debian is two files, the program and its .cfg;
    # the runfiles of the attribute (merged below) carry the cfg and the tree.
    def wrapper(files):
        return [f for f in files if not f.basename.endswith(".cfg")][0]

    def guest_args(path):
        if not ctx.attr.uml:
            return _qemu_args(ctx, wrapper, path) + ctx.attr.disks

        # uml_runner_args' words, as a cc_test's `args` has them: $(rootpath)
        # expanded here (an action's paths are $(execpath)), quoted words
        # unquoted.
        words = ctx.attr.uml_args
        if path != sp:
            words = [w.replace("$(rootpath ", "$(execpath ") for w in words]
        return [
            _unquote(ctx.expand_location(w, ctx.attr.uml_data))
            for w in words
        ]

    launcher = ctx.executable.uml_runner if ctx.attr.uml else ctx.executable._launcher
    guest_files = [
        ctx.file._run_qemu,
        ctx.file.initramfs,
        ctx.file.modules,
        ctx.file._kernel,
        ctx.file._qboot,
        ctx.file._host_tools,
        ctx.file._pressure_probe,
        ctx.file._mke2fs_conf,
    ]
    guest_deps = [
        ctx.attr._qemu,
        ctx.attr._host_tools,
        ctx.attr._launcher,
        ctx.attr._mke2fs,
        ctx.attr._mkfs_xfs,
        ctx.attr._mkfs_btrfs,
    ]
    if ctx.attr.uml:
        # The runner and what it reads (uml_runner_data).
        guest_files = ctx.files.uml_data + [ctx.file._host_tools, ctx.file._pressure_probe]
        guest_deps = [ctx.attr._host_tools, ctx.attr.uml_runner] + ctx.attr.uml_data

    # The guest that recorded, or that the test is to run.
    guest_lines = (
        ["launcher=" + sp(launcher), "uml=true"] if ctx.attr.uml else [
            "launcher=" + sp(launcher),
            "run_qemu=" + sp(ctx.file._run_qemu),
        ]
    ) + ["guest_arg=" + a for a in guest_args(sp)]
    in_test = ctx.attr._guest_in_test[BuildSettingInfo].value
    output_groups = []
    if not in_test:
        serial = ctx.actions.declare_file(ctx.label.name + ".serial.log")
        traces = ctx.actions.declare_file(ctx.label.name + ".traces.log")
        seconds = _TIMEOUT_SECONDS[ctx.attr.timeout]
        full = lambda f: f.path
        ctx.actions.run(
            executable = ctx.executable._record,
            arguments = [
                            "uml" if ctx.attr.uml else "qemu",
                            serial.path,
                            traces.path,
                            launcher.path,
                        ] + ([] if ctx.attr.uml else [ctx.file._run_qemu.path]) +
                        guest_args(full),
            inputs = depset(
                guest_files,
                transitive = [
                    d
                    for dep in guest_deps
                    for d in [
                        dep[DefaultInfo].files,
                        dep[DefaultInfo].default_runfiles.files,
                    ]
                ],
            ),
            outputs = [serial, traces],
            env = {
                "DCFS_HOST_TOOLS": ctx.file._host_tools.path,
                "DCFS_PRESSURE_PROBE": ctx.file._pressure_probe.path,
                "TEST_TARGET": str(ctx.label).lstrip("@"),
                "TEST_TIMEOUT": str(seconds),
            },
            # Bazel's own limit for the action, else --remote_timeout's. The
            # guest's is shorter (run_qemu and uml_runner read TEST_TIMEOUT).
            execution_requirements = {"timeout": str(seconds)},
            resource_set = _recording_resources,
            mnemonic = "TlaTraceRecord",
            progress_message = "Recording the traces of %{label}",
        )
        guest_lines.append("recorded=" + sp(traces))
        guest_files = [traces]
        guest_deps = []
        output_groups = [OutputGroupInfo(serial_log = depset([serial]))]

    options_file, _ = _validate_options(
        ctx,
        runtime,
        guest_lines + [
            "daemon=" + ("true" if ctx.attr.daemon else "false"),
        ] + (
            ["allow_cuts=" + ",".join(ctx.attr.allow_cuts)] if ctx.attr.allow_cuts else []
        ) + (
            [
                "cut_list=" + sp(ctx.file.cut_list),
                "cut_list_suite=" + ctx.attr.cut_list_suite,
            ] if ctx.file.cut_list else []
        ) + (
            ["exact_list=" + sp(ctx.file.exact_list)] if ctx.file.exact_list else []
        ),
    )
    refusal = tla_trace_cut_list_refusal(
        ctx.label.name,
        bool(ctx.file.cut_list),
        ctx.attr.cut_list_suite,
        bool(ctx.attr.allow_cuts),
    )
    if refusal:
        fail(refusal)

    files = guest_files + [
        options_file,
        ctx.file._overrides,
        ctx.file._jar,
        ctx.file._community_modules,
        ctx.file._trace_tla,
        ctx.file._trace_cfg,
        ctx.file._reval_trace_tla,
        ctx.file._reval_trace_cfg,
        ctx.file._reval_tla,
        ctx.file._life_trace_tla,
        ctx.file._life_trace_cfg,
        ctx.file._lifetime_tla,
        ctx.file._ident_trace_tla,
        ctx.file._ident_trace_cfg,
        ctx.file._ident_tla,
    ] + ctx.files._dcfs_tla + (
        [ctx.file.cut_list] if ctx.file.cut_list else []
    ) + (
        [ctx.file.exact_list] if ctx.file.exact_list else []
    )
    runfiles = ctx.runfiles(files = files, transitive_files = runtime.files)
    for dep in [ctx.attr._validate] + guest_deps:
        runfiles = runfiles.merge(dep[DefaultInfo].default_runfiles)
    environment = {"DCFS_TRACE_VALIDATE_OPTIONS": sp(options_file)}
    if in_test:
        environment["DCFS_HOST_TOOLS"] = sp(ctx.file._host_tools)
        environment["DCFS_PRESSURE_PROBE"] = sp(ctx.file._pressure_probe)
    return [
        DefaultInfo(executable = executable, runfiles = runfiles),
        RunEnvironmentInfo(environment = environment),
    ] + output_groups

_tla_trace_test = rule(
    implementation = _tla_trace_test_impl,
    test = True,
    doc = "Runs a recording guest, in an action of its own, and validates " +
          "every trace it produced " +
          "against formal/Trace.tla or formal/RevalTrace.tla (see " +
          "tools/trace_validate_main.cc).",
    attrs = {
        "initramfs": attr.label(
            allow_single_file = True,
            mandatory = True,
            doc = "The guest initramfs: a qemu_cc_test's <name>.cpio.gz.",
        ),
        "modules": attr.label(
            allow_single_file = True,
            mandatory = True,
            doc = "The kernel modules' archive (tla_trace_test makes it).",
        ),
        "expected_skips": attr.string_dict(
            doc = "The guest checks that may skip, each with its reason " +
                  "(run_qemu --expected-skips; qemu_test's attribute).",
        ),
        "mem_args": attr.string_list(
            doc = "run_qemu's --mem flag; set by tla_trace_test from " +
                  "its mem/asan_mem (a select() on the sanitizer builds).",
        ),
        "cpus": attr.int(
            default = 1,
            doc = "The guest's vCPUs (run_qemu --cpus; step 26.14).",
        ),
        "disks": attr.string_list(
            doc = "Disk specs for run_qemu, e.g. \"vdb:ext4:320M\".",
        ),
        "lock": attr.bool(
            doc = "Whether the run kept the kernel's directory lock (the " +
                  "model's KernelDirLock): true for a guest's real " +
                  "requests, false for the forged-request harness.",
        ),
        "uml": attr.bool(
            doc = "The guest is a UML one (tla_trace_test's uml): the " +
                  "validator runs uml_runner with uml_args, and the " +
                  "runner's output is the serial log (tools/" +
                  "trace_validate.h, `uml`).",
        ),
        "uml_runner": attr.label(
            executable = True,
            cfg = "target",
            doc = "//test/qemu:uml_runner_main, for uml.",
        ),
        "uml_args": attr.string_list(
            doc = "uml_runner's arguments (test/qemu/qemu_test.bzl, " +
                  "uml_runner_args), for uml.",
        ),
        "uml_data": attr.label_list(
            allow_files = True,
            doc = "What uml_args names by $(rootpath) " +
                  "(uml_runner_data), for uml.",
        ),
        "daemon": attr.bool(
            doc = "Whether the guest runs the traced daemon " +
                  "(dcfs/testonly/main_recorder.cc): its lines must carry " +
                  "run numbers and it must write every kind of trace " +
                  "(tools/trace_validate.h, CheckRun). tla_trace_test sets " +
                  "it for every guest script; a unit guest says.",
        ),
        "allow_cuts": attr.string_list(
            doc = "The categories of cut (a step the model does not have; " +
                  "see dcfs/testonly/trace_recorder.h) a trace of this run " +
                  "may end at. Any other cut fails the test.",
        ),
        "root": attr.string(
            doc = "A trace (<trace name>@<directory inode>) that must be " +
                  "valid and reach the end of the run, or a cut in root_cuts.",
        ),
        "root_cuts": attr.string_list(
            doc = "The cut categories `root` may end at (default: none).",
        ),
        "cut_list": attr.label(
            allow_single_file = True,
            doc = "The list of the cuts guest runs end at " +
                  "(test/qemu/trace_cuts.txt): the run's cuts must be " +
                  "exactly the lines of `cut_list_suite` in it " +
                  "(tools/trace_validate.h, CheckCutList).",
        ),
        "cut_list_suite": attr.string(
            doc = "The suite whose lines of `cut_list` the run's cuts are.",
        ),
        "exact_list": attr.label(
            allow_single_file = True,
            doc = "The exact numbers of the runs that repeat exactly " +
                  "(test/qemu/trace_exact.txt): a `uml` run's valid traces " +
                  "and events of each kind and the events before each cut " +
                  "must be exactly the lines of `cut_list_suite` in it " +
                  "(tools/trace_validate.h, CheckExact). A uml test needs " +
                  "it and no other has it.",
        ),
        "expect_reject": attr.string(
            doc = "The fault-injection test: the trace " +
                  "(<trace name>@<directory inode>) that must be rejected.",
        ),
        "expect_reject_event": attr.string(
            doc = "An extended regular expression the first event the " +
                  "model cannot explain must match.",
        ),
        "_guest_in_test": attr.label(default = "//formal:trace_guest_in_test"),
        "_record": attr.label(
            default = "//tools:trace_record_tool_of_a_test",
            executable = True,
            cfg = "target",
        ),
        "_validate": attr.label(
            default = "//tools:trace_validate_tool_of_a_test",
            executable = True,
            cfg = "target",
        ),
        "_trace_tla": attr.label(default = "//formal:Trace.tla", allow_single_file = True),
        "_trace_cfg": attr.label(default = "//formal:Trace.cfg", allow_single_file = True),
        "_dcfs_tla": attr.label_list(
            default = ["//formal:dcfs_modules"],
            allow_files = True,
            doc = "The ten-module dcfs chain (ctx.files._dcfs_tla).",
        ),
        "_reval_trace_tla": attr.label(default = "//formal:RevalTrace.tla", allow_single_file = True),
        "_reval_trace_cfg": attr.label(default = "//formal:RevalTrace.cfg", allow_single_file = True),
        "_reval_tla": attr.label(default = "//formal:reval.tla", allow_single_file = True),
        "_life_trace_tla": attr.label(default = "//formal:LifetimeTrace.tla", allow_single_file = True),
        "_life_trace_cfg": attr.label(default = "//formal:LifetimeTrace.cfg", allow_single_file = True),
        "_lifetime_tla": attr.label(default = "//formal:lifetime.tla", allow_single_file = True),
        "_ident_trace_tla": attr.label(default = "//formal:IdentTrace.tla", allow_single_file = True),
        "_ident_trace_cfg": attr.label(default = "//formal:IdentTrace.cfg", allow_single_file = True),
        "_ident_tla": attr.label(default = "//formal:ident.tla", allow_single_file = True),
        "_run_qemu": attr.label(
            default = "@bedrock//test/qemu:run_qemu_of_a_test",
            allow_single_file = True,
        ),
        # What runs run_qemu, under the declared sh and tools
        # (@bedrock//test/qemu:host_sh.bzl), not its shebang.
        "_launcher": attr.label(
            default = "@bedrock//test/qemu:host_sh_launcher_of_a_test",
            executable = True,
            cfg = "target",
        ),
        "_kernel": attr.label(
            default = "@bedrock//test/env:kernel",
            allow_single_file = True,
        ),
        "_qemu": attr.label(
            default = "@bedrock//test/env:qemu_system",
            allow_files = True,
        ),
        "_qboot": attr.label(
            default = "@bedrock//test/env:qboot",
            allow_single_file = True,
        ),
        "_mke2fs": attr.label(
            default = "@bedrock//test/env:mke2fs",
            allow_files = True,
        ),
        "_host_tools": attr.label(
            default = "@bedrock//test/qemu:host_tools",
            allow_single_file = True,
        ),
        "_pressure_probe": attr.label(
            default = "@bedrock//test/qemu:pressure_probe_of_a_test",
            allow_single_file = True,
        ),
        "_mke2fs_conf": attr.label(
            default = "@bedrock//third_party/e2fsprogs:mke2fs.conf",
            allow_single_file = True,
        ),
        "_mkfs_xfs": attr.label(
            default = "@bedrock//test/env:mkfs_xfs",
            allow_files = True,
        ),
        "_mkfs_btrfs": attr.label(
            default = "@bedrock//test/env:mkfs_btrfs",
            allow_files = True,
        ),
        "_overrides": attr.label(
            default = "//third_party/tlaplus:tlc_overrides",
            allow_single_file = True,
        ),
        "_jar": attr.label(
            default = "@tla2tools//file",
            allow_single_file = True,
        ),
        "_community_modules": attr.label(
            default = "@tla_community_modules//file",
            allow_single_file = True,
        ),
        "_jdk": attr.label(
            default = "@remotejdk21_linux//:jdk",
            providers = [java_common.JavaRuntimeInfo],
        ),
    },
)

def tla_trace_test(name, tags = [], disks = [], modules = [], mem = None, asan_mem = None, cpus = 1, uml = False, **kwargs):
    """Declares a trace validation test (see _tla_trace_test's attributes).

    It boots a QEMU guest, so it carries qemu_test's tags (no sandbox,
    the guest's resources) on top of `tags`, and takes the same guest memory
    allowances (the unit defaults). `modules`
    are the kernel modules beyond the defaults (qemu_test's); `cpus` the
    guest's vCPUs (step 26.14: qemu_test's, one unless concurrency is the point).
    The timeout is the test's class in GUEST_LIMITS
    (test/qemu/guest_limits.bzl), and no call sets its own.

    Args:
      name: the test's name.
      tags: more tags.
      disks: disk specs for run_qemu, e.g. "vdb:ext4:320M".
      modules: kernel modules beyond the defaults.
      mem: the guest's memory.
      asan_mem: the guest's memory under the sanitizers.
      cpus: the guest's vCPUs.
      uml: run the guest on the User-Mode Linux kernel as the `_uml` targets
          of test/qemu do (uml_runner with time-travel=ext, the disks served
          by uml_time_travel_host, the guest's randomness seeded), so the
          run's events are the same every time. The target is a UML one:
          name it `<script>_test_uml`; its first disk is vdb (a raw spare
          vda is added in front, as cancel_test's) and the guest limit is
          that of its own label (guest_limits.bzl). The plain build only.
      daemon: (in kwargs) whether the guest runs the traced daemon;
          defaults to false.
      cut_list: (in kwargs) test/qemu/trace_cuts.txt, whose lines of
          `cut_list_suite` (in kwargs, required with it) must be exactly the
          run's cuts (tools/trace_validate.h, CheckCutList); the categories
          it lists are the ones allowed, so no `allow_cuts` beside it.
      exact_list: (in kwargs) test/qemu/trace_exact.txt, for a `uml` test
          (which needs it) and no other: the exact valid traces and events
          of each kind and the events before each cut of the suite
          (tools/trace_validate.h, CheckExact).
      **kwargs: the rest of _tla_trace_test's attributes and the test's.
    """
    refusal = tla_trace_timeout_refusal(name, "timeout" in kwargs)
    if refusal:
        fail(refusal)
    refusal = expected_skips_refusal("tla_trace_test", name, kwargs.get("expected_skips", {}))
    if refusal:
        fail(refusal)
    mem, asan_mem = resolve_mem(
        mem,
        asan_mem,
        UNIT_MEM,
        UNIT_ASAN_MEM,
    )
    uml_kwargs = {}
    if uml:
        uml_disks = [tuple(["vda", "raw", "16M"])] + [
            tuple(d.split(":"))
            for d in disks
        ]
        initramfs = kwargs["initramfs"]
        uml_kwargs = dict(
            uml = True,
            uml_runner = "@bedrock//test/qemu:uml_runner_main",
            uml_args = uml_runner_args(
                "//%s:%s" % (native.package_name(), name),
                initramfs,
                mem,
                asan_mem,
                uml_disks,
                time_travel = "ext",
                expected_skips = kwargs.get("expected_skips", {}),
                needs = TABLES.needs,
            ),
            uml_data = uml_runner_data(
                initramfs,
                time_travel = "ext",
                needs = TABLES.needs,
            ),
            # The plain build alone: the sanitizer and coverage builds run
            # these as the QEMU targets, whose guest is told the sanitizer.
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
    _tla_trace_test(
        name = name,
        mem_args = mem_args_for(mem, asan_mem),
        cpus = cpus,
        disks = disks,
        modules = modules_cpio(test_modules(
            [d.split(":") for d in disks],
            modules,
        )),
        tags = ["e2e", "cpu:%d" % cpus, "resources:memory:%d" % (mem + QEMU_OVERHEAD_MB)] + tags,
        timeout = guest_timeout(name, tables = TABLES),
        **dict(kwargs, **uml_kwargs)
    )

def _tla_trace_log_test_impl(ctx):
    runtime = ctx.attr._jdk[java_common.JavaRuntimeInfo]
    executable = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(
        output = executable,
        target_file = ctx.executable._validate,
        is_executable = True,
    )

    def sp(f):
        return f.short_path

    lines = ["log=" + sp(ctx.file.log)]
    if ctx.attr.expect_validator_failure:
        # The validator itself must fail, saying why (a check of the
        # validator's own rules, e.g. the root check).
        lines.append("expect_failure=" + ctx.attr.expect_validator_failure)
    options_file, _ = _validate_options(ctx, runtime, lines)
    files = [
        options_file,
        ctx.file.log,
        ctx.file._overrides,
        ctx.file._jar,
        ctx.file._community_modules,
        ctx.file._trace_tla,
        ctx.file._trace_cfg,
        ctx.file._reval_trace_tla,
        ctx.file._reval_trace_cfg,
        ctx.file._reval_tla,
        ctx.file._life_trace_tla,
        ctx.file._life_trace_cfg,
        ctx.file._lifetime_tla,
        ctx.file._ident_trace_tla,
        ctx.file._ident_trace_cfg,
        ctx.file._ident_tla,
    ] + ctx.files._dcfs_tla + [
        cfg
        for cfg in [
            ctx.file.reval_cfg,
            ctx.file.life_cfg,
            ctx.file.ident_cfg,
            ctx.file.trace_cfg,
        ]
        if cfg
    ]
    runfiles = ctx.runfiles(files = files, transitive_files = runtime.files)
    runfiles = runfiles.merge(ctx.attr._validate[DefaultInfo].default_runfiles)
    return [
        DefaultInfo(executable = executable, runfiles = runfiles),
        RunEnvironmentInfo(environment = {
            "DCFS_TRACE_VALIDATE_OPTIONS": sp(options_file),
        }),
    ]

_tla_trace_log_test = rule(
    implementation = _tla_trace_log_test_impl,
    test = True,
    doc = "Checks the traces in a file of trace lines against Trace.tla " +
          "(no guest): for testing Trace.tla on hand-written traces.",
    attrs = {
        "log": attr.label(allow_single_file = True, mandatory = True),
        "lock": attr.bool(),
        "expect_reject": attr.string(),
        "expect_reject_event": attr.string(),
        "root": attr.string(doc = "As tla_trace_test's root."),
        "root_cuts": attr.string_list(doc = "As tla_trace_test's root_cuts."),
        "expect_validator_failure": attr.string(
            doc = "An extended regular expression: the validator must fail " +
                  "and its output match it (a test of the validator's rules).",
        ),
        "reval_cfg": attr.label(
            allow_single_file = [".cfg"],
            doc = "The configuration the files' traces are checked with " +
                  "instead of RevalTrace.cfg (a known-bug variant of " +
                  "reval.tla as the model).",
        ),
        "life_cfg": attr.label(
            allow_single_file = [".cfg"],
            doc = "The configuration the nodeids' traces are checked with " +
                  "instead of LifetimeTrace.cfg (a known-bug variant of " +
                  "lifetime.tla as the model).",
        ),
        "trace_cfg": attr.label(
            allow_single_file = [".cfg"],
            doc = "The configuration the directories' traces are checked " +
                  "with instead of Trace.cfg (a known-bug variant of " +
                  "dcfs.tla as the model, by a definition override).",
        ),
        "ident_cfg": attr.label(
            allow_single_file = [".cfg"],
            doc = "The configuration the nodeids' identity traces are " +
                  "checked with instead of IdentTrace.cfg (a known-bug " +
                  "variant of ident.tla, or the identity whose nodeid " +
                  "is the backing inode number (Target = TRUE), as the " +
                  "model).",
        ),
        "_validate": attr.label(
            default = "//tools:trace_validate_tool",
            executable = True,
            cfg = "target",
        ),
        "_trace_tla": attr.label(default = "//formal:Trace.tla", allow_single_file = True),
        "_trace_cfg": attr.label(default = "//formal:Trace.cfg", allow_single_file = True),
        "_dcfs_tla": attr.label_list(
            default = ["//formal:dcfs_modules"],
            allow_files = True,
            doc = "The ten-module dcfs chain (ctx.files._dcfs_tla).",
        ),
        "_reval_trace_tla": attr.label(default = "//formal:RevalTrace.tla", allow_single_file = True),
        "_reval_trace_cfg": attr.label(default = "//formal:RevalTrace.cfg", allow_single_file = True),
        "_reval_tla": attr.label(default = "//formal:reval.tla", allow_single_file = True),
        "_life_trace_tla": attr.label(default = "//formal:LifetimeTrace.tla", allow_single_file = True),
        "_life_trace_cfg": attr.label(default = "//formal:LifetimeTrace.cfg", allow_single_file = True),
        "_lifetime_tla": attr.label(default = "//formal:lifetime.tla", allow_single_file = True),
        "_ident_trace_tla": attr.label(default = "//formal:IdentTrace.tla", allow_single_file = True),
        "_ident_trace_cfg": attr.label(default = "//formal:IdentTrace.cfg", allow_single_file = True),
        "_ident_tla": attr.label(default = "//formal:ident.tla", allow_single_file = True),
        "_overrides": attr.label(default = "//third_party/tlaplus:tlc_overrides", allow_single_file = True),
        "_jar": attr.label(default = "@tla2tools//file", allow_single_file = True),
        "_community_modules": attr.label(default = "@tla_community_modules//file", allow_single_file = True),
        "_jdk": attr.label(
            default = "@remotejdk21_linux//:jdk",
            providers = [java_common.JavaRuntimeInfo],
        ),
    },
)

def tla_trace_log_test(name, **kwargs):
    """A hand-written trace against Trace.tla; host only, so left out of the
    sanitizer and coverage builds (HOST_ONLY_COMPATIBLE, step 6.4a)."""
    _tla_trace_log_test(
        name = name,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
        **kwargs
    )
