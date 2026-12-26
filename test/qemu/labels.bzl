# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""This repository's labels in the macros that other repositories call.

A label that a macro writes as a string means the repository of the BUILD file
that calls it. These name this repository's target from anywhere.
"""

def own(label):
    """The label of this repository, in a form that its caller reads.

    In this repository's own build that is the label as it is written, which
    is what our tools read in a target's attributes.
    """
    return str(Label(label)) if Label("//test/qemu").repo_name else label

def own_location(label):
    """The $(location) of a target of this repository."""
    return "$(location %s)" % own(label)

def own_rootpath(label):
    """The $(rootpath) of a target of this repository."""
    return "$(rootpath %s)" % own(label)

def as_written(text):
    """`text` with own()'s labels as this repository writes them.

    For a macro that reads the attributes of targets that the others made.
    """
    prefix = own("//test/qemu:labels.bzl").partition("//")[0]
    return text.replace(prefix + "//", "//") if prefix else text
