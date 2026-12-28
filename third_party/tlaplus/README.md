# TLA+ tools (pinned)

Why: `//formal` checks the TLA+ model of dcfs's write-through protocol
with the TLC model checker (`formal/README.md`). TLC is a Java program
shipped as one jar; it runs on the host (it needs neither root nor kernel
control) on a hermetic JDK, never the host's.

What is here:

- `tlc.bzl`: the `tlc_test` rule. A build action (mnemonic `Tlc`) copies the
  specification's modules and configuration into a scratch directory, runs TLC
  and keeps its output and exit status; the test reads them, and passes if
  TLC found no error and left no state unchecked, or, with
  `expect_violation`, if TLC reports exactly that violation (exit status 12
  or 13 and the given text), or, with `expect_deadlock`, if TLC reports a deadlock (exit status 11 and its
  message; only there). Any other outcome fails, a parse error (exit status
  150 and up) included.
  With `coverage` (a committed report of `ACTION COUNT` lines) and
  `tlc_args = ["-coverage", "1"]`, it also fails if an action the report
  shows taken is taken by no step in this run (step 12.12a).
  With `expect_output`, it also fails unless each of its lines is a whole
  line of TLC's output, whatever the outcome (step 25.28g: a model's
  `PrintT` of a maximum or of a property it found violated; TLC 1.7.4 has
  no `POSTCONDITION`).
  Every `tlc_test` names a resource class (`resources = "small"`,
  `"default"` or `"largest"`; `TLC_CLASSES` in `tlc.bzl`) that fixes
  TLC's `-workers`, the JVM's `-XX:ParallelGCThreads` and `-Xmx`, and the
  CPUs and memory Bazel schedules the action by; a missing or unknown class
  fails the build (step 12.25).
- `run/TlcRun.java` is the action's program (target `:tlc_run`). It stops a
  TLC that takes longer than the test's `timeout`. It fails, so that Bazel
  keeps nothing, when TLC was stopped, was killed or could not run. No program
  of ours but this one, and the mended class below, is among the action's
  inputs, so a model runs again only when it, its configuration, TLC, the JDK
  or one of the two changes (`testonly/tlc_classes_test.bzl` holds the list). `bazel build` of a
  `tlc_test` runs its model, too. `--nocache_test_results` repeats only the
  verdict; `--modify_execution_info=Tlc=+no-cache` runs TLC itself again.
- `tools/tlc_test_main.cc` is the program every `tlc_test` runs, with the
  options file the rule writes; `tools/tlc_test_runner.h` is its verdict.
- `overrides/tlc2/overrides/TLCOverrides.java` and the `tlc_overrides_jar`
  rule (in `tlc.bzl`; target `:tlc_overrides`): the registry of Java
  operator overrides TLC loads, compiled with the pinned JDK. Trace
  validation (`formal/Trace.tla`, `formal/trace.bzl`) puts it first on the
  class path, ahead of the CommunityModules jar. Why: TLC loads the class
  `tlc2.overrides.TLCOverrides` and every override it lists; the
  CommunityModules jar's own registry lists all of its modules', and its
  `FiniteSetsExt` override refers to `tlc2.value.impl.KSubsetValue`, which
  exists only in TLC's 1.8.0 line, so TLC 1.7.4 stops with a
  `NoClassDefFoundError` as soon as it loads it (every CommunityModules
  release tried back to 2021 does this: the modules track TLC's main
  branch). The registry here lists only what trace validation uses:
  `IOUtils` (environment variables), `Json` (`ndJsonDeserialize`) and
  `SequencesExt`.

