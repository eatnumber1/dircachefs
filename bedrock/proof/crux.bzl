# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Running crux-llvm (a prebuilt test tool, fetched with a hash) on bitcode.

Two actions, both plain genrules so that the verdict is a build output Bazel
caches by its inputs: `crux_module` turns the linked bitcode into the module
crux-llvm reads, and `crux_run` runs the tool on it. The verdict is read, and
judged, by verdict_main.cc.
"""

CRUX = "@crux_llvm//:crux-llvm-0.12-ubuntu-24.04-X64"
Z3 = "@z3_prebuilt//:z3-4.15.2-x64-glibc-2.39/bin/z3"

# What crux-llvm 0.12 runs on: its release has a Linux x86-64 binary only.
TARGETS = select({
    "@platforms//cpu:x86_64": [],
    "//conditions:default": ["@platforms//:incompatible"],
})

# crux's flags: -x (no counterexample executables, which cannot be built in
# the sandbox), --path-sat (drop paths no input takes), --path-strategy
# (crux_run says which), --lax-pointers (allow an order comparison of two
# pointers), --skip-report (no HTML report: nobody reads it, what failed is in
# the text, and with many goals under many assumptions it takes gigabytes and
# most of the time), and its own clocks set so far off that they never decide: a
# run ends by its verdict or by the `timeout -s KILL` below, which makes the run
# red.
_FLAGS = ("-x --path-sat --path-strategy=%s --lax-pointers " +
          "--skip-report --timeout=1000000 --goal-timeout=1000000")

# What the module must keep of the linked bitcode: what `main` reaches, the
# variant's dispatchers and the aliases of constructors and destructors that
# llvm-extract does not follow, and the stubs' own state (stubs.cc names them
# proof_).
_EXTRACT = ("--recursive --keep-const-init --func=main --rglob=proof_.* " +
            "--rfunc=proof_.* --rfunc=_ZNSt3__116__variant_detail.* " +
            "--rfunc=_ZN4absl.*StatusBuilder3Rep[CD]2.* " +
            "--ralias=_ZN4absl.*StatusBuilder3Rep[CD]1.* " +
            "--rfunc=_ZNSt3__112basic_string.*D2Ev " +
            "--ralias=_ZNSt3__112basic_string.*D1Ev")

# Of the text of the module: the "align" operand bundles of llvm.assume that
# crux-llvm's reader does not read are dropped (an assumption less, so a
# weaker proof), a struct that a function returns in registers starts as undef,
# any value, where LLVM starts it, or one field, as poison, which crux-llvm
# refuses to touch (a field that is then never set stays unknown, and a check of
# it is disproved), an empty asm that hands back its operand (absl's barrier
# against an optimization) is that operand,
# and a copy of a length that is a value goes to the stubs' loop (stubs.cc, 5).
_REWRITE = ("-e 's/(insertvalue \\{[^}]*\\}) poison,/\\1 undef,/' " +
            "-e 's/(insertvalue \\{[^}]*\\} \\{[^}]*)" +
            " poison( \\})/\\1 undef\\2/' " +
            "-e '/(= (insertelement|shufflevector)|^ .*call) /" +
            "s/\\bpoison\\b/undef/g' " +
            "-e 's/call noundef (i[0-9]+) asm \"\", \"=r,0,[^\"]*\"" +
            "\\(i[0-9]+ (%[A-Za-z0-9_.]+)\\).*/or \\1 \\2, 0/' " +
            "-e 's/= tail or /= or /' " +
            "-e 's/ \\[ \"align\"\\([^)]*\\) \\]//' " +
            "-e 's/call void @llvm\\.(memmove|memcpy)\\.p0\\.p0\\.i64\\(ptr " +
            "([^%,]*)(%[A-Za-z0-9_.]+|null), ptr " +
            "([^%,]*)(%[A-Za-z0-9_.]+|null), " +
            "i64 (%[A-Za-z0-9_.]+), i1 (false|true)\\)/" +
            "call void @proof_\\1_n(ptr \\3, ptr \\5, i64 \\6)/'")

# The C library's syscall takes any arguments, which crux-llvm 0.12 cannot read
# in a function of ours: its call for setgroups (116 on x86-64, <sys/syscall.h>)
# is one of a function with those of that call (credential_stubs.cc).
SETGROUPS_REWRITE = ("-e 's/call i64 \\(i64, \\.\\.\\.\\) @syscall\\(" +
                     "i64 noundef 116, /call i64 @proof_setgroups(/' ")

# What LLVM 23 writes and crux-llvm 0.12 refuses, as LLVM 22 wrote it: ptrtoaddr
# is ptrtoint, the same number (what ptrtoint does besides, exposing the
# pointer, only takes assumptions from the optimizer), an exchange of a pointer
# is one of its 64 bits, a "nonnull" operand bundle of llvm.assume is dropped as
# an "align" one is, and the module's asm, which crux-llvm skips, is not said to
# be of a processor. A form that these do not match stays as it is, and
# crux-llvm refuses the module.
_FROM_LLVM_23 = ("-e 's/^(  %[A-Za-z0-9_.]+) = ptrtoaddr ptr /" +
                 "\\1 = ptrtoint ptr /' " +
                 "-e 's/^  %([A-Za-z0-9_.]+) = atomicrmw xchg ptr (.*), ptr " +
                 "([^ ]+) ([a-z_]+), align 8(, .*)?$$/" +
                 "  %proof_in.\\1 = ptrtoint ptr \\3 to i64\\n" +
                 "  %proof_out.\\1 = atomicrmw xchg ptr \\2, i64 " +
                 "%proof_in.\\1 \\4, align 8\\n" +
                 "  %\\1 = inttoptr i64 %proof_out.\\1 to ptr/' " +
                 "-e 's/ \\[ \"nonnull\"\\([^)]*\\) \\]//' " +
                 "-e 's/^module asm\\([^\"]*\"[^\"]*\"(, [a-z_]+: \"[^\"]*\")*" +
                 "\\)$$/module asm/'")

def crux_module(
        name,
        bc,
        extract = True,
        rewrite = "",
        ready = False,
        library = None):
    """The module crux-llvm reads, from the bitcode `bc`.

    Unless `extract` is false: for bitcode that has only what is needed already
    (bitcode.bzl, only_needed). `rewrite` is what sed does to its text besides
    _REWRITE. With `ready` it does neither, only what LLVM 23 needs: for a
    module that is made for crux-llvm in another way. `library` is bitcode of
    which what `bc` needs is linked with it. Last, the record of LLVM
    23 that crux-llvm 0.12 refuses is hidden from it (guid_list.h).
    """
    cut = ("$(location @dcfs_llvm//:bin/llvm-extract) " + _EXTRACT + " -o - ")
    read = "$(location @dcfs_llvm//:bin/llvm-dis) -o - "
    bitcode = "$(location " + bc + ")"
    if library:
        if extract:
            fail("%s: a module with a library is not cut" % name)
        read = ("$(location @dcfs_llvm//:bin/llvm-link) --only-needed -o - " +
                bitcode + " $(location " + library + ") | " + read)
        bitcode = ""
    native.genrule(
        name = name,
        srcs = [
            bc,
        ] + ([library] if library else []) + [
            "@dcfs_llvm//:bin",
            "@dcfs_llvm//:lib",
            "@dcfs_llvm//:bin/llvm-dis",
            "@dcfs_llvm//:bin/llvm-as",
            "@dcfs_llvm//:bin/llvm-extract",
            "@dcfs_llvm//:bin/llvm-link",
        ],
        outs = [name + ".bc"],
        cmd = ((cut + bitcode + " | " + read if extract else read + bitcode) +
               " | " +
               "sed -E " + ("" if ready else rewrite + _REWRITE + " ") +
               _FROM_LLVM_23 + " | " +
               "$(location @dcfs_llvm//:bin/llvm-as) -o $@.llvm23 && " +
               "$(location //bedrock/proof:guid_list_main) $@.llvm23 $@"),
        tools = ["//bedrock/proof:guid_list_main"],
        target_compatible_with = TARGETS,
    )

# Runs argv[2:], and writes to the file argv[1] how much memory and CPU time
# the run took: a report for the note, in an output no test reads (it differs
# from run to run, so it must not be in the verdict's).
_MEASURE = ("import resource, subprocess, sys, time; t = time.monotonic(); " +
            "p = subprocess.run(sys.argv[2:]); " +
            "r = resource.getrusage(resource.RUSAGE_CHILDREN); " +
            "open(sys.argv[1], \"w\").write(\"maxrss_kb %d user_s %.1f " +
            "wall_s %.1f\\n\" % (r.ru_maxrss, r.ru_utime, " +
            "time.monotonic() - t)); sys.exit(p.returncode)")

def heap_name(config):
    """What the names of heap_canaries (proofs.bzl) of `config` start with."""
    if not config:
        return "heap"
    return config.split(":")[-1].split("/")[-1].replace(".", "_") + "_heap"

def _check_heap_canaries(name, config):
    if "/" in config:
        # Two of one name in two packages would share their canaries' names.
        fail("%s: %s is not of this package; fix: name a file of it" %
             (name, config))

    # The file's own canaries are made while there are none.
    own = heap_name(config)
    if name.startswith(own + "_"):
        return
    canaries = [
        "%s_%s_outside%s_canary_test" % (own, access, length)
        for access in ["read", "write"]
        for length in ["", "_any_length"]
    ]
    missing = [test for test in canaries if not native.existing_rule(test)]
    if missing:
        fail(("%s: nothing shows that crux with %s finds an access outside " +
              "an allocation (there is no %s); fix: above it in this " +
              "package, call heap_canaries(config = \"%s\")") %
             (name, config, ", ".join(missing), config))

def crux_run(
        name,
        module,
        limit = 900,
        keep = None,
        strategy = "split-dfs",
        config = None,
        stop_at_first = False,
        entry = None,
        tags = []):
    """The output of crux-llvm on `module`, then "exit N" and the clock.

    With `keep` (what a canary's verdict names: "memory" for the error of a read
    outside an allocation, "memory-store" for a write's) the output is cut to
    the lines the verdict reads (verdict_main keep): a run that prints its whole
    memory for each find wrote 36 MB, which every new run stores in the caches.
    The status of the genrule is the tool's, as without it.

    `strategy` is crux's --path-strategy: split-dfs keeps paths apart (merged,
    the dispatch of the decoder's variant cannot be resolved); always-merge
    joins them, for a function whose every call has several answers.

    `config` is the label of a file of crux's settings, given in place of
    --lax-pointers, which would set the rules of memory back. It says for each
    rule what a proof with it no longer shows. Not lax-loads-and-stores: with
    it crux finds no read outside an allocation. The package must have the
    heap_canaries (proofs.bzl) of the file, above this.

    `stop_at_first` ends the run at the first goal that is disproved: a run
    that is to find something need not find it on every path, which costs
    seconds for each. `tags` are the genrule's.

    `entry` is the symbol of the function that crux runs, for main.
    """
    if config:
        _check_heap_canaries(name, config)
    flags = _FLAGS % strategy
    if stop_at_first:
        flags += " --fail-fast"
    if config:
        flags = flags.replace(
            "--lax-pointers",
            "--config=$$PWD/$(location " + config + ")",
        )
    if entry:
        flags += " --entry-point=" + entry
    run = ("(export PATH=" +
           "$$(dirname $$PWD/$(location @dcfs_llvm//:bin/llvm-link)):" +
           "$$(dirname $$PWD/$(location " + Z3 + ")):$$PATH; " +
           "export BLDDIR=$$PWD/crux-build; mkdir -p $$BLDDIR; " +
           "python3 -c '" + _MEASURE + "' $$PWD/$(location " + name +
           ".measure) timeout -s KILL " + str(limit) +
           " $$PWD/$(location " + CRUX +
           "/bin/crux-llvm) --solver=z3 --no-compile " + flags +
           " $$PWD/$(location " + module + ") || rc=$$?; " +
           "echo exit $${rc:-0}; test $${rc:-0} -lt 128)")
    out = "OUT=$$PWD/$(location " + name + ".txt); "
    cmd = out + run + " > $$OUT 2>&1"
    if keep:
        # The whole output goes beside the kept one, in the sandbox, where no
        # rule declares it.
        cmd = (out + run + " > $$OUT.full 2>&1; status=$$?; " +
               "$(location //bedrock/proof:verdict_keep) keep " +
               "$$OUT.full " + keep + " > $$OUT; exit $$status")
    native.genrule(
        name = name,
        testonly = 1 if keep else None,
        tools = ["//bedrock/proof:verdict_keep"] if keep else [],
        srcs = [
            module,
            "@crux_llvm//:all",
            CRUX + "/bin/crux-llvm",
            Z3,
            "@dcfs_llvm//:bin",
            "@dcfs_llvm//:lib",
            "@dcfs_llvm//:bin/llvm-link",
        ] + ([config] if config else []),
        outs = [name + ".txt", name + ".measure"],
        tags = tags,
        cmd = cmd,
        target_compatible_with = TARGETS,
    )
