# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The access-time matrix's configurations.

Every design of atime_matrix.tla (atime_designs) in every cell of the
backing mount's options (ATIME_CELLS) is one generated configuration and
one tlc_test, atime_<design>_<cell>_test. ATIME_RESULTS (atime_results.bzl)
holds what TLC printed for each: the properties it found violated, each
counter's maximum, the states generated and the distinct states, and the
reach lines. The test checks the properties expected to hold as
invariants, each maximum as a bound, and through expect_output each
violated property's line, the line of each maximum above 0, TLC's final
states line and each reach line, so a change in any of them fails it. A
pair with no recorded result fails the build: none is dropped.

To regenerate atime_results.bzl after a change to the model: set survey =
True in formal/BUILD.bazel's atime_matrix call (each run then only records
its properties, with the model's saturation as its bounds); run the tests
that `bazel query 'tests(attr(generator_function, "^atime_matrix$",
//formal:all))'` lists with --test_output=all into log files (a
configuration that filters INFO events, as --config=agent does, hides the
output: add --ui_event_filters=+info); write the file with `bazel run
//tools:atime_results -- "$PWD"/LOG... > formal/atime_results.bzl`; and set
survey back. //tools:atime_survey_test tests the reader and writer in a
guest (docs/rules/style/tests-in-qemu.md).
"""

load("//third_party/tlaplus:tlc.bzl", "tlc_test")
load(":refusals.bzl", "atime_property_refusal", "atime_result_refusal")

# The properties atime_matrix.tla's Observe records, in its order.
PROPERTIES = [
    "CleanNotBehind",
    "CrashSafe",
    "NoAtimeOnlySpinup",
    "NoAtimeSpinupBeforeExpiry",
    "AtimeEventuallyKnown",
    "BackingAgrees",
    "KernelFlagsKept",
    "NoBackwardAtime",
]

# The counters, in the order of a result's maxima.
COUNTERS = ["fsyncs", "spins", "waits", "held"]

# The bounds a survey run checks: the model's saturation (SatMax) for
# the first three, and for held fds atime_matrix.tla's held \in 0..1.
SURVEY_BOUNDS = (6, 6, 6, 1)

# A run under this many distinct states is in the "small" resource class,
# the others in "default": the classes' line in
# //third_party/tlaplus:tlc.bzl's TLC_CLASSES comment ("small: under 100 k
# distinct states") and formal/tlc_classes.bzl, which sorts by the same count.
SMALL_STATES = 100000

_SOURCE_SHORT = {
    "none": "none",
    "fstat-release": "fstat",
    "computed": "computed",
}

def atime_designs():
    """Returns {name: (writer, record, dur, source, recovery)}.

    The combinations atime_matrix.tla's Sensible admits: the kernel's
    writer with each record, durability, source and recovery (a "none"
    record only at normal durability); the "dcfs" writers with their
    pending row, at either durability.
    """
    designs = {}
    for record in ["none", "mark", "unknown"]:
        durs = ["normal"] if record == "none" else ["normal", "sync"]
        for dur in durs:
            for source in ["none", "fstat-release"]:
                for recovery in ["trust", "forget"]:
                    name = "kernel_%s_%s_%s_%s" % (
                        record,
                        dur,
                        _SOURCE_SHORT[source],
                        recovery,
                    )
                    designs[name] = ("kernel", record, dur, source, recovery)
    for writer in ["dcfs", "dcfs-direct"]:
        for dur in ["normal", "sync"]:
            name = "%s_%s" % (writer.replace("-", "_"), dur)
            designs[name] = (writer, "mark", dur, "computed", "trust")
    return designs

# The cells: {name: (mode, regime, lazytime)}. Lazytime's cells are run
# for every design: no design passes every cell without it, so none could
# be picked by that. Noatime has no lazytime cell: with no stamp, nothing
# is time-dirty, and lazytime changes nothing.
ATIME_CELLS = {
    "%s_%s" % (mode, regime): (mode, regime, False)
    for mode in ["noatime", "relatime", "strictatime"]
    for regime in ["ext4", "xfs", "btrfs"]
}

ATIME_CELLS.update({
    "%s_%s_lazy" % (mode, regime): (mode, regime, True)
    for mode in ["relatime", "strictatime"]
    for regime in ["ext4", "xfs", "btrfs"]
})

def _quote(line):
    return "'" + line.replace("'", "'\\''") + "'"

def atime_cfg_lines(
        design,
        cell,
        phase = "any",
        policy = False,
        invariants = [],
        bounds = SURVEY_BOUNDS):
    """Returns the lines of one configuration of atime_matrix.tla.

    Args:
      design: (writer, record, dur, source, recovery).
      cell: (mode, regime, lazytime).
      phase: the sync point's phase, "any" for every interleaving.
      policy: whether this is the policy run.
      invariants: the properties the run checks, besides TypeOK, Observe
        and the bounds.
      bounds: the counters' bounds, in COUNTERS' order.

    Returns:
      The configuration's lines.
    """
    return _constant_lines(design, cell, phase, policy, bounds) + [
        "INIT Init",
        "NEXT Next",
        "CHECK_DEADLOCK FALSE",
        "INVARIANTS",
        "    TypeOK",
        "    Observe",
        "    FsyncsBounded",
        "    SpinsBounded",
        "    HeldBounded",
    ] + ["    " + name for name in invariants]

def _constant_lines(design, cell, phase, policy, bounds):
    writer, record, dur, source, recovery = design
    mode, regime, lazy = cell
    return [
        "CONSTANTS",
        "    Writer = \"%s\"" % writer,
        "    OpenRecord = \"%s\"" % record,
        "    OpenDur = \"%s\"" % dur,
        "    Source = \"%s\"" % source,
        "    RecAtime = \"%s\"" % recovery,
        "    Mode = \"%s\"" % mode,
        "    Regime = \"%s\"" % regime,
        "    Lazy = %s" % ("TRUE" if lazy else "FALSE"),
        "    Phase = \"%s\"" % phase,
        "    Policy = %s" % ("TRUE" if policy else "FALSE"),
        "    MaxFsyncs = %d" % bounds[0],
        "    MaxSpins = %d" % bounds[1],
        "    MaxWaits = %d" % bounds[2],
        "    MaxHeld = %d" % bounds[3],
    ] + (["    PolicyOf <- AtimePolicy"] if policy else [])

def atime_cfg(name, lines):
    """Declares a genrule writing the configuration `lines` to name.cfg."""
    native.genrule(
        name = name + "_cfg",
        outs = [name + ".cfg"],
        cmd = "printf '%%s\\n' %s >$@" % " ".join([
            _quote(line)
            for line in lines
        ]),
    )

def expected_lines(violated, maxima, states):
    """Returns the lines TLC must print for a recorded result."""
    return [
        "<<\"violated\", \"%s\">>" % prop
        for prop in violated
    ] + [
        "<<\"max\", \"%s\", %d>>" % (COUNTERS[i], maxima[i])
        for i in range(len(COUNTERS))
        if maxima[i] > 0
    ] + [
        "%d states generated, %d distinct states found, " % states +
        "0 states left on queue.",
    ]

def atime_run(name, spec, design, cell, result, phase = "any", policy = False):
    """Declares one configuration and its tlc_test.

    Args:
      name: the test's name, without "_test".
      spec: the module.
      design: (writer, record, dur, source, recovery).
      cell: (mode, regime, lazytime).
      result: None for a survey run (every property only recorded, the
        bounds the model's saturation), or (violated, maxima, states,
        reached): the properties TLC found violated (each one of
        PROPERTIES), the counters'
        maxima in COUNTERS' order, the states (generated, distinct) TLC
        prints last (the distinct ones give the resource class: "small"
        under SMALL_STATES) and the lines a reach witness printed.
      phase: the sync point's phase.
      policy: whether this is the policy run.
    """
    if result == None:
        lines = atime_cfg_lines(design, cell, phase, policy)
        output = []
        distinct = 0
    else:
        violated, maxima, states, reached = result
        for prop in violated:
            refusal = atime_property_refusal(name, prop, PROPERTIES)
            if refusal:
                fail(refusal)
        holding = [prop for prop in PROPERTIES if prop not in violated]
        bounds = (maxima[0], maxima[1], maxima[2], maxima[3])
        lines = atime_cfg_lines(design, cell, phase, policy, holding, bounds)
        distinct = states[1]
        output = expected_lines(violated, maxima, states) + reached
    atime_cfg(name, lines)
    tlc_test(
        name = name + "_test",
        resources = "small" if distinct < SMALL_STATES else "default",
        workers = 1,
        size = "small",
        timeout = "moderate",
        config = ":" + name + "_cfg",
        spec = spec,
        expect_output = output,
    )

# The other runs: {name: (design, cell, phase, policy)}.
#  - The sync point's phase against the kernel's writeback, for the "dcfs"
#    writers, in the cell where every read stamps: each prints that a
#    pending atime was applied at that phase (its reach witness).
#  - The policy (atime_matrix.tla's AtimePolicy), from a noatime mount and
#    from a strictatime one, remounted once to any other options; the
#    design constants are the start's (Policy ignores them).
ATIME_EXTRA = {
    "atime_phase_%s_%s" % (design, phase): (
        design,
        "strictatime_ext4",
        phase,
        False,
    )
    for design in ["dcfs_normal", "dcfs_direct_normal"]
    for phase in ["0", "90", "delayed"]
}

ATIME_EXTRA.update({
    "atime_policy_from_noatime_%s" % regime: (
        "kernel_mark_normal_fstat_trust",
        "noatime_" + regime,
        "any",
        True,
    )
    for regime in ["ext4", "xfs"]
})

ATIME_EXTRA.update({
    "atime_policy_from_strictatime_%s" % regime: (
        "dcfs_direct_normal",
        "strictatime_" + regime,
        "any",
        True,
    )
    for regime in ["ext4", "xfs"]
})

# The known bugs: {test name without "known_bug_" and "_test": (module in
# known_bugs/, the hook it replaces with Off, design, cell, the property
# expected violated)}. Each is put in a design and a cell where the
# property holds (ATIME_RESULTS).
ATIME_KNOWN_BUGS = {
    "atime_matrix_sync_not_durable": (
        "atime_matrix_sync_not_durable",
        "SyncDurable",
        "dcfs_direct_normal",
        "strictatime_ext4",
        "CrashSafe",
    ),
    "atime_matrix_sync_not_durable_backward": (
        "atime_matrix_sync_not_durable",
        "SyncDurable",
        "dcfs_direct_normal",
        "strictatime_ext4",
        "NoBackwardAtime",
    ),
    "atime_matrix_pending_without_row": (
        "atime_matrix_pending_without_row",
        "RecordsRow",
        "dcfs_direct_normal",
        "strictatime_ext4",
        "CleanNotBehind",
    ),
    "atime_matrix_sync_drops_pending": (
        "atime_matrix_sync_drops_pending",
        "SyncApplies",
        "dcfs_direct_normal",
        "strictatime_ext4",
        "BackingAgrees",
    ),
    "atime_matrix_sync_clears_held_mark": (
        "atime_matrix_sync_clears_held_mark",
        "SyncKeepsHeldMark",
        "kernel_mark_sync_none_trust",
        "strictatime_ext4",
        "AtimeEventuallyKnown",
    ),
    "atime_matrix_direct_without_onoatime": (
        "atime_matrix_direct_without_onoatime",
        "DirectNoatime",
        "dcfs_direct_normal",
        "strictatime_ext4",
        "NoAtimeSpinupBeforeExpiry",
    ),
    "atime_matrix_ignores_noatime": (
        "atime_matrix_ignores_noatime",
        "HonoursNoatime",
        "dcfs_direct_normal",
        "noatime_ext4",
        "NoAtimeOnlySpinup",
    ),
    "atime_matrix_ignores_noatime_flag": (
        "atime_matrix_ignores_noatime",
        "HonoursNoatime",
        "dcfs_direct_normal",
        "noatime_ext4",
        "KernelFlagsKept",
    ),
}

def atime_known_bugs(srcs):
    """Declares known_bug_<name>_test for each of ATIME_KNOWN_BUGS.

    Args:
      srcs: the modules the bug modules EXTEND (atime_matrix.tla).
    """
    designs = atime_designs()
    for name, bug in ATIME_KNOWN_BUGS.items():
        module, hook, design_name, cell_name, prop = bug
        constants = _constant_lines(
            designs[design_name],
            ATIME_CELLS[cell_name],
            "any",
            False,
            SURVEY_BOUNDS,
        )
        cfg = "known_bug_" + name
        atime_cfg(cfg, constants + ["    %s <- Off" % hook] + [
            "INIT Init",
            "NEXT Next",
            "CHECK_DEADLOCK FALSE",
            "INVARIANTS",
            "    TypeOK",
            "    " + prop,
        ])
        tlc_test(
            name = cfg + "_test",
            resources = "small",
            size = "small",
            timeout = "short",
            config = ":" + cfg + "_cfg",
            expect_violation = "Invariant %s is violated" % prop,
            spec = "known_bugs/%s.tla" % module,
            srcs = srcs,
        )

def _result(name, results, survey):
    if survey:
        return None
    refusal = atime_result_refusal(name, results)
    if refusal:
        fail(refusal)
    return results[name]

def atime_matrix(spec, results, survey = False):
    """Declares a test for every design in every cell, and ATIME_EXTRA's.

    Args:
      spec: the module (atime_matrix.tla).
      results: {test name without "_test": result} (atime_run's), one for
        every pair and every ATIME_EXTRA: a pair with none fails the build
        unless `survey`.
      survey: run every pair as a survey (no result needed).
    """
    designs = atime_designs()
    for design_name, design in designs.items():
        for cell_name, cell in ATIME_CELLS.items():
            name = "atime_%s_%s" % (design_name, cell_name)
            result = _result(name, results, survey)
            atime_run(name, spec, design, cell, result)
    for name, (design_name, cell_name, phase, policy) in ATIME_EXTRA.items():
        atime_run(
            name,
            spec,
            designs[design_name],
            ATIME_CELLS[cell_name],
            _result(name, results, survey),
            phase,
            policy,
        )
