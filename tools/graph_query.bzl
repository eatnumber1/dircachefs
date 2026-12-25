# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The attributes tools/graph_diff.cc reads, and the query that prints them.

The tree's test graph is `bazel query --output=streamed_jsonproto` of every
test and what they reach. Printed whole it was 62 MB; a query that prints
only the attributes the parser reads, and leaves out locations, rule inputs
and outputs and the Starlark environment, is 23 MB and costs the Bazel
server about 40 s of CPU against 52 to 80 s for the 62 MB one, after an edit
of a BUILD file (//tools:tree_checks, warm, 3 runs each, 2026-12-25).

GRAPH_ATTRIBUTES is the one list. The query prints exactly these; the header
tools/graph_attributes.h, generated from it, gives tools/graph_diff.cc a
constant for each, and the parser names an attribute only through those, so
one that is not in the list cannot be asked for. Two refusals guard the
list's two ways to be wrong (CheckGraphAttributes in tools/graph_diff.h):
an attribute of the list that no rule printed, and an attribute of
GRAPH_ATTRIBUTES_OF_EVERY_TEST that a test rule lacks.
"""

GRAPH_ATTRIBUTES = [
    "size",
    "timeout",
    "flaky",
    "local",
    "shard_count",
    "tests",
    "$implicit_tests",
    "tags",
    "target_compatible_with",
    "deps",
    "args",
    "exec_properties",
    "env",
    "data",
    "srcs",
    "actual",
]

# What every test rule prints, whatever its class (the others are printed
# only when the rule has a value).
GRAPH_ATTRIBUTES_OF_EVERY_TEST = [
    "size",
    "timeout",
    "flaky",
    "local",
    "shard_count",
    "tags",
    "target_compatible_with",
    "args",
    "exec_properties",
]

GRAPH_QUERY_OPTS = [
    "--output=streamed_jsonproto",
    "--noimplicit_deps",
    "--noproto:flatten_selects",
    "--noproto:locations",
    "--noproto:rule_inputs_and_outputs",
    "--noproto:include_starlark_rule_env",
    "--proto:output_rule_attrs=" + ",".join(GRAPH_ATTRIBUTES),
]

def _constant(attribute):
    # "$implicit_tests" is kImplicitTests, "shard_count" is kShardCount.
    return "k" + "".join([
        word.capitalize()
        for word in attribute.lstrip("$").split("_")
    ])

def graph_attributes_header(name):
    """Generates tools/graph_attributes.h from GRAPH_ATTRIBUTES.

    Args:
      name: the genrule's name; its output is graph_attributes.h.
    """
    lines = [
        "// Generated from GRAPH_ATTRIBUTES of tools/graph_query.bzl.",
        "#ifndef DCFS_TOOLS_GRAPH_ATTRIBUTES_H_",
        "#define DCFS_TOOLS_GRAPH_ATTRIBUTES_H_",
        "",
        "#include <string_view>",
        "",
        "namespace dcfs::graph_attribute {",
        "",
    ]
    for attribute in GRAPH_ATTRIBUTES:
        lines.append(
            "inline constexpr std::string_view %s = \"%s\";" %
            (_constant(attribute), attribute),
        )
    lines += [
        "",
        "// Every attribute of the query, in the order of the list.",
        "inline constexpr std::string_view kAll[] = {",
    ]
    lines += ["    %s," % _constant(a) for a in GRAPH_ATTRIBUTES]
    lines += [
        "};",
        "",
        "// What every test rule prints.",
        "inline constexpr std::string_view kOfEveryTest[] = {",
    ]
    lines += ["    %s," % _constant(a) for a in GRAPH_ATTRIBUTES_OF_EVERY_TEST]
    lines += [
        "};",
        "",
        "}  // namespace dcfs::graph_attribute",
        "",
        "#endif  // DCFS_TOOLS_GRAPH_ATTRIBUTES_H_",
    ]

    # In a genrule's cmd a `$` is doubled; `'` does not occur in the lines.
    body = "\n".join(lines).replace("$", "$$")
    native.genrule(
        name = name,
        outs = ["graph_attributes.h"],
        cmd = "printf '%s\\n' '" + body + "' > $@",
    )
