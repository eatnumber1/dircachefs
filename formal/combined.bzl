# SPDX-License-Identifier: MIT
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
            # The mixed scenario's safety run is the longest (about 7 minutes).
            timeout = "long",
            resources = "default",
            config = stem + ".cfg",
            expect_violation = _violation(outcome),
            spec = "testonly/%s.tla" % module,
            srcs = ["mergegate_combined.tla"],
            tlc_args = ["-lncheck", "final"],
        )
