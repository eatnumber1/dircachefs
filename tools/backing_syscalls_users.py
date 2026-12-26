# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Who may depend on //bedrock:backing_syscalls (plan step 26.7).

//dcfs:backing_syscalls_users (a genquery of the direct dependents of the
backing-reaching wrappers) is compared with dcfs/backing_syscalls_users.txt,
one label per line (blank lines and # comments ignored). A new dependent is a
deliberate edit of the golden: it is the build-graph form of the layering rule
of docs/style.md 1.8 (only backing.cc, its lower layers, startup and the tests
reach the backing filesystem through syscalls).
"""

import difflib

MESSAGE = ("a target that depends on //bedrock:backing_syscalls is a "
           "deliberate "
           "edit of dcfs/backing_syscalls_users.txt (docs/style.md 1.8: only "
           "backing, its lower layers, startup and tests may reach the "
           "backing filesystem through syscalls)")


def labels(text):
    """Sorted labels of a genquery output or a golden."""
    found = set()
    for line in text.splitlines():
        line = line.split("#", 1)[0].strip()
        if line:
            found.add(line.lstrip("@"))
    return sorted(found)


def compare(graph_text, golden_text,
            golden_name="dcfs/backing_syscalls_users.txt", message=MESSAGE):
    """"" when the dependents equal the golden, else a diff and `message`.

    `golden_name` and `message` are those of another golden of a target's
    dependents (tools/flock_users_test.py's).
    """
    graph, golden = labels(graph_text), labels(golden_text)
    if graph == golden:
        return ""
    diff = "\n".join(difflib.unified_diff(
        golden, graph, golden_name, "the build graph", lineterm="", n=0))
    return diff + "\n" + message
