# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""guest_margin_test: how near each e2e guest is to its memory (F1519).

Declared last in test/qemu/BUILD.bazel, it reads the guest tests declared
above it (existing_rules(): each one's real args), and tests the numbers in
guest_margin.h before any guest boots. Its inputs are the unpacked sizes of
the distinct archives, from small actions, never the guests.
"""

load("@bazel_skylib//rules:write_file.bzl", "write_file")
load("@bedrock//test/qemu:kernel_variants.bzl", "KERNEL_TAGS")
load(
    "@bedrock//test/qemu:refusals.bzl",
    "guest_margin_kind_refusal",
    "guest_margin_label_refusal",
    "guest_margin_row_refusal",
)
load("//test/qemu:cc_test.bzl", "cc_test")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")
load("//test/qemu:labels.bzl", "as_written")

_PACKAGE = "//test/qemu:"

# bedrock's labels, as its macros write them in the arguments of a test, and
# what the names of its archives begin with here.
_KERNEL = str(Label("@bedrock//test/env:kernel"))
_BEDROCK = str(Label("@bedrock//test/qemu:initramfs")).removesuffix("initramfs")
_OF_BEDROCK = "bedrock_"

def _between(text, start, end):
    """The text after `start` up to the next `end`; None without `start`."""
    at = text.find(start)
    if at < 0:
        return None
    return text[at + len(start):].split(end)[0]

def _name(label):
    """The name of an archive of this package or of bedrock, from its label."""
    if label.startswith(_BEDROCK):
        return _OF_BEDROCK + label.removeprefix(_BEDROCK)
    if label.startswith(_PACKAGE):
        label = label[len(_PACKAGE) - 1:]
    refusal = guest_margin_label_refusal(label)
    if refusal:
        fail(refusal)
    return label[1:]

def _label(archive):
    """The label of the archive that _name gave this name."""
    if archive.startswith(_OF_BEDROCK):
        return _BEDROCK + archive.removeprefix(_OF_BEDROCK)
    return ":" + archive

def _archive(text, start):
    """The name of the archive that `start` (an arg and `$(location `) names."""
    label = _between(text, start, ")")
    return _name(label) if label else None

def _row(name, mem, cpus, image, modules, scripts, ram_disks):
    """One tab separated line of the table; fails for a field it lacks."""
    refusal = guest_margin_row_refusal(name, mem, cpus, image, modules)
    if refusal:
        fail(refusal)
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
        args.partition('"$(location %s)"' % _KERNEL)[2],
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

        # A kernel variant boots its base's image and archives: no row.
        if [t for t in rule["tags"] if t in KERNEL_TAGS.values()]:
            continue
        if rule["kind"] == "_host_sh_test":
            args = as_written(str(rule["args"]))
            if '"--unit"' in args:
                continue
            row = _qemu_test_row(rule_name, args)
        elif rule["kind"] == "_tla_trace_test":
            # Its initramfs is its own, with the test binary.
            continue
        else:
            fail(guest_margin_kind_refusal(rule_name, rule["kind"]))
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
            srcs = [_label(archive)],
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
        data = [":" + name + "_table", "@bedrock//test/env:kernel_config"] + sizes,
        env = {
            "GUEST_MARGIN_TABLE": "$(location :%s_table)" % name,
            "GUEST_MARGIN_KERNEL_CONFIG": "$(location @bedrock//test/env:kernel_config)",
            "GUEST_MARGIN_SIZES": " ".join(
                ["$(location %s)" % s for s in sizes],
            ),
            "GUEST_MARGIN_FLOOR_MB": str(floor_mb),
            "GUEST_MARGIN_PINS": "\n".join(pins),
        },
        target_compatible_with = HOST_ONLY_COMPATIBLE,
        deps = [
            "@bedrock//test/qemu:guest_margin",
            "@bedrock//test/qemu:test_environment_value",
            "@absl//absl/algorithm:container",
            "@absl//absl/container:btree",
            "@absl//absl/status:statusor",
            "@absl//absl/strings",
            "@absl//absl/strings:str_format",
            "@googletest//:gtest",
            "@googletest//:gtest_main",
        ],
    )
