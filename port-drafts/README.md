# Unfinished drafts of the Python-to-C++ port

NOT for main. This directory only carries drafts to the next working
session; each leaves it when its port is installed, and the directory is
deleted before the branch is offered for landing. No draft here has been
built by Bazel. "Checked" means clang's syntax check over the tree's flags.

An installer runs from the repository root, on a clean tree, as
`python3 -I port-drafts/X_apply.py port-drafts`. It puts the drafts in
place, edits the BUILD files and deletes the Python. Read it before running:
each was written against an older tip, and says so by a failed assertion.
`bdeps.py` guesses `deps` from includes; `vis.py //PKG LABEL...` opens
labels to a package.

Order: style, then ciwf, then the others in any order (guest after rootfs).

## new/ciwf, to tools/ci_workflow/ (no installer yet)

Replaces tools/ci_disk_cache_test.py. Rule files, workflow_test,
disk_cache_test, kernel_cache_test and nightly_test are checked. NOT yet
checked by any compiler: rotation_test, cache_budget_test,
clang_caches_test, push_jobs_test, runner_disk_test.

- Every check of the Python stays; compare case by case before deleting it.
- Data comes in environment variables: CI_WORKFLOW, ROTATION_WORKFLOW,
  BACKFILL_WORKFLOW, PREPARE, BAZELRC, SAVE_ACTION, RESTORE_ACTION,
  CACHED_KERNELS (space separated), GATE_SOURCE
  (tools/history_gate_main.cc), TOOLS_BUILD (tools/BUILD.bazel) and
  DRIVER_SOURCE (tools/ci_test_driver.cc).
- To do: BUILD.bazel (one cc_test, data as in the old rule), nullability
  annotations on raw pointers, `value_or("")` may be refused by the
  absent_value_default check, magic numbers.
- Mentions to mend: .github/ci/prepare.sh, ci.yml, mutation.yml,
  mutation-drop-branch-backfill.yml, BUILD.bazel, history_gate_main.cc,
  tools/mutation/README.md, repo_shape_python_files.txt.

## new/style and new/style_tools, to tools/style/ and tools/

Checked. Replaces style_check.py, style_checks*.py, style_matchers_test.py;
deletes style_fix.py with its test and approved_macros.py. The installer
also makes repo_shape.py read the judged paths from .clang-tidy's
HeaderFilterRegex. By hand after: the mentions its git grep prints,
TREE_CHECKS gets //tools:style_check_test, coverage of sanitizer_flags,
Weakens lines for style_fix. Compare: tidy_config.yaml byte for byte, and the
verdict of the old checker on the same tree.

## new/diffcov, to tools/diff_coverage/

Checked. By hand: visibility of //tools:unchanged_lines_lib,
:process_runner, :command_runner, :script_test, bedrock and
bedrock/testonly; docs/testing.md, docs/coverage.md, tools/agents/README.md,
test/qemu/README.md, docs/rules (mechanized, never-lower-coverage). It no
longer runs filter_lcov.sh. coverage_diff.py goes; no_input_dir_test is
subsumed by check_test; ci_diff_coverage_test depends on
//tools/diff_coverage:diff_coverage_lib.

## new/rootfs, to third_party/debian/

Checked. By hand: visibility to //test/qemu; delete
third_party/debian/scripts/{mkrootfs,mkrootfs_test,rootfs_invariant_test,
rootfs_invariant_self_check}.py; the python_files list; README mentions.
Compare the four images byte for byte. Weakens reasons: the control of the
ownership step goes, names that are not UTF-8 now work, and the self-check is
a unit test on data.

## new/fstools and new/guest, to test/qemu/

Checked. guest goes after rootfs. Its Python left on purpose:
xfstests_runtime_test.py and stress_phases_test.py, not drafted.

## new/spec, to formal/spec_check/

Checked except what needs pugixml, a new Bazel module with a licence row.
`Run` became `RunOf` in spec_check_test.cc only: see that the helper's
definition there has the new name. By hand: tools/BUILD.bazel exports and
test lists, ci_test_weights.h, README and MC.tla mentions, the header of
model_code_ops_unnamed.txt, the python_files list. Weakens reasons: closure
and chain-in-srcs are subsumed by SANY; the subject of the trace.bzl and
mutation list check is deleted; the budget table is empty. The view
configurations must equal view_configs.txt.
