# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The TLC targets of the combined merge-gate model (formal/README.md)."""

load("//third_party/tlaplus:tlc.bzl", "tlc_test")

# The outcome of a cell: "" for a run that finds no error, "I:Name" for
# "Invariant Name is violated", "A:Name" for "Action property Name is
# violated", "T" for "Temporal properties were violated" (TLC's own words).
def _violation(outcome):
    if outcome == "":
        return ""
    if outcome == "T":
        return "Temporal properties were violated"
    kind, _, name = outcome.partition(":")
    if kind == "I":
        return "Invariant %s is violated" % name
    if kind == "A":
        return "Action property %s is violated" % name
    fail("unknown outcome %r" % outcome)

# The cells that run by default (presubmit, CI): one headline per claim of the
# model (formal/README.md "The combined merge-gate model"): each gate rule
# holding or failing on the three scenarios, each known bug, and the evidence
# check holding. The other cells are the per-property and per-check matrix
# behind those claims; they carry the tag `manual`, so a wildcard such as
# //... leaves them out, and they run by name (README says how) when the model
# changes.
HEADLINE = [
    "MC_combined_deadlock_c",
    "MC_combined_deadlock_e",
    "MC_combined_origin_c",
    "MC_combined_origin_e",
    "MC_combined_mixed_proposed",
    "MC_combined_race_ec",
    "MC_combined_cases_e",
    "MC_combined_pile_e",
    "MC_combined_no_remedy_e",
    "MC_combined_matrix_false_evidence_stale_fp",
    "MC_combined_matrix_false_evidence_empty_list",
    "MC_combined_matrix_false_evidence_cachedzero_exec",
    "MC_combined_matrix_false_evidence_nomarker_marker",
    "known_bugs/combined_deadlock_count",
    "known_bugs/combined_deadlock_pertest",
    "known_bugs/combined_empty_ci",
    "known_bugs/combined_verifier_credits_tip",
    "known_bugs/combined_no_gate",
    "known_bugs/combined_bisect_over_bound",
    "known_bugs/combined_starved_verifier",
    "known_bugs/combined_twofixes_count",
    "known_bugs/combined_f167_origin_strict",
    "known_bugs/combined_cases_c_s4",
    "known_bugs/combined_pile_c_s3",
    "known_bugs/combined_race_c_s1a",
    "known_bugs/combined_falseev_c_s1",
]

def combined_tests(module, cells):
    """Declares the TLC targets of one scenario.

    Args:
      module: the scenario module under testonly/, without ".tla".
      cells: (configuration without ".cfg", outcome) pairs. A configuration
        under known_bugs/ makes the target known_bug_NAME_test, any other
        MC_NAME makes NAME_test.
    """
    for stem, outcome in cells:
        base = stem.rpartition("/")[2]
        name = ("known_bug_" + base) if stem.startswith("known_bugs/") else base[len("MC_"):]
        tlc_test(
            name = name + "_test",
            size = "medium",
            # The longest cell is a mixed scenario's liveness run (about 12
            # minutes at the load of the F306 run).
            timeout = "long",
            resources = "default",
            config = stem + ".cfg",
            expect_violation = _violation(outcome),
            spec = "testonly/%s.tla" % module,
            srcs = ["mergegate_combined.tla"],
            tlc_args = ["-lncheck", "final"],
            tags = [] if stem in HEADLINE else ["manual"],
        )
