# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The proofs of dcfs's functions, and their canaries.

`call_proof` makes, for a function of dcfs that makes system calls: a library of
its harness (testonly) over the stubs of the calls (io_stubs.cc), its bitcode
(bitcode.bzl), the module crux-llvm reads, crux-llvm's output, with the paths
merged, and a test (verdict_test.cc) that is green only if that output says
"Valid" with every goal proved. A canary does the same with a copy of a source
that has one planted break, and a test that is green only if the tool finds
it. A tool that stops finding things turns the canary red.

If a proof takes gigabytes or minutes, look in its stubs for a write to a place
that was chosen as a value (`c ? a : b`): crux does not know that place, and
compares each later read with it. Find the place by branches, as PlaceOf of
names_ghost.h does: that took make_dir_on_nfs from 19 GB and 279 s to 0.6 GB and
34 s (2027-01-02).
"""

load("@bedrock//bedrock/proof:bitcode.bzl", "NOT_BUILT_NATIVELY", "bitcode", "replaced_names")
load("@bedrock//bedrock/proof:crux.bzl", "crux_module", "crux_run", "heap_name", "reached_by_any", "reached_lines")
load("@bedrock//bedrock/proof:proved_test.bzl", "ERRNOS_NOT_INLINED", "body_checks", "entry_of")
load("@bedrock//bedrock/proof:verdict_test.bzl", "plant_source", "verdict_test")
load("@rules_cc//cc:defs.bzl", "cc_library")
load("//test/qemu:cc_test.bzl", "cc_test")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

# What gives an error its text, which status.cc calls itself: `not_inlined` of a
# proof that links error_text_stubs. (replaced_names.txt has it.)
ERROR_TEXT_NOT_INLINED = [
    "_ZN4absl12lts_202608176Status21MakeRepFromStringViewEmNSt3__117basic_" +
    "string_viewIcNS2_11char_traitsIcEEEENS2_15source_locationE",
]

def _kept(what):
    # crux prints its whole memory for each such find (crux_run's `keep`).
    return what if what in ["memory", "memory-store"] else None

def _library_of(file):
    """The library of //dcfs that compiles `file`.

    It has the name of its file, but for DirCacheFS, whose methods are in
    several (dir_cache_fs_reads.cc, ...).
    """
    name = file.rsplit(".")[0]
    if name.startswith("dir_cache_fs_"):
        name = "dir_cache_fs"
    return "//dcfs:" + name

# What the harness of a function that makes system calls needs.
_DCFS_DEPS = [
    "//dcfs:as_caller",
    "//dcfs:backing",
    "@bedrock//bedrock:capability_set",
    "@bedrock//bedrock:credentials",
    "@fusewire//fusewire:init_choice",
    "@bedrock//bedrock:syscalls",
    "@absl//absl/status",
    "@absl//absl/status:statusor",
]

# The ends that a proof is asked for (bedrock/proof/reached_end.h).
_ENDS = ["vacuity-accept", "vacuity-refuse"]

# The harnesses that choose some of their values where they look for an end: one
# way to it is enough, and crux finds it sooner. The proof is of all values, so
# it is not asked in the same run. (vacuity_blocks_test: no other does so.)
NARROWED_FOR_THEIR_ENDS = [
    "proof_only/harness_hidden_step.cc",
    "proof_only/harness_link.cc",
    "proof_only/harness_make.cc",
    "proof_only/harness_rename.cc",
    "proof_only/harness_setattr.cc",
    "proof_only/harness_xattr_request.cc",
]

def call_run(
        name,
        source,
        defines = [],
        stubs = [],
        plants = [],
        keep = None,
        last = [],
        not_inlined = [],
        config = None,
        rewrite = [],
        flags = [],
        base_deps = _DCFS_DEPS,
        deps = [],
        asserts = True,
        strategy = "always-merge",
        stop_at_first = False,
        test = None,
        ends = False,
        lines = False,
        line_ends = []):
    """One run of crux on `source`: its main, or the body of `test`.

    With `ends` it is also asked whether its main comes to each of _ENDS
    (proof_only/ends_stubs.cc), which the verdict then has to name.

    `test` is the "Suite.Name" of a PROVED_TEST or a PROOF. With `lines` there
    is a second run, NAME_lines (bedrock's reached_lines): NAME_lines.txt says
    which lines of dcfs the first one reaches, in a run that comes back or that
    calls one of `line_ends`, functions of the harness by their symbols.
    """
    if test:
        defines = defines + ["BEDROCK_PROOF"]
        stubs = stubs + ["@bedrock//bedrock/proof:proved_test_stubs"]
    if ends:
        defines = defines + ["VACUITY_ACCEPT", "VACUITY_REFUSE"]
        last = last + [Label(":ends_stubs")]
    cc_library(
        name = name + "_lib",
        srcs = [source],
        local_defines = defines,
        deps = [
            Label(":io_ghost"),
            "@llvm-raw//:c++_proof",
        ] + base_deps + deps,
        tags = NOT_BUILT_NATIVELY,
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    builds = {"_bc": []} | ({"_lines_bc": ["-gline-tables-only"]} if lines else {})
    for suffix, more_flags in builds.items():
        bitcode(
            name = name + suffix,
            dep = ":" + name + "_lib",
            overrides = ["@bedrock//bedrock/proof:stubs", Label(":io_stubs")] + stubs,
            only_needed = True,
            # Over the stubs' ProducedErrnoToStatus, which has no errno.
            last = [
                "@bedrock//bedrock/proof:errno_stubs",
                Label(":errno_code_stub"),
                Label(":status_text_stub"),
            ] + last,
            not_inlined = not_inlined + ERRNOS_NOT_INLINED,
            asserts = asserts,
            flags = flags + more_flags,
            plants = plants,
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
    crux_module(
        name + "_module",
        ":" + name + "_bc",
        extract = False,
        rewrite = rewrite,
    )
    crux_run(
        name + "_crux",
        ":" + name + "_module",
        keep = keep,
        strategy = strategy,
        config = config,
        stop_at_first = stop_at_first,
        entry = entry_of(test) if test else "proof_with_ends" if ends else None,
    )
    if lines:
        reached_lines(
            name + "_lines",
            ":" + name + "_lines_bc",
            files = "dcfs/",
            ends = line_ends,
            rewrite = rewrite,
            strategy = strategy,
            config = config,
            entry = entry_of(test) if test else None,
        )

def lines_of_proofs(name):
    """NAME.txt: the lines of dcfs that the proofs above it run, with `lines`.

    CI's coverage job and the history gate add them to what the tests cover
    (docs/coverage.md, "The lines that proofs run").
    """
    reached_by_any(
        name = name,
        reports = sorted([
            ":" + rule
            for rule, attributes in native.existing_rules().items()
            if rule.endswith("_lines") and attributes["kind"] == "run_program"
        ]),
    )

def _proved_header(path):
    return ["PROVED_HEADER=\\\"%s\\\"" % path]

def _part(part, parts):
    """The defines of run `part` of `parts` (part.h)."""
    return ["PART=%d" % part, "PARTS=%d" % parts] if parts > 1 else []

def _part_name(name, part):
    return name if part == 0 else "%s_part_%d" % (name, part)

def call_proof(
        name,
        source,
        plants,
        src,
        defines = [],
        plant_defines = [],
        needs_all = [],
        stubs = [],
        replaced = [],
        last = [],
        not_inlined = [],
        config = None,
        rewrite = [],
        flags = [],
        asserts = True,
        strategy = "always-merge",
        stop_at_first = False,
        comes_back = True,
        parts = 1,
        shown_in = {},
        deps = [],
        test = None,
        sometimes = [],
        lines = False,
        line_ends = []):
    """A function that makes system calls, proved as it is (`source` says what).

    Tests: `NAME_proof_test`, green only if crux also finds in that run an
    answer that is OK and one that is an error, which the checks
    "vacuity-accept" and "vacuity-refuse" of `source` are for; and for each of
    `plants`, a break in `src` (a file of //dcfs; `source` includes a header as
    PROVED_HEADER) that crux must find: its name, what the disproved
    check is named, the text, what is put in its place and, if it is in another
    file than `src`, that file (one that is not a header); and
    `NAME_replaced_names_test`: the stubs replace of dcfs's code what
    replaced_names.txt and the engine's stubs_replaced_names.txt say, and
    nothing else.

    Three kinds are asked for the two answers in runs of their own, and have
    NAME_vacuity_accept_test and NAME_vacuity_refuse_test: a proof whose paths
    crux keeps apart (`strategy`), as it asks each path and finds the answer on
    many, for seconds each; one of NARROWED_FOR_THEIR_ENDS; and, without
    `comes_back`, one of a function that ends the program, so that the main of
    `source`, after which the answers are asked for, has no end.

    `plant_defines` are more of the canaries, for a `source` that can take less
    of the states: a canary only has to find one. Those of `needs_all` are run
    without them, as the break shows only in a state that they leave out.

    `stubs` are the libraries linked over dcfs's beside io_stubs, and `replaced`
    the symbols that those define. `last` are the ones that replace a stub of
    stubs.cc or io_stubs.cc. `not_inlined` are those of `replaced` that dcfs's
    own file calls (bitcode.bzl), or ERROR_TEXT_NOT_INLINED. `config` is crux_run's and `rewrite`
    crux_module's (crux.bzl); `flags` are more of the compiler's (bitcode.bzl).
    `deps` are what `source` needs beside what every
    one does.

    Without `asserts` the code is a release's, with NDEBUG (bitcode.bzl): for a
    function that uses absl's B-tree, whose asserts mask pointers, which crux
    cannot do.

    `strategy` is crux_run's: split-dfs for a variant that crux cannot destroy
    unless it knows what is in it. With `stop_at_first` the canaries and the
    vacuity runs end at their first find, which must then be the one named.

    With `parts` the cases of `source` are proved in that many runs, for what a
    case costs crux grows with the cases before it. `source` asks
    IsOfPart<PART, PARTS> (part.h) at each case, so that each is in one of the
    runs. NAME_proof_test is of run 0, NAME_part_1_proof_test of run 1, and so
    on. Each has to come to both answers, and is red if it has no case. A canary
    needs one of the runs: run 0, or what `shown_in` says for the name of the
    plant.

    `test` is the "Suite.Name" of a PROVED_TEST or a PROOF of `source`
    (bedrock/proof/proved_test.h), a test that is built here a second time; its
    checks are named by their text, and each of `sometimes`, the text of its
    SOMETIMES, takes the place of the two vacuity tests. The cc_test of `source`
    depends on NAME_named (bedrock's proved_test.bzl, body_checks).

    With `lines` the lines of dcfs that the proof runs count as covered, though
    no test runs them (docs/coverage.md, "The lines that proofs run"). For a
    proof that took the place of a test which alone ran some line. A list: of
    these of its `parts` alone.
    """
    for function in not_inlined:
        # A misspelt one is ignored by clang; replaced_names checks `replaced`.
        if function not in replaced + ERROR_TEXT_NOT_INLINED:
            fail("%s: %s is in not_inlined, not in replaced" % (name, function))
    if test and not sometimes:
        fail("no `sometimes`: nothing says that the checks are reached")
    header = src.endswith(".h")
    as_it_is = defines
    if header:
        as_it_is = defines + _proved_header("dcfs/" + src)
    if test and parts > 1:
        fail("%s: `parts` is for a list of cases, not for the body of a test" %
             name)
    for shown in list(shown_in) + needs_all:
        if shown not in [plant[0] for plant in plants]:
            fail("%s: %s is in shown_in or needs_all, not in plants" %
                 (name, shown))
    proved = "merged" if strategy == "always-merge" else "valid"
    ends = (not test and comes_back and strategy == "always-merge" and
            source not in NARROWED_FOR_THEIR_ENDS)
    for part in range(parts):
        run = _part_name(name, part)
        call_run(
            run,
            source,
            as_it_is + _part(part, parts),
            stubs,
            last = last,
            not_inlined = not_inlined,
            config = config,
            rewrite = rewrite,
            flags = flags,
            deps = deps,
            asserts = asserts,
            strategy = strategy,
            test = test,
            ends = ends,
            lines = part in lines if type(lines) == type([]) else lines,
            line_ends = line_ends,
        )
        verdict_test(
            run + "_proof_test",
            run,
            [proved] + (_ENDS if ends else []),
        )
    replaced_names(name + "_replaced", ":" + name + "_bc")
    cc_test(
        name = name + "_replaced_names_test",
        size = "small",
        timeout = "short",
        data = [
            ":" + name + "_replaced.txt",
            "replaced_names.txt",
            "@bedrock//bedrock/proof:stubs_replaced_names.txt",
        ],
        env = {
            "BESIDE": " ".join(replaced + ([] if test else ["main"])),
            "MAYBE": " ".join(ERRNOS_NOT_INLINED),
            "REPLACED": "$(rootpath :%s_replaced.txt)" % name,
            "WRITTEN": "$(rootpath replaced_names.txt) " +
                       "$(rootpath @bedrock//bedrock/proof:stubs_replaced_names.txt)",
        },
        deps = [":replaced_names_test_lib"],
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
    if test:
        run = name + "_vacuity"
        call_run(
            run,
            source,
            defines + ["VACUITY"],
            stubs,
            last = last,
            not_inlined = not_inlined,
            config = config,
            rewrite = rewrite,
            flags = flags,
            deps = deps,
            asserts = asserts,
            strategy = strategy,
            test = test,
        )
        body_checks(
            name,
            test,
            ":%s_lib" % run,
            sometimes,
            visibility = ["//dcfs:__pkg__"],
        )
        for i, condition in enumerate(sometimes):
            verdict_test(
                "%s_%d_test" % (run, i),
                run,
                ["found", "'sometimes %s'" % condition],
            )
    for part, side in [
        (part, side)
        for part in range(parts)
        for side in ["accept", "refuse"]
        if not test and not ends
    ]:
        run = "%s_vacuity_%s" % (_part_name(name, part), side)
        call_run(
            run,
            source,
            as_it_is + ["VACUITY_" + side.upper()] +
            _part(part, parts),
            stubs,
            last = last,
            not_inlined = not_inlined,
            config = config,
            rewrite = rewrite,
            flags = flags,
            deps = deps,
            asserts = asserts,
            strategy = strategy,
            stop_at_first = stop_at_first,
        )
        verdict_test(run + "_test", run, ["found", "vacuity-" + side])
    for fields in plants:
        plant, what, old, new = fields[:4]
        planted = fields[4] if len(fields) > 4 else src
        run = "%s_plant_%s" % (name, plant)
        plant_source(
            name = run + "_plant",
            src = "//dcfs:" + planted,
            substitutions = {old: new},
        )
        plant_lib = [":" + run + "_plant_lib"]
        cc_library(
            name = run + "_plant_lib",
            srcs = [] if header else [":" + run + "_plant"],
            textual_hdrs = [":" + run + "_plant"] if header else [],
            deps = [_library_of(planted)],
            # The file that it is a copy of is checked in its own library, whose
            # deps are not known here.
            features = ["-layering_check"],
            tags = NOT_BUILT_NATIVELY,
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
        narrowed = [] if plant in needs_all else plant_defines
        call_run(
            run,
            source,
            defines + narrowed + (_proved_header(
                native.package_name() + "/" + run + "_plant.cc",
            ) if header else []) + _part(shown_in.get(plant, 0), parts),
            stubs,
            [] if header else plant_lib,
            # A run that prints its whole memory for each find keeps the lines
            # the verdict reads (crux_run).
            keep = _kept(what),
            last = last,
            not_inlined = not_inlined,
            config = config,
            rewrite = rewrite,
            flags = flags,
            deps = deps + (plant_lib if header else []),
            asserts = asserts,
            strategy = strategy,
            stop_at_first = stop_at_first,
            test = test,
        )
        verdict_test(run + "_canary_test", run, ["found", what])

def outside_plants(name, src, dep, plants, **run):
    """Canaries of a call_proof for breaks in a file outside //dcfs.

    `src` is the file, `dep` its library, `plants` are as call_proof's, and
    `run` is what call_run needs to run the proof.
    """
    for plant, what, old, new in plants:
        own = "%s_plant_%s" % (name, plant)
        plant_source(
            name = own + "_plant",
            src = src,
            substitutions = {old: new},
        )
        cc_library(
            name = own + "_plant_lib",
            srcs = [":" + own + "_plant"],
            deps = [dep],
            # The file that it is a copy of is checked in its own library, whose
            # deps are not known here.
            features = ["-layering_check"],
            tags = NOT_BUILT_NATIVELY,
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
        call_run(
            name = own,
            plants = [":" + own + "_plant_lib"],
            keep = _kept(what),
            **run
        )
        verdict_test(own + "_canary_test", own, ["found", what])

def heap_canaries(config = None):
    """That crux with `config` (crux_run's) finds an access after an allocation.

    A proof whose `config` has none does not load (crux_run); config = None is
    for the flags of the proofs without one. (proof_only/harness_heap.cc) They
    are the package's whose proof has the file, and what they are made of is
    this one's.
    """
    name = heap_name(config)
    harness = Label(":proof_only/harness_heap.cc")
    for length, define in [("", []), ("_any_length", ["ANY_LENGTH"])]:
        inside = name + "_read_inside" + length
        call_run(
            inside,
            harness,
            define,
            config = config,
            base_deps = [],
        )
        verdict_test(inside + "_proof_test", inside, ["merged"])
        for access, what in [("read", "memory"), ("write", "memory-store")]:
            outside = name + "_" + access + "_outside" + length
            call_run(
                outside,
                harness,
                define + [access.upper() + "_OUTSIDE"],
                keep = what,
                config = config,
                base_deps = [],
            )
            verdict_test(outside + "_canary_test", outside, ["found", what])
