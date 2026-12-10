# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The test graph of the build, and the Bazel label of a changed file.

bazel_gate.py's diff-coverage step asks which tests a change reaches: the
tests that read, directly or through other rules, the labels of the files the
change touches. The graph is Bazel's own XML (//tools:test_graph,
//tools:test_list); this reads it and runs no `bazel query` of its own
(tools/test_graph.h is the C++ reader of the same two files).
"""

import os
import subprocess
import xml.etree.ElementTree as ElementTree

import premerge

# The sizes `bazel test --config=presubmit` selects: premerge.PRESUBMIT_SIZES,
# which premerge_set_test checks against the `test:presubmit
# --test_size_filters=...` line of .bazelrc, where Bazel reads it.
PRESUBMIT_SIZES = premerge.PRESUBMIT_SIZES


class Refusal(Exception):
    """The graph could not be read, or does not match its test list."""


class NoAnswer(Refusal):
    """The graph or an input could not answer (docs/rules/process/
    fail-no-answer.md); the tree is neither good nor bad."""


def run(repo, *command):
    return subprocess.run(
        command, cwd=repo, capture_output=True, text=True, check=False)


class TestGraph:
    """Which tests read which labels, from the genquery outputs
    //tools:test_graph (`bazel query --output=xml --noimplicit_deps` of the
    rules the tests reach) and //tools:test_list (the labels of the tests).

    Bazel builds them before `bazel run` starts the tool, as declared,
    cached inputs, so the tool runs no `bazel query` of its own
    (tools/test_graph.h is the C++ reader of the same two files).
    """

    def __init__(self, readers, tests, rules=(), attributes=None):
        self.readers = readers  # label -> the rules that list it as an input
        self.tests = tests
        self.rules = frozenset(rules)
        # rule -> (its `size` or None, its `tags`), as the XML gives them
        self.attributes = attributes or {}

    @classmethod
    def parse(cls, xml_text, test_list):
        try:
            root = ElementTree.fromstring(xml_text.encode("utf-8"))
        except ElementTree.ParseError as error:
            raise NoAnswer("the test graph is not Bazel's XML: %s" % error)
        readers = {}
        names = set()
        attributes = {}
        for rule in root.iter("rule"):
            name = rule.get("name")
            names.add(name)
            size = rule.find("string[@name='size']")
            attributes[name] = (
                size.get("value") if size is not None else None,
                [tag.get("value")
                 for tag in rule.findall("list[@name='tags']/string")])
            for rule_input in rule.findall("rule-input"):
                readers.setdefault(rule_input.get("name"), set()).add(name)
            # A test lists the files a rule generates, not the rule. The XML
            # links a generated file to its rule by the rule's <rule-output>
            # (and by the file's generating-rule): the file reads what its
            # rule reads (F234: a genrule's `tools` reached no test).
            for output in rule.findall("rule-output"):
                readers.setdefault(name, set()).add(output.get("name"))
        tests = set(test_list.split())
        missing = sorted(tests - names)
        if missing:
            raise Refusal("the test graph lacks the listed test %s" %
                          missing[0])
        return cls(readers, tests, names, attributes)

    @classmethod
    def load(cls, graph_path, list_path):
        try:
            with open(graph_path, encoding="utf-8") as f:
                xml_text = f.read()
            with open(list_path, encoding="utf-8") as f:
                test_list = f.read()
        except OSError as error:
            raise NoAnswer("cannot read the test graph: %s" % error)
        return cls.parse(xml_text, test_list)

    def tests_reading(self, labels):
        """The tests that read any of `labels`, directly or through other
        rules (`tests ^ rdeps`), sorted. A BUILD file stands for every rule
        of its package: the graph lists it only as an input of the rules that
        name it."""
        seen = set(labels)
        for label in labels:
            package, _, name = label.partition(":")
            if name in ("BUILD.bazel", "BUILD"):
                seen.update(r for r in self.rules
                            if r.partition(":")[0] == package)
        pending = list(seen)
        while pending:
            for reader in self.readers.get(pending.pop(), ()):
                if reader not in seen:
                    seen.add(reader)
                    pending.append(reader)
        return sorted(seen & self.tests)

    def size_of(self, test):
        """The test's size; a test with no `size` is medium (Bazel's
        default: https://bazel.build/reference/be/common-definitions#test.size).
        """
        return self.attributes.get(test, (None, []))[0] or "medium"

    def tags_of(self, test):
        return self.attributes.get(test, (None, []))[1]

    def presubmit_tests(self):
        """The tests `bazel test --config=presubmit //...` runs: the sizes of
        PRESUBMIT_SIZES (.bazelrc, `test:presubmit`), and no test tagged
        `manual`, which a wildcard pattern leaves out
        (https://bazel.build/run/build#specifying-build-targets)."""
        return sorted(t for t in self.tests
                      if self.size_of(t) in PRESUBMIT_SIZES
                      and "manual" not in self.tags_of(t))



def label_of(main, path, rev, packages):
    """The Bazel label of a file: its package is the nearest directory up
    that has a BUILD file in `rev`."""
    directory = os.path.dirname(path)
    parts = directory.split("/") if directory else []
    for depth in range(len(parts), -1, -1):
        package = "/".join(parts[:depth])
        key = (rev, package)
        if key not in packages:
            packages[key] = any(
                run(main, "git", "cat-file", "-e", "%s:%s" % (
                    rev, os.path.join(package, build))).returncode == 0
                for build in ("BUILD.bazel", "BUILD"))
        if packages[key]:
            return "//%s:%s" % (package, path[len(package):].lstrip("/"))
    return "//:" + path