- `patches/tlc2/util/StatePoolWriter.java` and the target `:tlc_patches`: a
  class of TLC 1.7.4 with one defect mended, put before `tla2tools.jar` on the
  class path of every `tlc_test`. A queue of more than 8192 states goes to disk
  by a thread that, in 1.7.4, ends for good if it is woken with nothing to
  write, which `Object.wait` allows at any time; the next worker to need the
  disk then waits for it for ever ([TLC's issue 1403][1403], mended on its main
  branch only). `nfs_removal_mount_stays_test` stopped so on 2026-12-26, with
  24,182 states on its queue. A larger buffer is no mend: with one of 262,144
  states 24 of the 1366 tests ran out of heap. Trace validation does not
  take the class: a trace's queue is a few states. Delete it with the first
  stable release that has the mend. `//tools:tlc_patches_test`
  wakes the thread so.

[1403]: https://github.com/tlaplus/tlaplus/issues/1403

- `tla_java_tool` (in `tlc.bzl`) and `sany/SanyDump.java` (target
  `:sany_dump`, step 12.27a): a Java program compiled against the pinned
  `tla2tools.jar` with the pinned JDK, run from a test's runfiles. SanyDump
  prints one XML document for a module and its `.cfg` files: SANY's semantic
  tree, exported by SANY's own `XMLExporter` code, and what TLC's own
  `ModelConfig` reads from each configuration (names with their lines).
  `formal/spec_check` reads it. `XMLExporter.main` is not used: it validates
  its output against `http://tla.msr-inria.inria.fr/tlaps/sany.xsd`, which it
  fetches and a hermetic test cannot. Its exit status is 1 when SANY or the
  configuration reader rejects the input (the reason is on stderr). SANY
  unpacks the standard modules into `java.io.tmpdir` (`TMPDIR`), so
  concurrent runs need directories of their own.

- `apalache.bzl`: the `apalache_test` rule, one check of Apalache, a second
  checker of TLA+ (`formal/README.md`, "The proofs by induction"). Its action
  (mnemonic `Apalache`) is `run/TlcRun.java` with another command, and
  `tools/apalache_test_runner.h` the verdict. Apalache's jar holds a native
  Z3, which loads the pinned toolchain's libstdc++ and libgcc_s
  (`@dcfs_llvm//:runtime_libs`) and the host's glibc, as the JDK does.

## Pins

All are declared in `MODULE.bazel`.

- **tla2tools.jar** v1.7.4, the latest stable release as of 2026-10-05
  (v1.8.0 is a rolling pre-release whose asset is replaced in place, so
  it cannot be pinned by hash).
  - URL: `https://github.com/tlaplus/tlaplus/releases/download/v1.7.4/tla2tools.jar`
  - sha256: `936a262061c914694dfd669a543be24573c45d5aa0ff20a8b96b23d01e050e88`
    (downloaded twice and hashed; GitHub publishes no digest for it).
  - Repository: `@tla2tools` (`http_file`); the jar is `@tla2tools//file`.
- **JDK**: rules_java's remote JDK 21 (Azul Zulu, pinned with a sha256 by
  rules_java itself), `@remotejdk21_linux//:jdk`, through `bazel_dep(name =
  "rules_java")` and its `toolchains` extension. `tlc_test` names it
  directly rather than going through Java toolchain resolution, whose
  default runtime (`--java_runtime_version=local_jdk`) is the host's JDK.
  Linux x86_64 only, like the rest of the build.

- **CommunityModules** (with dependencies) release 202610040242, the latest
  as of 2026-10-06. It runs on TLC 1.7.4 through the trimmed override
  registry above (checked by running trace validation; so does the
  release of 2024-09-18, 202409181925). With the jar's own registry, every
  release tried, back to 202110210339, stops TLC 1.7.4.
  - URL: `https://github.com/tlaplus/CommunityModules/releases/download/202610040242/CommunityModules-deps-202610040242.jar`
    (the dated asset; the undated `CommunityModules-deps.jar` name is
    reused by every release).
  - sha256: `dddb19c3d7596913d92c43073b60d1408ac8f6d86716af4d19dd6861a95bfb7d`
    (downloaded twice and hashed).
  - Repository: `@tla_community_modules` (`http_file`); the jar is
    `@tla_community_modules//file`.

- **Apalache** 0.63.0, the latest release as of 2026-12-28.
  - URL: `https://github.com/apalache-mc/apalache/releases/download/v0.63.0/apalache.tgz`
  - sha256: `0d135c7a5756a0bb47174a6767ca05dbebbc6ad3e2254f0f19fa574ea86d4da8`
    (as in the release's `sha256sum.txt`).
  - Repository: `@apalache` (`http_archive`); the jar is
    `@apalache//:lib/apalache.jar`.

## Update procedure

1. Check `https://github.com/tlaplus/tlaplus/releases` for a newer stable
   (non-pre-release) version.
2. Hash its `tla2tools.jar`:
   `curl -sL <url> | sha256sum` (twice, to be sure the asset is stable).
3. Update the `urls` and `sha256` of the `tla2tools` `http_file` in
   `MODULE.bazel`, and the version above.
4. TLC's last line, "Finished in", its count of the states left and its exit
   statuses are part of `tools/tlc_test_runner.cc`'s contract:
   check that a violation still exits with 12 (safety) or 13 (liveness),
   for example by running one known-bug test, and that a parse error exits
   with something else.
5. `tools/bazel test //formal/...`: every test must pass, the known-bug and
   finding tests included (they fail if TLC stops reporting their
   counterexample).

For the CommunityModules jar: pick a release from
`https://github.com/tlaplus/CommunityModules/releases`, hash its dated
`CommunityModules-deps-<release>.jar` twice, update the `tla_community_modules`
`http_file` and the version above, and run
`tools/bazel test //dcfs:trace_fault_injection_test
//dcfs:dir_cache_fs_trace_test` (trace validation reads every trace through it).
If TLC reports a `NoClassDefFoundError` or a missing operator, the release's
overrides need a newer TLC than the one pinned; keep
`overrides/.../TLCOverrides.java` listing only the modules `formal/Trace.tla`
uses.

For Apalache: take the hash of `apalache.tgz` from the release's
`sha256sum.txt`, update the `http_archive` and the version above, and run the
`induction` tests of `//formal`. `tools/apalache_test_runner.cc` reads three
of its lines; the tests that must fail show that it still does.

For a newer JDK, change `remotejdk21_linux` (in `MODULE.bazel`'s
`use_repo` and `tlc.bzl`'s `_jdk`) to another remote JDK that rules_java
provides, and rerun step 5.
