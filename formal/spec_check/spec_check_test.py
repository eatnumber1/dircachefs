# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The model's own TLC runs pass the spec checks (plan step 12.27a).

//formal:tlc_runs_query lists every `tlc_test` of //formal (spec, config,
other modules); spec_check.py checks that every configuration assigns every
constant, that no action leaves a variable out of its frame, and that no
property is orphaned and no name a configuration uses is undefined.
"""

import os
import sys
import unittest
import xml.etree.ElementTree as ET

import spec_check

# query, sany_dump: filled from the command line
ARGS = {}


def path_of(label):
    """The runfiles path of a label such as //formal:known_bugs/x.tla."""
    package, _, name = label.removeprefix("//").partition(":")
    return os.path.join(package, name)


def read_runs(query):
    """The pairs of the TLC runs the query lists.

    A generated configuration is a genrule's label; the file is its output.
    """
    rules = list(ET.parse(query).getroot().iter("rule"))
    outputs = {r.get("name"): path_of(r.find("list[@name='outs']")[0]
                                      .get("value"))
               for r in rules if r.get("class") == "genrule"}
    pairs = []
    for rule in rules:
        if rule.get("class") != "_tlc_test":
            continue
        label = {e.get("name"): e.get("value") for e in rule.findall("label")}
        listed = rule.find("list[@name='srcs']")  # absent when empty
        srcs = tuple(path_of(e.get("value"))
                     for e in (listed if listed is not None else ()))
        pairs.append(spec_check.Pair(
            spec=outputs.get(label["spec"], path_of(label["spec"])),
            config=outputs.get(label["config"], path_of(label["config"])),
            srcs=srcs))
    return pairs


class ModelSpecChecksTest(unittest.TestCase):
    maxDiff = None

    def test_every_tlc_run_passes_the_spec_checks(self):
        pairs = read_runs(ARGS["query"])
        self.assertGreater(len(pairs), 100, "the query lists too few runs")
        findings = spec_check.check(pairs, ARGS["sany_dump"])
        self.assertEqual([], sorted(map(str, findings)))


def main():
    rest = []
    for arg in sys.argv[1:]:
        key, sep, value = arg.partition("=")
        if sep and key in ("query", "sany_dump"):
            ARGS[key] = value
        else:
            rest.append(arg)
    unittest.main(argv=[sys.argv[0]] + rest)


if __name__ == "__main__":
    main()
