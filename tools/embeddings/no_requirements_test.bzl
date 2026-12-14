# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What compile_pip_requirements gets in place of its py_test."""

def no_requirements_test(name, **_kwargs):
    """Declares `name` as a manual filegroup: no test rule.

    compile_pip_requirements writes a test, `requirements.test`, that
    re-resolves requirements.in against the live package index, so its verdict
    can change with no change in the tree: it is not a hermetic test, and
    rules_python tags it no-remote-exec, no-sandbox and requires-network. The
    macro takes the rule that writes it as its py_test argument; this one
    writes none. The target keeps its name, so that the places that exclude it
    (tools/history_gate_main.cc) still name a target. `bazel run
    //tools/embeddings:requirements.update` regenerates the lock; a scheduled
    job reports drift (docs/plan/followups/F1537.tsv).

    Args:
      name: the target name the macro asks for.
      **_kwargs: the py_test attributes the macro passes, all ignored.
    """
    native.filegroup(name = name, tags = ["manual"])
