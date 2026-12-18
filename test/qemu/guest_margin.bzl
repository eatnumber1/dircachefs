# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""guest_margin_test: how near each e2e guest is to its memory (F1519).

Declared last in test/qemu/BUILD.bazel, it reads the guest tests declared
above it (existing_rules(): each one's real args), and tests the numbers in
guest_margin.h before any guest boots. Its inputs are the unpacked sizes of
the distinct archives, from small actions, never the guests.
"""

load("@bazel_skylib//rules:write_file.bzl", "write_file")
load("@rules_cc//cc:defs.bzl", "cc_test")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

_PACKAGE = "//test/qemu:"

def _between(text, start, end):
    """The text after `start` up to the next `end`; None without `start`."""
    at = text.find(start)
    if at < 0:
        return None
    return text[at + len(start):].split(end)[0]

def _name(label):
    """The name of a target of this package, from its label."""
    if label.startswith(_PACKAGE):
        label = label[len(_PACKAGE) - 1:]
    if not label.startswith(":"):
        fail("%s is not in this package" % label)
    return label[1:]

def _archive(text, start):
    """The name of the archive that `start` (an arg and `$(location `) names."""
    label = _between(text, start, ")")
    return _name(label) if label else None

def _row(name, mem, cpus, image, modules, scripts, ram_disks):
    """One tab separated line of the table; fails for a field it lacks."""
    if not mem:
        fail("%s: no --mem for the default build in its arguments" % name)
    for what, value in (("image", image), ("modules", modules)):
        if not value:
            fail("%s: no %s archive in its arguments" % (name, what))
    if not cpus:
        fail("%s: no --cpus in its arguments" % name)
    return "\t".join([
        _PACKAGE + name,
        mem,
        cpus,
        image,
        modules,
        scripts or "-",
        ram_disks or "-",
    ])

def _qemu_test_row(name, args):
    """The row of a qemu_test guest (a _host_sh_test), from its arguments."""

    # The image is the first location after the kernel's.
    image = _archive(
        args.partition('"$(location //test/env:kernel)"')[2],
        '"$(location ',
    )
    return _row(
        name,
        _between(args, 'Label("//conditions:default"): ("--mem", "', '"'),
        _between(args, '"--cpus", "', '"'),
        image,
        _archive(args, '"--modules", "$(location '),
        _archive(args, '"--scripts", "$(location '),
        _archive(args, '"--ram-disks", "$(location '),
    )

def _tla_trace_test_row(name, rule):
    """The row of a tla_trace_test guest (//formal:trace.bzl), from its rule."""
    return _row(
        name,
        _between(
            str(rule["mem_args"]),
            'Label("//conditions:default"): ("--mem", "',
            '"',
        ),
        str(rule["cpus"]),
        _name(rule["initramfs"]),
        _name(rule["modules"]),
        None,
        None,
    )

def guest_margin_test(name, floor_mb, pins):
    """Declares the test, and the table and size actions it reads.

    Args:
        name: the test's name.
        floor_mb: the least margin, in MB, a guest may have.
        pins: rows of the table, as lines of it, that the test checks the
            parsing of the rules' arguments against.
    """
    rows = []
    archives = {}
    for rule_name, rule in native.existing_rules().items():
        if "e2e" not in rule["tags"]:
            continue
        if rule["kind"] == "_host_sh_test":
            args = str(rule["args"])
            if '"--unit"' in args:
                continue
            row = _qemu_test_row(rule_name, args)
        elif rule["kind"] == "_tla_trace_test":
            if rule.get("unit"):
                continue
            row = _tla_trace_test_row(rule_name, rule)
        else:
            fail("%s: an e2e guest of kind %s, which guest_margin_test " % (
                rule_name,
                rule["kind"],
            ) + "does not know how to read the archives and memory of; " +
                "fix: give it a kind it reads (_host_sh_test or " +
                "_tla_trace_test), or teach guest_margin_test to read the " +
                "new kind")
        rows.append(row)
        for field in row.split("\t")[3:]:
            if field != "-":
                archives[field] = True

    # What is not here: qemu_cc_test's unit guests (an initramfs of their own,
    # with the test binary), and the UML targets: README.md, "Guest image
    # margin".
    sizes = []
    for archive in sorted(archives.keys()):
        size = "unpacked_size_of_" + archive.replace(".", "_")
        native.genrule(
            name = size,
            testonly = 1,
            srcs = [":" + archive],
            outs = [archive + ".unpacked"],
            cmd = "$(location :gzip_unpacked_size) $< $@",
            tools = [":gzip_unpacked_size"],
            target_compatible_with = HOST_ONLY_COMPATIBLE,
        )
        sizes.append(":" + archive + ".unpacked")
    write_file(
        name = name + "_table",
        out = name + "_table.tsv",
        content = sorted(rows) + [""],
        testonly = 1,
        visibility = ["//tools:__pkg__"],
    )
    cc_test(
        name = name,
        size = "small",
        timeout = "short",
        srcs = ["guest_margin_test.cc"],
        data = [":" + name + "_table", "//test/env:kernel_config"] + sizes,
        env = {
            "GUEST_MARGIN_TABLE": "$(location :%s_table)" % name,
            "GUEST_MARGIN_KERNEL_CONFIG": "$(location //test/env:kernel_config)",
            "GUEST_MARGIN_SIZES": " ".join(
                ["$(location %s)" % s for s in sizes],
            ),
            "GUEST_MARGIN_FLOOR_MB": str(floor_mb),
            "GUEST_MARGIN_PINS": "\n".join(pins),
        },
        target_compatible_with = HOST_ONLY_COMPATIBLE,
        deps = [
            ":guest_margin",
            ":test_environment_value",
            "@absl//absl/algorithm:container",
            "@absl//absl/status:statusor",
            "@absl//absl/strings",
            "@googletest//:gtest_main",
        ],
    )
