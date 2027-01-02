# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What is linked into the proofs' modules goes together under one licence.

A module that has code of the kernel in it is under GPL-2.0-only, so the rest of
it must be code that the GPL takes; one without must have nothing that is under
the GPL alone (linked_licences.h says which licences go where).
A proof is not shipped, so the walk of the shipped binary's licences
(docs/rules/licenses/gpl-no-linking.md) does not see it. Code of the kernel is
linked into the proofs of tools/kernel_proof, with stand-ins that are under
either licence and nothing else of dcfs. linked_licences_tests checks that for
every proof, and that no proof of dcfs has code under the GPL alone.
"""

load("//test/qemu:cc_test.bzl", "cc_test")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

# The tag of a target whose output is code of the kernel.
KERNEL_CODE = "gpl-kernel-code"

# crux-llvm, which every run of a proof has among its tools, and the rules of
# bedrock that make the modules and the runs.
_CRUX = "crux_llvm//"
_RUN = "run_program"
_CRUX_RUN = "_crux"

def _name(label):
    return label.removeprefix("//" + native.package_name()).removeprefix(":")

def _linked(rules, src):
    """`src`, or what it was made from if a program of this package made it.

    That program, bedrock's probe_lines, links nothing into the module that it
    writes anew, so it is no part of it.
    """
    maker = rules.get(_name(src).removesuffix(".bc"), {})
    if maker.get("kind") != _RUN:
        return [src]
    return [str(made_from) for made_from in maker["srcs"]]

def _modules(rules):
    """The name of each module crux-llvm runs on, and what is linked in it."""
    modules = {}
    for run in rules.values():
        tools = [str(tool) for tool in run.get("tools") or []]
        if run["kind"] != _CRUX_RUN or not [t for t in tools if _CRUX in t]:
            continue

        # crux_run's first input.
        module = _name(str(run["srcs"][0]))
        if module not in rules or rules[module]["kind"] != _RUN:
            fail(("%s runs crux-llvm on %s, which is no crux_module of this " +
                  "package: its licences cannot be read") %
                 (run["name"], module))
        modules[module] = [
            linked
            for src in rules[module]["srcs"]
            for linked in _linked(rules, str(src))
        ]
    return modules

def linked_licences_tests(name):
    """`NAME_kernel_test` and `NAME_dcfs_test`, of the proofs above this call.

    The one for the modules that have code of the kernel, the other for those
    that have none; a package without modules of a sort has no test of it.
    """
    rules = native.existing_rules()
    linked = {"dcfs": {}, "kernel": {}}
    modules = _modules(rules)
    if not modules:
        fail("no run of crux-llvm above this call")
    for inputs in modules.values():
        kernel = [
            src
            for src in inputs
            if KERNEL_CODE in rules.get(_name(src), {}).get("tags", [])
        ]
        side = linked["kernel" if kernel else "dcfs"]
        side.update({src: True for src in inputs if src not in kernel})
    for side, inputs in linked.items():
        if not inputs:
            continue
        native.genquery(
            name = "%s_%s" % (name, side),
            testonly = True,
            expression = 'kind("source file", deps(set(%s)))' % " ".join(
                [
                    src if "//" in src else "//%s:%s" % (
                        native.package_name(),
                        _name(src),
                    )
                    for src in inputs
                ],
            ),
            opts = [
                "--output=label",
                "--noimplicit_deps",
                "--consistent_labels",
            ],
            scope = list(inputs),
        )
        cc_test(
            name = "%s_%s_test" % (name, side),
            size = "small",
            timeout = "short",
            data = [
                ":%s_%s" % (name, side),
                "//tools:licenses.json",
                "//tools:third_party_files.txt",
            ],
            env = {
                "FILES": "$(rootpath //tools:third_party_files.txt)",
                "LINKED": "$(rootpath :%s_%s)" % (name, side),
                "REPOSITORIES": "$(rootpath //tools:licenses.json)",
                "SIDE": side,
            },
            deps = ["//tools/parser_proof:linked_licences_tree_test_lib"],
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
