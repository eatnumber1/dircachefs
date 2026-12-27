#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A small mutation tester for the protocol code (steps 26.5, 26.5d).

  mutate.py generate --workspace W --scope scope.txt --out mutants.json
                     [--seed S] [--per-function N] [--all]
  mutate.py run      --workspace W --mutants mutants.json --result result.json
                     [--sample N] [--seed S] [--only ID,ID] [--shard K/N]
                     [--killers PHASES] [--fail-on-survivor]
                     [--survivors-out FILE] [--summary-out FILE]
  mutate.py changed  --range A..B [--max-mutants 30] --result result.json
                     [--fail-on-survivor] [--survivors-out FILE]
  mutate.py report   RESULT.json...
  mutate.py reach    --testlogs D --bep FILE --out reach.json
  mutate.py run ... --reach reach.json [--batch N]
  mutate.py generate --group K/7 --out mutants.json   (the rotation)
  mutate.py rotation --group K/7 --shards-dir D --groups-dir G ...

`generate` finds the places to mutate with clang's AST (-ast-dump=json, the
pinned clang, the file's own compile command from `bazel aquery`). The
operators (operators.py: relational and logical replacement, negation,
constant nudges, statement deletion, status-return replacement, argument
swap, enum swap) look at the functions scope.txt selects, minus the arid
nodes of arid.txt (logging, diagnostics, testonly hooks; arid.py). Then it
samples: at most one mutant per source line and at most --per-function per
function, the choice a hash of --seed (printed) and the mutant's stable id,
so a mutant keeps its fate when unrelated code changes.

`run` applies one mutant at a time in a scratch copy of the tree (its own
Bazel output base; the disk cache makes unchanged actions free) and runs the
killers (the small tier of //dcfs/... and the trace validation) with the
first failure ending the mutant. A mutant that does not compile is `invalid`,
one a test fails or times out on is `killed`, the rest `survived`: a missing
test. A mutant listed in equivalent.txt (with its reason) is `suppressed`
and not run. See README.md. Run it with `bazel run //tools/mutation:mutate`.

Exit status of `run` and `changed`: 0 (survivors are findings, listed in the
output and --survivors-out), 1 with --fail-on-survivor when one survived, 2 on
a tooling error (a mutant run that was neither killed, survived nor invalid,
or a generator failure): the scheduled job fails only on 2, the per-push step
on 1 and 2.

`changed` is the per-push mode: only the functions whose lines the commit
range touches (git diff hunks mapped to the AST's functions) are mutated, at
most --max-mutants of them (deterministic selection by the same hash, the
operators taking turns; the surplus is reported as "not run").

`reach` reads the per-test lcov files of one `bazel coverage` run (reach.py)
and writes, for each line of dcfs/, the tests that saw a true side, a false
side, and that ran it. `run --reach` then judges each drop-branch mutant in
two phases: the tests that saw the side it needs first (a kill there is a
kill), and what they do not kill in batches of --batch mutants in one tree,
the whole set of tests once each with --keep_going, split in two while red
until each red has its mutant. A survivor is confirmed by every test, in a
batch of a size the report names.

`report` merges result files and prints the per-operator table and the
survivors grouped by function (the scheduled job's summary).

`generate --group K/N` (the scheduled rotation, russ, 2026-12-24) writes every
candidate of the language that belongs to group K of N, minus nothing but the
equivalent.txt ones (which go along as `suppressed`): the group is a hash of
the mutant's stable key, so no seed, sample or budget is involved and an
unrelated edit moves no mutant to another day. `run --manifest-out` lists what
a shard was to run, and `rotation` merges the shards of one group, compares
them with the last run of the same group and rebuilds the badge's input.

`--lang tla` (step 12.13) mutates the TLA+ model instead: `generate` and
`changed` read tla_scope.txt (or one `--module`), the operators are
tla_operators.py's, the mutants carry `lang: tla` and `run` judges them by
the `//formal` tests (small, then medium: `--tier small` stops at the first)
with the mutated module in the scratch tree. A mutant survives when every
test still passes (a known_bug test still finds its counterexample); one that
makes TLC fail with an error (a parse or evaluation error, not a violation)
is `invalid`. `generate --max-mutants N` takes N of the sample (seeded, the
operators in turn), `run --time-budget MIN` stops starting mutants after MIN
minutes; `changed --lang tla` mutates the definitions a git range touches.
"""

import argparse
import collections
import contextlib
import hashlib
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

import arid as arid_lib
import operators
import reach as reach_lib
import scope_graph
import tla_operators as tla

FUNCTION_KINDS = operators.FUNCTION_KINDS
PHASE_CALL = operators.PHASE_CALL
TOKEN = operators.TOKEN
span = operators.span
sane = operators.sane
callee_name = operators.callee_name

DEFAULT_SEED = 1
# The scheduled sweep's per-function bound and the per-push budget.
DEFAULT_PER_FUNCTION = 2
DEFAULT_BUDGET = 30
STATUSES = ("killed", "survived", "invalid", "suppressed", "error", "flaky")


def fail(message):
    """A tooling error: say so and exit with status 2 (not 1, which is a
    survivor under --fail-on-survivor)."""
    print(message, file=sys.stderr)
    raise SystemExit(2)


# ---- scope -----------------------------------------------------------------

def read_scope(path):
    """Returns [{file, target, rules: [(mode, args)]}]."""
    files = []
    for line in open(path, encoding="utf-8"):
        line = line.split("#", 1)[0].rstrip()
        if not line.strip():
            continue
        words = line.split()
        if words[0] == "file":
            files.append({"file": words[1], "target": words[2], "rules": []})
        elif words[0] in ("all", "names", "calls"):
            files[-1]["rules"].append((words[0], words[1:]))
        else:
            fail("scope.txt: cannot read %r" % line)
    return files


def read_tla_scope(path):
    """The module paths of tla_scope.txt (`module PATH` lines)."""
    modules = []
    with open(path, encoding="utf-8") as f:
        lines = f.read().splitlines()
    for line in lines:
        words = line.split("#", 1)[0].split()
        if not words:
            continue
        if len(words) != 2 or words[0] != "module":
            fail("tla_scope.txt: cannot read %r" % line.strip())
        modules.append(words[1])
    return modules


def default_killers(lang, tier):
    """The killer phases of a language: the C++ tests of //dcfs, or the
    `//formal` tests of the small tier and then (unless `--tier small`) the
    medium tier (a size filter applies to a whole invocation, so two)."""
    if lang != "tla":
        return "--config=fast //dcfs/... //fusewire/...;" \
            "//dcfs:dir_cache_fs_trace_test"
    small = "--config=fast //formal/..."
    if tier == "small":
        return small
    return small + ";--test_size_filters=small,medium //formal/..."


# ---- AST ------------------------------------------------------------------

class Walker:
    """Walks the concatenated JSON documents of one -ast-dump=json run.

    The dump prints a `file` only when it changes from the previous location
    it printed, so the current file is tracked in document order.
    """

    def __init__(self, main_file):
        self.main = main_file
        self.cur = None

    def note(self, loc):
        if not isinstance(loc, dict):
            return
        if "spellingLoc" in loc:
            self.note(loc["spellingLoc"])
            self.note(loc["expansionLoc"])
            return
        if "file" in loc:
            self.cur = loc["file"]

    def in_main(self):
        return self.cur is not None and os.path.normpath(self.cur).endswith(
            os.path.normpath(self.main))

    def spelling_in_main(self, loc):
        """Notes a location; True when its tokens are spelled in the main
        file (a macro argument is, a macro's body from a header is not)."""
        if not isinstance(loc, dict):
            return True
        if "spellingLoc" in loc:
            self.note(loc["spellingLoc"])
            in_main = self.in_main()
            self.note(loc["expansionLoc"])
            return in_main
        self.note(loc)
        return self.in_main()

    def visit(self, node, out):
        self.note(node.get("loc"))
        rng = node.get("range")
        here = self.in_main()
        node["_spell"] = True
        if rng:
            begin = self.spelling_in_main(rng.get("begin"))
            end = self.spelling_in_main(rng.get("end"))
            node["_spell"] = begin and end
        node["_main"] = here and self.in_main()
        if node.get("kind") in FUNCTION_KINDS:
            body = [c for c in node.get("inner", [])
                    if c.get("kind") == "CompoundStmt"]
            if body and node["_main"]:
                out.append(node)
        for child in node.get("inner", []):
            self.visit(child, out)


def parse_stream(data, main_file):
    """The function nodes (with bodies) of `main_file` in an AST dump."""
    walker = Walker(main_file)
    dec = json.JSONDecoder()
    pos = 0
    n = len(data)
    functions = []
    while True:
        while pos < n and data[pos] in " \r\n\t":
            pos += 1
        if pos >= n:
            break
        doc, pos = dec.raw_decode(data, pos)
        walker.visit(doc, functions)
    return functions


def namespace_of(path):
    """The namespace of the code in `path`, as the AST dump's filter."""
    return "bedrock::" if path.startswith("bedrock/") else "dcfs::"


def ast_dump_command(base, source_file, name_filter="dcfs::"):
    """The clang command that prints the AST of the functions whose name
    starts with `name_filter` as JSON (production and the tests alike)."""
    return base + ["-fsyntax-only", "-Xclang", "-ast-dump=json",
                   "-Xclang", "-ast-dump-filter=" + name_filter,
                   "-x", "c++", source_file]


def collect_calls(node, acc):
    if node.get("kind") in operators.CALL_KINDS:
        name = callee_name(node)
        if name:
            acc.append(name)
    for c in node.get("inner", []):
        collect_calls(c, acc)


def selected(fn, rules):
    name = fn.get("name", "")
    for mode, args in rules:
        if mode == "all":
            return True
        if mode == "names" and name in args:
            return True
        if mode == "calls":
            calls = []
            collect_calls(fn, calls)
            if any(re.search(args[0], c) for c in calls):
                return True
    return False


# ---- the mutants of a file -------------------------------------------------

def normalize(text):
    """Whitespace runs collapsed: the form that goes into a stable id."""
    return " ".join(text.split())


def stable_key(m):
    """The id of a mutant that survives edits elsewhere in the file: file,
    function, operator, before and after text, never line numbers."""
    return " | ".join([m["file"], m["function"] or "", m["op"],
                       normalize(m["before"]), normalize(m["replacement"])])


def count_omitted(skipped, reason, sites):
    """What a run leaves out is counted by reason, in `skipped` (a Counter
    that `generate --skipped-out` writes and `report` prints)."""
    if skipped is not None:
        skipped[reason] += len(list(sites))


def collect_mutants(functions, source, path, rules, arid=None, hunks=None,
                    ops=operators.ALL, skipped=None):
    """Every mutant of the selected functions, before sampling.

    `hunks` (the changed lines) restricts it to the functions they touch;
    `arid` (arid.Arid) removes the sites in arid nodes and functions. A
    mutant has `key` (stable_key) and `nth`, the order among the mutants of
    its file with the same key (so equivalent.txt can name one of two
    identical deletions). `ops` are the operators asked of the code;
    `skipped` (a Counter) gets the places an operator gave up on.
    """
    mutants, seen = [], set()
    counts = collections.Counter()
    for fn in functions:
        if not selected(fn, rules):
            continue
        why = arid.function_reason(fn.get("name")) if arid else None
        if why:
            count_omitted(skipped, "arid function: " + why,
                          operators.sites_in(fn, source, ops))
            continue
        wanted = True
        if hunks is not None:
            lines = function_lines(fn, source)
            wanted = lines is not None and touches(lines, hunks)
        arid_spans = arid.spans(fn, source) if arid else ()
        fn_span = span(fn)
        for site in operators.sites_in(fn, source, ops, skipped):
            if fn_span and not (fn_span[0] <= site.start
                                and site.end <= fn_span[1]):
                continue  # not in the function: an offset of a header
            why = arid_lib.overlaps(site, arid_spans)
            if why:
                count_omitted(skipped, "arid span: " + why, [site])
                continue
            ident = (path, site.start, site.end, site.replacement)
            if ident in seen:
                continue
            seen.add(ident)
            m = {"file": path, "function": fn.get("name"),
                 "line": source.count("\n", 0, site.start) + 1,
                 "operator": site.operator, "op": site.op,
                 "start": site.start, "end": site.end,
                 "replacement": site.replacement, "before": site.before}
            m["key"] = stable_key(m)
            # Counted over the file, for overloads share their name, and in
            # the functions that are not wanted too, so that a mutant has one
            # nth however it is asked for.
            counts[m["key"]] += 1
            m["nth"] = counts[m["key"]]
            if wanted:
                mutants.append(m)
    return mutants


# ---- sampling ----------------------------------------------------------------

def rank(seed, m):
    """A mutant's place in the seeded order: a hash of the seed and the
    mutant's stable id (and its `nth`), so it does not move when code
    elsewhere changes."""
    text = "%s:%s#%d" % (seed, m["key"], m.get("nth", 1))
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def operator_rank(seed, m):
    """Where the mutant's operator stands in its function's turn order: a
    hash of the seed, the function and the operator, so no operator is
    always first."""
    text = "%s:%s:%s:%s" % (seed, m["file"], m["function"], m["operator"])
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def take_turns(mutants, seed):
    """The mutants in the seeded order with the operators taking turns (the
    operators in a seeded order of their own), so that a cut keeps several
    operators represented and favors none."""
    groups = collections.defaultdict(list)
    for m in mutants:
        groups[m["operator"]].append(m)
    queues = [sorted(g, key=lambda m: rank(seed, m))
              for g in sorted(groups.values(),
                              key=lambda g: operator_rank(seed, g[0]))]
    ordered = []
    while any(queues):
        for q in queues:
            if q:
                ordered.append(q.pop(0))
    return ordered


def one_per_line(mutants, seed):
    """The lowest-ranked mutant of each source line."""
    best = {}
    for m in mutants:
        k = (m["file"], m["line"])
        if k not in best or rank(seed, m) < rank(seed, best[k]):
            best[k] = m
    return list(best.values())


def sample(mutants, seed, per_function=0):
    """At most one mutant per source line and `per_function` per function
    (0: no bound), in source order."""
    kept = one_per_line(mutants, seed)
    if per_function:
        by_function = collections.defaultdict(list)
        for m in kept:
            by_function[(m["file"], m["function"])].append(m)
        kept = [m for g in by_function.values()
                for m in take_turns(g, seed)[:per_function]]
    return sorted(kept, key=lambda m: (m["file"], m["start"], m["end"]))


def pick_budget(mutants, budget, seed):
    """(chosen, not_run): the first `budget` mutants of the seeded order."""
    ordered = take_turns(mutants, seed)
    chosen = sorted(ordered[:budget], key=lambda m: (m["file"], m["start"]))
    return chosen, len(ordered) - len(chosen)


# ---- groups: the scheduled rotation ----------------------------------------

def parse_group(text):
    """(k, n) of "K/N", 1 <= K <= N."""
    try:
        k, n = (int(x) for x in text.split("/"))
    except ValueError:
        fail("--group wants K/N, not %r" % text)
    if not 1 <= k <= n:
        fail("--group K/N wants 1 <= K <= N, not %r" % text)
    return k, n


def group_of(m, n):
    """The group (1..n) of a mutant: a hash of its stable key alone. Never a
    position or a seed, so code edited elsewhere moves no mutant to another
    group; two mutants of one key (`nth`) share a group."""
    digest = hashlib.sha256(m["key"].encode("utf-8")).hexdigest()
    return int(digest, 16) % n + 1


# ---- equivalent mutants ---------------------------------------------------

class EquivalentError(Exception):
    """equivalent.txt is malformed."""


REQUIRED = ("file", "function", "op", "before", "after", "reason")


def parse_equivalent(text):
    """The entries of equivalent.txt: one JSON object per line (a `#` line
    is a comment) with file, function, op, before, after (empty for a
    deletion) and a reason, and optionally `nth` (which of several identical
    mutants of the function)."""
    entries = []
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        try:
            entry = json.loads(line)
        except ValueError as e:
            raise EquivalentError("equivalent.txt:%d: %s" % (number, e))
        for field in REQUIRED:
            # `after` may be empty: a deletion (TLA's drop-step) replaces
            # its text with nothing.
            if not isinstance(entry.get(field), str) or (
                    field != "after" and not entry[field].strip()):
                raise EquivalentError(
                    "equivalent.txt:%d: %r needs a %s`%s`"
                    % (number, line[:60],
                       "string " if field == "after" else "non-empty ",
                       field))
        entries.append(entry)
    return entries


def load_equivalent(path):
    if not path or not os.path.exists(path):
        return []
    with open(path, encoding="utf-8") as f:
        return parse_equivalent(f.read())


def entry_matches(e, m):
    return (e["file"] == m["file"] and e["function"] == m["function"]
            and e["op"] == m["op"]
            and normalize(e["before"]) == normalize(m["before"])
            and normalize(e["after"]) == normalize(m["replacement"])
            and e.get("nth", m.get("nth", 1)) == m.get("nth", 1))


def suppression(m, entries):
    """The reason a mutant is a known equivalent, or None."""
    for e in entries:
        if entry_matches(e, m):
            return e["reason"]
    return None


def equivalent_warnings(entries, candidates):
    """What to tell the maintainer about entries that no longer pin one
    mutant: one that matches none (its code went) or several (it has no
    `nth`, so it also suppresses any identical mutant added later)."""
    warnings = []
    for e in entries:
        n = sum(1 for m in candidates if entry_matches(e, m))
        where = "%s %s %s `%s`" % (e["file"], e["function"], e["op"],
                                   one_line(e["before"], 40))
        if n == 0:
            warnings.append("equivalent.txt: %s matches no mutant: delete "
                            "it or re-key it" % where)
        elif n > 1:
            warnings.append("equivalent.txt: %s matches %d mutants: add "
                            "`nth`" % (where, n))
    return warnings


def entry_warnings(args, entries, found):
    """The warnings about entries that match no mutant, none when only some
    operators were asked for (`--operator`): an entry of another operator
    matches nothing then, which says nothing about its code."""
    if getattr(args, "operator", None):
        return []
    return equivalent_warnings(entries, found)


def split_suppressed(mutants, entries):
    """(live, suppressed): the mutants to run and those equivalent.txt
    lists (each given its `reason`)."""
    live, suppressed = [], []
    for m in mutants:
        reason = suppression(m, entries)
        if reason:
            suppressed.append(dict(m, reason=reason))
        else:
            live.append(m)
    return live, suppressed


# ---- changed code ---------------------------------------------------------

HUNK = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@")


def parse_hunks(diff):
    """The new-file line ranges [(first, last)] a `git diff -U0` touches."""
    ranges = []
    for line in diff.splitlines():
        m = HUNK.match(line)
        if not m:
            continue
        first = int(m.group(1))
        count = 1 if m.group(2) is None else int(m.group(2))
        # A pure deletion (count 0) sits between lines first and first + 1.
        ranges.append((first, first + count - 1) if count
                      else (first, first + 1))
    return ranges


def touches(fn_lines, hunks):
    first, last = fn_lines
    return any(a <= last and b >= first for a, b in hunks)


def normalize_range(workspace, rev_range):
    """A base the checkout does not have (the all-zero base of a new branch,
    or the old tip of a force-push, which the clone never fetches) means the
    tip against its parent; the run says so, because it is narrower than the
    push."""
    base, _, tip = rev_range.partition("..")
    if not tip:
        return rev_range
    known = subprocess.run(
        ["git", "rev-parse", "--verify", "--quiet", base + "^{commit}"],
        cwd=workspace, capture_output=True).returncode == 0
    if known:
        return rev_range
    print("mutate: base %s is not in this checkout; mutating the tip against "
          "its parent" % base, file=sys.stderr)
    return "%s~1..%s" % (tip, tip)


def changed_hunks(workspace, rev_range, path):
    rev_range = normalize_range(workspace, rev_range)
    diff = subprocess.run(
        ["git", "diff", "-U0", "--no-color", rev_range, "--", path],
        cwd=workspace, capture_output=True, text=True, check=True).stdout
    return parse_hunks(diff)


def function_lines(fn, source):
    """(first line, last line) of a function node, 1-based, or None."""
    sp = span(fn)
    if sp is None:
        return None
    return source.count("\n", 0, sp[0]) + 1, source.count("\n", 0, sp[1]) + 1


# ---- generate -------------------------------------------------------------

def bazel_command(args):
    """The program that runs Bazel: the gate in front of `--bazel`
    (docs/rules/process/parallelism-and-budget.md: every Bazel client goes
    through it), so that the disk check applies to these runs as to any
    other client's.
    It is the real workspace's gate, `--gate`, not the scratch copy's, which
    a mutant may change. The gate execs a program named `bazel` or
    `bazelisk` (tools/agents/bazel_gate.py, main)."""
    rc = getattr(args, "bazelrc", "")
    return ["python3", "-I", args.gate, args.bazel] + (
        ["--bazelrc=" + rc] if rc else [])


def bazel(args, workspace, *command, check=True):
    return subprocess.run(bazel_command(args) + list(command), cwd=workspace,
                          capture_output=True, check=check)


def prerequisites_args(target):
    """The bazel command that builds what compiling the target's sources
    needs and nothing else: generated headers (libfuse_config.h, ...) and
    the external sources, not the objects. They are downloaded: a build
    against a remote cache leaves a generated header there (a kernel's
    fuse.h) unwritten, and clang then finds the sysroot's older one."""
    return ["build", "--output_groups=compilation_prerequisites_INTERNAL_",
            "--remote_download_toplevel", target]


def build_prerequisites(args, workspace, target):
    """Build the target's generated headers; a failure is a tooling error."""
    p = bazel(args, workspace, *prerequisites_args(target), check=False)
    if p.returncode != 0:
        sys.stderr.write(p.stderr.decode(errors="replace")[-2000:])
        fail("bazel could not build the compile prerequisites of %s" % target)


def pick_action(actions, bin_dir, source):
    """The compile action of `source` in the configuration the build uses
    (whose `bin_dir` is `bazel-out/CONFIG/bin`): an aquery of a target lists
    its actions of every configuration, and only this one's generated
    headers (a kernel's, a library's) are built where its command looks for
    them."""
    prefix = bin_dir.rstrip("/") + "/"
    for a in actions:
        if source in a["arguments"] and any(
                prefix in x for x in a["arguments"]):
            return a["arguments"]
    return None


def compile_command(args, workspace, target, source):
    aq = bazel(args, workspace, "aquery", "--output=jsonproto",
               "mnemonic(CppCompile, %s)" % target).stdout
    info = bazel(args, workspace, "info", "bazel-bin").stdout.decode().strip()
    found = pick_action(json.loads(aq)["actions"],
                        "bazel-out" + info.split("/bazel-out", 1)[-1], source)
    if found is None:
        fail("no compile action for %s in %s" % (source, target))
    out, i = [], 0
    while i < len(found):
        if found[i] == "-MD":
            i += 1
        elif found[i] in ("-MF", "-o", "-c"):
            i += 2
        else:
            out.append(found[i])
            i += 1
    return out


def extended_sources(directory, src, seen=None):
    """The sources of the modules `src` extends (and theirs) found in
    `directory`: what their definitions do to the state tells a guard from
    an effect."""
    seen = set() if seen is None else seen
    out = []
    for name in tla.extends_of(src):
        path = os.path.join(directory, name + ".tla")
        if name in seen or not os.path.exists(path):
            continue
        seen.add(name)
        text = open(path, "rb").read().decode("latin-1")
        out.append(text)
        out.extend(extended_sources(directory, text, seen))
    return out


def tla_candidates(args):
    """Every mutant of the TLA+ modules of the scope (or of `args.module`),
    unsampled; with `args.changed`, only those of the definitions the git
    range touches. No Bazel and no clang: the scanner reads the source."""
    workspace = os.path.abspath(args.workspace)
    modules = read_tla_scope(args.scope)
    for wanted in getattr(args, "module", None) or []:
        if not os.path.exists(os.path.join(workspace, wanted)):
            fail("no module %s in %s" % (wanted, workspace))
    if getattr(args, "module", None):
        modules = list(args.module)
    try:
        arid = tla.TlaArid.parse(open(args.arid, encoding="utf-8").read())
        sets = tla.parse_sets(open(args.sets, encoding="utf-8").read())
    except tla.TlaError as e:
        fail(str(e))
    mutants = []
    for path in modules:
        full = os.path.join(workspace, path)
        if not os.path.exists(full):
            print("%s: not in this tree, skipped" % path, file=sys.stderr)
            continue
        directory = os.path.dirname(full)
        src = open(full, "rb").read().decode("latin-1")
        views = set()
        for name in sorted(os.listdir(directory)):
            if name.endswith(".cfg"):
                with open(os.path.join(directory, name), "rb") as f:
                    views |= tla.view_names_in(f.read().decode("latin-1"))
        hunks = None
        if args.changed:
            hunks = changed_hunks(workspace, args.changed, path)
            if not hunks:
                continue
        try:
            mutants.extend(tla.mutants_of(
                src, path, arid=arid, view_names=views, hunks=hunks,
                sets=sets, extended=extended_sources(directory, src)))
        except tla.TlaError as e:
            fail("%s: %s" % (path, e))
    return mutants


def graph_entries(args, workspace):
    """(entries, problems) of the files the build graph says are
    shipped (scope_graph.py); `--files` is a path prefix."""
    p = bazel(args, workspace, "query",
              'kind("cc_.* rule", //bedrock/... + //dcfs/... + //fusewire/...)',
              "--output=streamed_jsonproto", "--noimplicit_deps")
    rules = scope_graph.rules_from(p.stdout.decode())
    listed = subprocess.run(
        ["git", "ls-files", "-z", "--", "bedrock", "dcfs", "fusewire"],
        cwd=workspace,
        capture_output=True, check=True).stdout.decode().split("\0")
    def read(path):
        try:
            with open(os.path.join(workspace, path), "rb") as f:
                return f.read()
        except OSError:
            return None
    entries, problems = scope_graph.entries_for(
        rules, [f for f in listed if f], getattr(args, "files", ""), read)
    for entry in entries:
        entry["rules"] = [("all", [])]
    return entries, problems


class ParseFailure(Exception):
    """clang refused the file, or its dump holds none of its functions: the
    file is named in the report. Any other failure (a build, a download, a
    missing compile action) is `fail`, which ends the run."""


def mutants_of_entry(args, workspace, execroot, entry, arid, ops, skipped,
                     commands):
    """The mutants of one file of the scope: its AST from the compile
    command of the file (or, for a header, of `compile_source`)."""
    source_path = os.path.join(workspace, entry["file"])
    # Offsets are bytes.
    source = open(source_path, "rb").read().decode("latin-1")
    compile_source = entry.get("compile_source", entry["file"])
    key = (entry["target"], compile_source)
    if key not in commands:
        commands[key] = compile_command(args, workspace, entry["target"],
                                        compile_source)
    # The sources and generated headers must be in the execroot before clang
    # runs (a cold checkout has none of them), and those of the target built
    # last are the ones that stay (an earlier target's sqlite3.h was gone
    # when a header came back to it), so a target is prepared again when
    # another came between.
    if commands.get("prepared") != entry["target"]:
        build_prerequisites(args, workspace, entry["target"])
        commands["prepared"] = entry["target"]
    t = time.time()
    p = subprocess.run(ast_dump_command(commands[key], compile_source,
                                        namespace_of(entry["file"])),
                       cwd=execroot, capture_output=True)
    if p.returncode != 0:
        sys.stderr.write(p.stderr.decode()[-2000:])
        raise ParseFailure("could not be parsed (above)")
    print("%s: AST dump %d MB in %.0fs" % (
        entry["file"], len(p.stdout) >> 20, time.time() - t),
        file=sys.stderr)
    functions = parse_stream(p.stdout.decode("utf-8", "replace"),
                             entry["file"])
    if entry["file"].endswith(".h") and not functions and re.search(
            r"\bif\s*\(", source):
        # An #include inside an inactive #if, say: the text has branches
        # and the dump holds none of them.
        raise ParseFailure("its text has an `if (` and the AST dump holds "
                           "no function of it")
    hunks = None
    if args.changed:
        hunks = changed_hunks(workspace, args.changed, entry["file"])
    found = collect_mutants(functions, source, entry["file"],
                            entry["rules"], arid, hunks, ops, skipped)
    for m in found:
        # What the killers are told from: the library the file belongs to,
        # not the one whose compile command dumped it.
        m["target"] = entry.get("owner", entry["target"])
    print("%s: %d functions, %d mutants" % (
        entry["file"], len(functions), len(found)), file=sys.stderr)
    return found


def candidates(args):
    """Every mutant of the scope, unsampled (restricted to the functions
    the git range `args.changed` touches, if any)."""
    if getattr(args, "lang", "cpp") == "tla":
        return tla_candidates(args)
    workspace = os.path.abspath(args.workspace)
    execroot = bazel(args, workspace, "info",
                     "execution_root").stdout.decode().strip()
    arid = arid_lib.Arid.load(args.arid) if args.arid else None
    ops = chosen_operators(getattr(args, "operator", None))
    skipped = collections.Counter()
    mutants = []
    problems = [] if getattr(args, "from_graph", False) else None
    if problems is None:
        entries = read_scope(args.scope)
    else:
        entries, problems = graph_entries(args, workspace)
    commands = {}
    for entry in entries:
        try:
            found = mutants_of_entry(args, workspace, execroot, entry, arid,
                                     ops, skipped, commands)
        except ParseFailure as e:
            # A file that cannot be parsed is named, never left out in
            # silence (--from-graph); a hand-kept scope stops at it.
            if problems is None:
                fail("clang failed on %s: %s" % (entry["file"], e))
            problems.append((entry["file"], str(e)))
            continue
        mutants.extend(found)
    if getattr(args, "problems_out", ""):
        with open(args.problems_out, "w", encoding="utf-8") as f:
            f.write("".join("%s: %s\n" % p for p in problems or []))
    for path, why in problems or []:
        print("NOT MUTATED %s: %s" % (path, why), file=sys.stderr)
    for reason, count in sorted(skipped.items()):
        print("no mutant made for %d: %s" % (count, reason), file=sys.stderr)
    if getattr(args, "skipped_out", ""):
        with open(args.skipped_out, "w", encoding="utf-8") as f:
            json.dump(dict(sorted(skipped.items())), f)
    return mutants


def chosen_operators(names):
    """The operators of `--operator NAME` (repeatable), or `ALL` for none."""
    if not names:
        return operators.ALL
    known = {op.name: op for op in operators.ALL + operators.OPTIONAL}
    unknown = [n for n in names if n not in known]
    if unknown:
        fail("no operator %s (there are %s)" % (
            ", ".join(unknown), ", ".join(sorted(known))))
    return tuple(known[n] for n in names)


def plan(found, entries, seed, per_function):
    """(live, suppressed): the equivalent mutants split off first, so that
    they take no line or function slot from the others, then the sample."""
    live, suppressed = split_suppressed(found, entries)
    return sample(live, seed, per_function), suppressed


def select_changed(found, entries, seed, max_mutants):
    """(chosen, suppressed, not_run) of `changed`. With a budget: the
    seeded one-per-line sample, then the first `max_mutants` of the seeded
    order. With `max_mutants` 0: every candidate, no sample and no seed,
    in source order, so what runs depends on the code alone."""
    if not max_mutants:
        live, suppressed = split_suppressed(found, entries)
        return (sorted(live, key=lambda m: (m["file"], m["start"], m["end"])),
                suppressed, 0)
    live, suppressed = plan(found, entries, seed, 0)
    chosen, not_run = pick_budget(live, max_mutants, seed)
    return chosen, suppressed, not_run


def number(mutants):
    for i, m in enumerate(mutants, 1):
        m["id"] = i
    return mutants


def count_by(mutants, field="operator"):
    return dict(sorted(collections.Counter(m[field] for m in mutants).items()))


def check_group_args(args):
    """(k, n); a sample, seed or budget has no place with a group."""
    k, n = parse_group(args.group)
    for name, given in (("--seed", getattr(args, "seed", None) is not None),
                        ("--per-function",
                         getattr(args, "per_function", None) is not None),
                        ("--max-mutants", getattr(args, "max_mutants", 0)),
                        ("--all", getattr(args, "all", False)),
                        ("--changed", getattr(args, "changed", ""))):
        if given:
            fail("--group takes every mutant of the group: no %s" % name)
    return k, n


def generate_group(found, entries, k, n):
    """The mutants of group K of N: every candidate, no choice."""
    if len({(m["key"], m["nth"]) for m in found}) != len(found):
        fail("two mutants share a key and nth, by which the rotation's report "
             "tells them apart")
    live, suppressed = split_suppressed(found, entries)
    mine = [m for m in live + suppressed if group_of(m, n) == k]
    return sorted(mine, key=lambda m: (m["file"], m["start"], m["end"]))


def generate(args):
    args.changed = getattr(args, "changed", None)
    args.all = getattr(args, "all", False)
    group = getattr(args, "group", "")
    if group:
        k, n = check_group_args(args)
    else:
        args.seed = DEFAULT_SEED if args.seed is None else args.seed
        if args.per_function is None:
            args.per_function = DEFAULT_PER_FUNCTION
        print("seed %d (--seed), per function %d (--per-function)" % (
            args.seed, args.per_function), file=sys.stderr)
    found = candidates(args)
    entries = load_equivalent(getattr(args, "equivalent", ""))
    # One equivalent.txt for both languages: an entry is for the mutants of
    # its file's language.
    is_tla = getattr(args, "lang", "cpp") == "tla"
    entries = [e for e in entries if e["file"].endswith(".tla") == is_tla]
    for warning in entry_warnings(args, entries, found):
        print(warning, file=sys.stderr)
    if group:
        mutants = generate_group(found, entries, k, n)
    elif args.all:
        mutants = found
    else:
        live, suppressed = plan(found, entries, args.seed, args.per_function)
        if getattr(args, "max_mutants", 0):
            live, _ = pick_budget(live, args.max_mutants, args.seed)
        # The suppressed ones go along (without a slot), so that `run` can
        # count them.
        mutants = sorted(live + suppressed,
                         key=lambda m: (m["file"], m["start"], m["end"]))
    number(mutants)
    json.dump(mutants, open(args.out, "w"), indent=1)
    print("%d candidates, %d %s: %s" % (
        len(found), len(mutants), "in group " + group if group else "sampled",
        count_by(mutants)), file=sys.stderr)


# ---- run ------------------------------------------------------------------

def copy_tree(workspace, dest):
    files = subprocess.run(
        ["git", "ls-files", "-co", "--exclude-standard", "-z"],
        cwd=workspace, capture_output=True, check=True).stdout
    tar = subprocess.Popen(["tar", "--null", "-T", "-", "-cf", "-"],
                           cwd=workspace, stdin=subprocess.PIPE,
                           stdout=subprocess.PIPE)
    ext = subprocess.Popen(["tar", "-x", "-C", dest], stdin=tar.stdout)
    tar.stdin.write(files)
    tar.stdin.close()
    ext.wait()
    tar.wait()
    rc = os.path.join(workspace, "user.bazelrc")
    if os.path.exists(rc):
        shutil.copy(rc, dest)


def shard_of(mutants, k, n):
    """The k-th (1-based) of n shards of the id-ordered mutants.

    A shard of C++ is a contiguous slice, so that its baseline runs only the
    killers of its own files. The killers of TLA+ are the same for each module,
    so its mutants are dealt out in turn: a survivor costs a run of them all,
    and a slice of a module with many took 5.2 hours beside one of 1.1
    (2026-12-26)."""
    mutants = sorted(mutants, key=lambda m: m["id"])
    if any(m.get("lang") == "tla" for m in mutants):
        return mutants[k - 1::n]
    return mutants[(k - 1) * len(mutants) // n:k * len(mutants) // n]


def exit_code(results, fail_on_survivor):
    """2 on a tooling error, 1 on a survivor if asked to, else 0."""
    if any(r["status"] == "error" for r in results):
        return 2
    if fail_on_survivor and any(r["status"] == "survived" for r in results):
        return 1
    return 0


# ---- reporting ------------------------------------------------------------

def operator_of(r):
    return r.get("operator") or r["op"].split()[0]


def summarize(results, wall=None):
    """{operators: {name: {status: n}}, total: {status: n}, run, seconds,
    per_hour}: `seconds` is the time spent on mutants that ran, and
    `per_hour` mutants per hour of it (per runner, so a sharded sweep's
    figure is one runner's)."""
    per = collections.defaultdict(collections.Counter)
    total = collections.Counter()
    for r in results:
        per[operator_of(r)][r["status"]] += 1
        total[r["status"]] += 1
    ran = [r for r in results if r["status"] != "suppressed"]
    seconds = wall if wall else sum(r.get("seconds", 0) for r in ran)
    return {"operators": {k: dict(v) for k, v in sorted(per.items())},
            "total": dict(total), "run": len(ran),
            "seconds": round(seconds),
            "per_hour": round(len(ran) * 3600 / seconds, 1) if seconds else 0}


def format_summary(summary, not_run=0, not_run_time=0, not_run_disk=0):
    """The summary as a Markdown table."""
    lines = ["| operator | " + " | ".join(STATUSES) + " | total |",
             "|---|" + "---:|" * (len(STATUSES) + 1)]
    rows = list(summary["operators"].items()) + [("**all**",
                                                  summary["total"])]
    for name, counts in rows:
        cells = [str(counts.get(s, 0)) for s in STATUSES]
        lines.append("| %s | %s | %d |" % (
            name, " | ".join(cells), sum(counts.values())))
    lines.append("")
    lines.append("%d mutants ran in %ds: %.1f mutants per hour%s" % (
        summary["run"], summary["seconds"], summary["per_hour"],
        ("; %d not run (over the budget)" % not_run if not_run else "")
        + ("; %d not run (time budget)" % not_run_time
           if not_run_time else "")
        + ("; %d not run (disk nearly full)" % not_run_disk
           if not_run_disk else "")))
    return "\n".join(lines)


def one_line(text, limit=70):
    text = normalize(text)
    return text if len(text) <= limit else text[:limit - 3] + "..."


def survivor_line(r):
    """`SURVIVOR file:line in function: operator: old -> new`."""
    if r.get("operator") == "drop-branch":
        # The replacement is the condition kept and made constant.
        return "SURVIVOR %s:%d in %s: %s: `%s`" % (
            r["file"], r["line"], r["function"], r["op"],
            one_line(r["before"], 100))
    diff = tla.token_diff if r.get("lang") == "tla" else operators.token_diff
    old, new = diff(r["before"], r["replacement"])
    return "SURVIVOR %s:%d in %s: %s: `%s` -> `%s`" % (
        r["file"], r["line"], r["function"], r["op"], one_line(old),
        one_line(new))


def format_survivors(results):
    """Survivors (and errors) grouped by function: a header line per
    function, then `SURVIVOR file:line in function: operator: diff` for each,
    the diff being the tokens that changed."""
    lines = []
    groups = collections.defaultdict(list)
    for r in results:
        if r["status"] == "survived":
            groups[(r["file"], r["function"])].append(r)
    for (path, function), rs in sorted(groups.items()):
        lines.append("== %s %s: %d survivor%s" % (
            path, function, len(rs), "" if len(rs) == 1 else "s"))
        for r in sorted(rs, key=lambda r: r["line"]):
            lines.append(survivor_line(r))
    for r in results:
        if r["status"] == "invalid" and r.get("lang") == "tla":
            lines.append("INVALID %s:%d in %s: %s: %s" % (
                r["file"], r["line"], r["function"], r["op"],
                one_line(r.get("detail", ""), 100)))
        if r["status"] == "flaky":
            lines.append("FLAKY mutant %d %s:%d in %s: %s failed once and "
                         "passed on a rerun" % (r["id"], r["file"], r["line"],
                                                r["function"], r["killer"]))
        if r["status"] == "error":
            lines.append("ERROR mutant %d %s:%d: %s" % (
                r["id"], r["file"], r["line"],
                r.get("tail", "")[-300:].replace("\n", " ")))
    return lines


def install_sigterm():
    """SIGTERM raises SystemExit, so that `finally` removes the scratch
    tree and its Bazel output base (a killed sweep once left 16 GB)."""
    def handler(signum, frame):
        raise SystemExit(128 + signum)
    signal.signal(signal.SIGTERM, handler)


def rmtree_force(path):
    """Remove a tree even if Bazel left read-only directories in it."""
    for root, dirs, _ in os.walk(path):
        for d in dirs:
            try:
                os.chmod(os.path.join(root, d), 0o755)
            except OSError:
                pass
    shutil.rmtree(path, ignore_errors=True)


def cleanup(args, src, startup, scratch):
    """Expunge the scratch tree's Bazel output base and remove the tree."""
    if os.path.isdir(src):
        try:
            subprocess.run(bazel_command(args) + startup +
                           ["clean", "--expunge"],
                           cwd=src, capture_output=True)
        except OSError as e:  # no bazel to run: still remove the tree
            print("clean --expunge failed: %s" % e, file=sys.stderr)
    rmtree_force(scratch)


# No mutant starts with less free than this. Each one leaves its object, the
# programs and guest images linked from it and their results in the disk
# cache, which Bazel trims only while a server idles (--trim-disk-cache takes
# them out). A test that meets a full disk fails, and its confirming run too:
# a false kill. chosen: above the bound below which bazel_gate.py refuses to
# run Bazel, far below what a runner starts with (111 GB, run 51371972206).
DISK_FLOOR_BYTES = 16 * 1024**3


# `bazel test` of tests named by label: a label this platform cannot run (a
# fixture that is incompatible everywhere, say) is skipped, as `//...` skips
# it; without the flag it ends the invocation before any test.
TEST = ["test", "--skip_incompatible_explicit_targets"]


def disk_cache_entries(directory):
    """The paths of the entries of the Bazel disk cache in `directory`."""
    entries = set()
    for kind in ("ac", "cas"):
        for top, _, names in os.walk(os.path.join(directory, kind)):
            entries.update(os.path.join(top, name) for name in names)
    return entries


def trim_disk_cache(directory, keep):
    """Removes from the Bazel disk cache in `directory` what is not in `keep`:
    what the mutant that has just ended built, which nothing asks for again.
    An entry another program removed first is no error."""
    for entry in disk_cache_entries(directory) - keep:
        try:
            os.remove(entry)
        except FileNotFoundError:
            pass


def free_disk(path):
    """Bytes free for this user on the file system of `path`."""
    return shutil.disk_usage(path).free


# Two, for a machine that does other work too; a runner that does nothing else
# passes `--jobs` with its CPUs.
DEFAULT_JOBS = 2

# The exit status of a phase that ran out of time, which Bazel never gives.
# Not a kill: a test that hangs is named by Bazel, within its own limit, so
# this is an invocation of slow tests, whose verdicts are unknown.
OUT_OF_TIME = -1


def jobs_flags(args):
    """How much of a mutant's build and tests runs at once (`--jobs`)."""
    jobs = getattr(args, "jobs", DEFAULT_JOBS)
    return [f"--jobs={jobs}", f"--local_test_jobs={jobs}"]


def run_phases(args, src, phases, timeout, startup=(), keep_going=False):
    """(exit status, output) of the killer phases in order, stopping at the
    first that does not pass; OUT_OF_TIME for one that takes over `timeout`.
    No call names a disk cache: all use the one `.bazelrc` sets, for Bazel
    runs every action again when --disk_cache changes between builds.
    `keep_going` runs every test that can run, so that one invocation names
    all that fail (a batch of mutants)."""
    rc, tail = 0, ""
    for killers in phases:
        try:
            p = subprocess.run(
                bazel_command(args) + list(startup) + [
                    *TEST, "--keep_going" if keep_going
                    else "--notest_keep_going", "--test_output=errors",
                    *jobs_flags(args)] + killers,
                cwd=src, capture_output=True, timeout=timeout)
            rc = p.returncode
            tail = (p.stdout + p.stderr).decode("utf-8", "replace")
        except subprocess.TimeoutExpired:
            rc, tail = OUT_OF_TIME, "out of time after %d s: %s" % (
                timeout, " ".join(killers)[:200])
        if rc != 0:
            break
    return rc, tail


def confirm_kill(args, src, startup, target, timeout):
    """True when `target` fails again with its cached result ignored: a
    test that failed once and passes now is flaky, not a kill."""
    try:
        p = subprocess.run(
            bazel_command(args) + list(startup) + [
                *TEST, "--nocache_test_results", "--test_output=errors",
                *jobs_flags(args), target],
            cwd=src, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return True
    return p.returncode != 0


def judge(rc, tail, m):
    """(status, killer) of one mutant from Bazel's exit status: 0 all
    passed (survived), 3 a test failed or timed out (killed), 1 a build
    error: invalid when the compiler's error is in the mutated file,
    otherwise a tooling error (a broken build elsewhere would make every
    mutant look invalid); 4 (no test ran), OUT_OF_TIME and the rest are
    errors."""
    if rc == 0:
        return "survived", ""
    if rc == 3:
        found = re.findall(r"^(?:FAIL|TIMEOUT):\s+(//\S+)", tail, re.M)
        return "killed", found[0] if found else ""
    if rc == 1 and re.search(re.escape(m["file"]) + r":\d+:\d+: error",
                             tail):
        return "invalid", ""
    return "error", ""


SEMANTIC_STATUS = {0, 11, 12, 13}  # none, deadlock, safety, liveness
VIOLATION = re.compile(
    r"^Error: (Invariant .* is violated|Action property .* is violated"
    r"|Temporal propert\w+ (were|was) violated|Deadlock reached"
    r"|The behavior up to this point|The following behavior constitutes"
    r"|Model checking completed)")
TLC_ERROR_MARKERS = re.compile(
    r"Fatal errors while parsing|Parsing or semantic analysis failed"
    r"|Semantic errors:|Lexical errors")


def first_failure(tail):
    """(target, is_timeout) of the first failed test in Bazel's output. A
    model that takes too long fails its action, and so has no test result."""
    m = re.search(r"^ERROR: .*Checking the model of (//\S+) failed", tail, re.M)
    if m and "tlc_run: TLC did not end by itself within" in tail:
        return m.group(1), True
    m = re.search(r"^(FAIL|TIMEOUT):\s+(//\S+)", tail, re.M)
    return (m.group(2), m.group(1) == "TIMEOUT") if m else ("", False)


def failure_block(tail, target):
    """The output Bazel printed for one failed test (`--test_output=errors`),
    or the whole tail when it is not found."""
    marker = "Test output for %s:" % target
    at = tail.find(marker) if target else -1
    if at < 0:
        return tail
    rest = tail[at + len(marker):]
    nxt = rest.find("Test output for //")
    return rest if nxt < 0 else rest[:nxt]


def tla_error_line(block):
    """The first line of a failed test's output that says TLC itself failed
    (as opposed to finding a violation), or None."""
    status = re.findall(r"tlc_test: TLC exited with status (\d+)", block)
    lines = block.splitlines()
    first = next((l for l in lines if TLC_ERROR_MARKERS.search(l)
                  or (l.startswith("Error:") and not VIOLATION.match(l))),
                 None)
    if status:
        if int(status[-1]) in SEMANTIC_STATUS:
            return None
        return first or "TLC exited with status %s" % status[-1]
    return first


def judge_tla(rc, tail, m):
    """(status, killer) of one TLA+ mutant from Bazel's exit status: 0
    survived; 3 a test failed or timed out, or 1 for a model that takes too
    long: `killed` (also a known_bug test that no longer finds its
    counterexample), unless TLC itself failed with an error rather than a
    violation (`invalid`: a parse, type or evaluation error of the mutant);
    anything else is a tooling error."""
    if rc == 0:
        return "survived", ""
    target, too_long = first_failure(tail)
    if rc == 1 and too_long:
        return "killed", target
    if rc != 3:
        return "error", ""
    if tla_error_line(failure_block(tail, target)):
        return "invalid", ""
    return "killed", target


def needs_confirm(lang, tail):
    """Whether a kill is rerun with its cached result ignored: a C++ test
    may be flaky; TLC is deterministic, so a TLA+ kill is rerun only when
    it was a timeout (load can cause one)."""
    if lang != "tla":
        return True
    return first_failure(tail)[1]


# ---- who notices (russ, 2026-12-25) ---------------------------------------

# The operators whose killers are sorted by kind: a branch nobody notices
# can go, and one only a test linking the library notices may be a unit
# test of what an end-to-end test of the daemon would also show.
WHO_NOTICES = ("drop-branch",)
EDGE = re.compile(r'^\s*"([^"]+)" -> "([^"]+)"')
DAEMON_QUERY = 'attr(srcs, "dcfs:main.cc", kind(cc_binary, //dcfs/...))'
KILLER_TESTS = ('attr(size, small, tests(//dcfs/... + //fusewire/...)) + '
                '//dcfs:dir_cache_fs_trace_test')
OUTSIDE_TESTS = ('attr(size, small, rdeps(//dcfs/... + //fusewire/... + '
                 '//test/..., %s))')


def parse_graph(text):
    """{label: {labels it depends on}} of `bazel query --output=graph
    --nograph:factored`."""
    edges = collections.defaultdict(set)
    for line in text.splitlines():
        m = EDGE.match(line)
        if m:
            edges[m.group(1)].add(m.group(2))
    return edges


def reaches(edges, start, goal, cut=frozenset()):
    """True when `goal` is reachable from `start` without passing a label
    of `cut`."""
    seen, todo = {start}, [start]
    while todo:
        node = todo.pop()
        if node == goal:
            return True
        for nxt in edges.get(node, ()):
            if nxt not in seen and nxt not in cut:
                seen.add(nxt)
                todo.append(nxt)
    return False


def kind_of(edges, test, library, daemons):
    """`inside` when the test reaches the library without passing a daemon
    (its own binary links the library under test), `outside` when it
    reaches it only through a daemon (the finished binary is data of its
    image), None when it does not reach it. From the build graph, never from
    names; the daemon is a cc_binary of dcfs/main.cc."""
    if reaches(edges, test, library, frozenset(daemons)):
        return "inside"
    if reaches(edges, test, library):
        return "outside"
    return None


def query_labels(args, src, startup, expression):
    p = subprocess.run(
        bazel_command(args) + list(startup) + [
            "query", expression, "--output=label"],
        cwd=src, capture_output=True)
    if p.returncode != 0:
        fail("bazel query failed: %s" % p.stderr.decode(
            errors="replace")[-1000:])
    return [l for l in p.stdout.decode().splitlines() if l.startswith("//")]


def notices(lang, m):
    """Whether the report says which kind of test notices the mutant."""
    return bool(lang == "cpp" and m.get("operator") in WHO_NOTICES
                and m.get("target"))


def kinds_of_tests(args, src, startup, library):
    """{kinds: {test: kind} of the killers' tests and the small outside
    ones, outside: the small outside tests to run first, not_run: {size:
    how many tests that run a daemon the usual killers never run, usual: the
    usual killers}} for the
    library `//dcfs:x`, from one query of the build graph."""
    daemons = query_labels(args, src, startup, DAEMON_QUERY)
    small = OUTSIDE_TESTS % ("set(%s)" % " ".join(daemons))
    outside = query_labels(
        args, src, startup,
        "%s except attr(tags, \"\\bmanual\\b\", %s)" % (small, small))
    killers = query_labels(args, src, startup, KILLER_TESTS)
    both = "set(%s)" % " ".join(sorted(set(killers) | set(outside)))
    p = subprocess.run(
        bazel_command(args) + list(startup) + [
            "query", "filter('^//', deps(%s))" % both, "--output=graph",
            "--nograph:factored", "--noimplicit_deps"],
        cwd=src, capture_output=True)
    if p.returncode != 0:
        fail("bazel query failed: %s" % p.stderr.decode(
            errors="replace")[-1000:])
    edges = parse_graph(p.stdout.decode())
    kinds = {t: kind_of(edges, t, library, daemons)
             for t in sorted(set(killers) | set(outside))}
    # Not manual, as `bazel test //test/...` takes them.
    not_run = {}
    for size in ("medium", "large", "enormous"):
        found = OUTSIDE_TESTS.replace("small", size) % (
            "set(%s)" % " ".join(daemons))
        not_run[size] = len(query_labels(
            args, src, startup, "%s except attr(tags, \"\\bmanual\\b\", %s)"
            % (found, found)))
    return {"kinds": kinds, "not_run": not_run, "usual": sorted(killers),
            "outside": [t for t in outside if kinds[t] == "outside"]}


def failing_tests(tail):
    """Every test Bazel says failed or timed out, in order."""
    return re.findall(r"^(?:FAIL|TIMEOUT):\s+(//\S+)", tail, re.M)


def tests_ran(known):
    """Which tests a mutant "nobody notices" got through, from its
    `tests_run`: the heading of the list a branch is deleted from has to say
    how far the tests reach."""
    if not known:
        return "(which tests ran is not recorded)"
    small = known["outside_small"]
    ran = known["outside"]
    not_run = known["not_run"]
    return ("by the usual killers (the small tests of //dcfs and the trace "
            "test, %d of them linking the library), %s; never the %d "
            "medium, %d large and %d enormous tests that run a daemon" % (
                known["inside"],
                "and the %d small tests of //test that run a daemon" % ran
                if ran else "and no test of //test (the %d small ones that "
                "run a daemon only with --outside-tests)" % small,
                not_run["medium"], not_run["large"], not_run["enormous"]))


def format_who_noticed(results):
    """Three lists of the mutants of WHO_NOTICES: nobody notices (a branch
    that can go), only tests that link the library (with how many), and
    tests of the finished daemon."""
    mine = [r for r in results if operator_of(r) in WHO_NOTICES
            and r["status"] in ("killed", "survived")]
    if not mine:
        return []
    nobody = [r for r in mine if r["status"] == "survived"]
    inside = [r for r in mine if r.get("killer_kind") == "inside"]
    outside = [r for r in mine if r.get("killer_kind") == "outside"]
    other = [r for r in mine if r["status"] == "killed"
             and r.get("killer_kind") not in ("inside", "outside")]
    where = lambda r: "%s:%d in %s: %s: `%s`" % (
        r["file"], r["line"], r["function"], r["op"],
        one_line(r["before"], 60))
    # A heading for each set of tests: it differs from library to library.
    by_tests = {}
    for r in nobody:
        by_tests.setdefault(tests_ran(r.get("tests_run")), []).append(r)
    lines = [] if nobody else ["== nobody notices (0)"]
    for tests, some in by_tests.items():
        lines.append("== nobody notices (%d) %s" % (len(some), tests))
        lines += ["  " + where(r) for r in some]
    ran = any(r.get("outside_ran") for r in mine)
    lines.append("== only tests that link the library notice (%d)%s" % (
        len(inside), "" if ran else "; no outside test was run"))
    for r in inside:
        found = r.get("killers")
        how = ("killed by %s; not counted" % r["killer"] if found is None
               else "%d test%s" % (len(found), "" if len(found) == 1
                                   else "s"))
        lines.append("  %s: %s%s" % (where(r), how, "; outside tests not "
                     "known to pass" if r.get("outside_unknown") else ""))
    lines.append("== tests of the finished daemon notice (%d)" % len(outside))
    lines += ["  %s: %s" % (where(r), r["killer"]) for r in outside]
    if other:
        lines.append("== killed, kind unknown (%d)" % len(other))
        lines += ["  " + where(r) for r in other]
    return lines


def outside_phase(tests):
    """The killer phase of the small tests of the finished daemon."""
    return ["--config=fast"] + tests


def judge_by_kind(args, src, startup, phases, library_kinds, m, timeout):
    """(rc, tail, kind, outside_ran) of one mutant of WHO_NOTICES: the tests
    of the finished daemon first (`--outside-tests`), for a mutant that
    one of them kills is then known by the first failure, and one that
    none kills has run all of them, the cost of knowing; then the usual
    killers. `kind` is the graph's kind of the test that failed (not of the
    phase it was in: a usual killer can reach the library only through a
    daemon), "unknown" when the graph does not know it, None when no test
    failed."""
    outside = library_kinds["outside"]
    ran = bool(getattr(args, "outside_tests", False) and outside)
    rc = 0
    if ran:
        rc, tail = run_phases(
            args, src, [outside_phase(outside)], timeout, startup)
    if rc == 0:
        rc, tail = run_phases(args, src, phases, timeout, startup)
    if rc != 3:
        return rc, tail, None, ran
    status, killer = judge(rc, tail, m)
    return rc, tail, library_kinds["kinds"].get(killer) or "unknown", ran


def count_inside_killers(args, src, startup, tests, timeout):
    """Every one of the tests that link the library (`tests`) that fails on
    the mutant: Bazel's --keep_going over them. Tests that passed before
    are cached, so it costs the ones that fail and the ones not run yet."""
    if not tests:
        return []
    try:
        p = subprocess.run(
            bazel_command(args) + list(startup) + [
                *TEST, "--keep_going", "--test_output=errors",
                *jobs_flags(args), "--test_size_filters=small,medium"] + tests,
            cwd=src, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return None  # not counted: the number is unknown, not zero
    if p.returncode not in (0, 3):
        return None  # a build failed, say: no test ran, which is not zero
    return failing_tests((p.stdout + p.stderr).decode("utf-8", "replace"))


# ---- --reach: the tests that can notice first (russ, 2026-12-25) -----------
#
# Phase A, for each mutant: the tests that saw the side of its condition the
# mutant needs (reach.py), outside tests first, then the usual killers. A kill
# there is a kill. What A does not kill goes to phase B, in batches: the
# mutants of a batch in one tree and the whole set of tests once, with
# --keep_going. Some fail: the batch is split in two, and so on, until each
# red has its mutant. All pass: each runs once more alone, since one mutant can
# hide another; only what passes alone is a survivor. A is only an order:
# a mutant that survives it is judged by every test, so what A leaves out
# (a line without data, a test whose file was refused) costs time, not a
# verdict.

TRACE_TEST = "//dcfs:dir_cache_fs_trace_test"
# Mutants confirmed in one tree: the size the brief for --reach named
# (russ's session, 2026-12-25); `--batch` changes it.
DEFAULT_BATCH = 20


def load_reach(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def reached(reach, known, m):
    """(outside tests, usual killers) of `known` (`kinds_of_tests`) that saw
    the side of the condition of `m` which the mutant needs: the true side
    for one that makes it always false, the false side for the other. A line
    without branch records is judged by the tests that ran it."""
    info = reach["lines"].get("%s:%d" % (m["file"], m["line"]), {})
    side = "true" if " never " in m["op"] else "false"
    seen = {reach["tests"][i] for i in info.get(side, info.get("ran", ()))}
    return ([t for t in known["outside"] if t in seen],
            [t for t in known["usual"] if t in seen])


def judge_reached(args, src, startup, phases, known, m, reach, timeout):
    """(rc, tail, kind, outside_ran, complete) of phase A: the outside tests
    that saw the side, then the usual killers that did. `complete` is that
    every outside test has run, so that a kill by a test linking the
    library needs no more outside tests. `phases` is the usual set, of which
    only the labels of the usual killers that saw the side are run."""
    outside, usual = reached(reach, known, m)
    ran = [outside_phase(outside)] if outside else []
    small = [t for t in usual if t != TRACE_TEST]
    if small:
        ran.append(["--config=fast"] + small)
    if TRACE_TEST in usual:
        ran.append([TRACE_TEST])
    rc, tail = run_phases(args, src, ran, timeout, startup) if ran else (
        0, "")
    complete = len(outside) == len(known["outside"])
    if rc != 3:
        return rc, tail, None, bool(outside), complete
    status, killer = judge(rc, tail, m)
    return (rc, tail, known["kinds"].get(killer) or "unknown",
            bool(outside), complete)


def overlap(a, b):
    return a["file"] == b["file"] and (
        a["start"] < b["end"] and b["start"] < a["end"]
        or (a["start"], a["end"]) == (b["start"], b["end"]))


def batches(mutants, size):
    """The mutants in lists of at most `size`, none holding two mutants of
    one condition or of overlapping text (they could not be in one tree)."""
    left, out = list(mutants), []
    while left:
        batch, rest = [], []
        for m in left:
            if len(batch) < size and not any(overlap(m, b) for b in batch):
                batch.append(m)
            else:
                rest.append(m)
        out.append(batch)
        left = rest
    return out


@contextlib.contextmanager
def applied(src, mutants):
    """The mutants written into the tree `src` (the ones of one file from
    the last to the first, for their offsets are those of the original);
    the files as they were afterwards. The pragma that `drop-branch` needs
    stands once at the head of a file."""
    originals = {}
    try:
        for path in sorted({m["file"] for m in mutants}):
            full = os.path.join(src, path)
            with open(full, "rb") as f:
                originals[full] = f.read()
            text = originals[full].decode("latin-1")
            mine = sorted((m for m in mutants if m["file"] == path),
                          key=lambda m: -m["start"])
            for m in mine:
                if text[m["start"]:m["end"]] != m["before"]:
                    fail("mutant %d no longer matches %s (regenerate)" % (
                        m["id"], m["file"]))
                text = text[:m["start"]] + m["replacement"] + text[m["end"]:]
            if any(m.get("operator") == operators.DropBranch.name
                   for m in mine):
                text = operators.UNREACHABLE_PRAGMA + text
            with open(full, "wb") as f:
                f.write(text.encode("latin-1"))
        yield
    finally:
        for full, original in originals.items():
            with open(full, "wb") as f:
                f.write(original)


class Limits:
    """What ends a run early, asked before each mutant of phase A and each
    batch of phase B: the time budget (`args.deadline`), the disk floor and,
    after each, the trim of the Bazel disk cache. What is not run is
    counted once by mutant id."""

    def __init__(self, args, scratch, disk_cache, kept, save):
        self.args, self.scratch = args, scratch
        self.disk_cache, self.kept, self.save = disk_cache, kept, save
        self.clock = getattr(args, "clock", time.time)
        self.free = getattr(args, "free_disk", free_disk)
        self.unrun = {"time": set(), "disk": set()}

    def stop(self, ids):
        """True, and the mutants `ids` counted as not run, when the budget
        is spent or the disk is short."""
        deadline = getattr(self.args, "deadline", None)
        if deadline is not None and self.clock() >= deadline:
            self.unrun["time"].update(ids)
            print("time budget spent: %d mutants not run" % len(
                self.unrun["time"]), file=sys.stderr)
            return True
        # Short once is short for the rest of the run: a later part would
        # take a mutant whose earlier part was left out for a survivor.
        if self.unrun["disk"] or self.free(self.scratch) < DISK_FLOOR_BYTES:
            self.unrun["disk"].update(ids)
            print("less than %d GiB of disk free: %d mutants not run" % (
                DISK_FLOOR_BYTES // 1024**3, len(self.unrun["disk"])),
                file=sys.stderr)
            return True
        return False

    def trim(self):
        if self.disk_cache:
            trim_disk_cache(self.disk_cache, self.kept)

    def settled(self):
        """A batch of phase B is done: trim, and write the results."""
        self.trim()
        self.save()


def settle(args, src, startup, items, phases_of, timeout, verdict, limits):
    """Run the tests of `phases_of(items)` on a tree holding all the mutants
    of `items`; `verdict(item, outcome)` gets ("pass", batch size) for each
    when all pass, else the batch is split until a mutant is alone, and gets
    ("red", rc, tail, confirmed) for it: `confirmed` is that the first test
    it failed fails again with its cached result ignored. A run that
    `limits` stops leaves its mutants as they are."""
    mutants = [d["m"] for d in items]
    if limits.stop([m["id"] for m in mutants]):
        return
    t = time.time()
    with applied(src, mutants):
        rc, tail = run_phases(args, src, phases_of(items), timeout, startup,
                              keep_going=True)
        confirmed = True
        if rc != 0 and len(items) == 1:
            status, killer = judge(rc, tail, mutants[0])
            if status == "killed" and killer:
                confirmed = confirm_kill(args, src, startup, killer, timeout)
    print("batch of %d mutants (ids %s): %s (%.0fs)" % (
        len(items), ",".join(str(m["id"]) for m in mutants[:5]) + (
            ",..." if len(mutants) > 5 else ""),
        "all pass" if rc == 0 else "exit %d" % rc, time.time() - t),
        file=sys.stderr)
    for d in items:
        d["r"]["seconds"] = round(
            d["r"]["seconds"] + (time.time() - t) / len(items), 1)
    if rc == 0:
        for d in items:
            verdict(d, ("pass", len(items)))
    elif len(items) == 1:
        verdict(items[0], ("red", rc, tail, confirmed))
    limits.settled()
    if rc != 0 and len(items) > 1:
        half = len(items) // 2
        for part in (items[:half], items[half:]):
            settle(args, src, startup, part, phases_of, timeout, verdict,
                   limits)


def confirm_deferred(args, src, startup, library_kinds, phases, deferred,
                     timeout, limits):
    """Phase B. First the outside tests of every mutant that has not run all
    of them (a survivor of A, or one that only a test linking the library
    killed in A), then the usual killers of the survivors: two runs of a
    batch instead of one, but a mutant that an outside test kills is out of
    the second. One mutant can hide another in the same tree (an early return
    that is always taken hides all that follows it), so a batch that passes
    proves nothing of its mutants: each then runs alone, and only that makes
    it a survivor."""
    kinds = {t: k for known in library_kinds.values()
             for t, k in known["kinds"].items()}

    def verdict(d, outcome, name):
        r = d["r"]
        if name == "outside":
            r["outside_ran"] = True
        if outcome[0] == "pass":
            if name != "usual":
                r["outside_confirmed_in"] = outcome[1]
                r.pop("outside_unknown", None)
            if name == "alone" or (
                    name == "usual" and outcome[1] == 1 and
                    r.get("outside_confirmed_in", 1) == 1):
                r["status"] = "survived"
            return
        _, rc, tail, confirmed = outcome
        status, killer = judge(rc, tail, d["m"])
        if r["status"] == "killed" and not (
                status == "killed" and killer and confirmed):
            # A valid kill of A: only a confirmed kill replaces it. An
            # error, or a failure that did not repeat, says nothing of the
            # outside tests.
            r["outside_unknown"] = True
            return
        r.pop("outside_unknown", None)
        if status == "killed" and killer and not confirmed:
            status = "flaky"
        r.update(status=status, killer=killer)
        if status == "killed":
            r["killer_kind"] = kinds.get(killer) or "unknown"
            r["killers"] = None
        if status == "error":
            r["tail"] = tail[-1500:]

    def outside_of(items):
        return sorted({t for d in items
                       for t in library_kinds[d["m"]["target"]]["outside"]})

    steps = (
        ("outside", [d for d in deferred
                     if library_kinds[d["m"]["target"]]["outside"]],
         lambda items: [outside_phase(outside_of(items))]),
        ("usual", None, lambda items: phases),
        ("alone", None, lambda items: (
            [outside_phase(outside_of(items))] if outside_of(items) else []
        ) + phases))
    for name, items, phases_of in steps:
        if items is None:  # those that no test has killed yet
            items = [d for d in deferred
                     if d["usual"] and d["r"]["status"] == "unconfirmed"]
        for batch in batches([d["m"] for d in items],
                             1 if name == "alone" else args.batch):
            ids = {m["id"] for m in batch}
            settle(args, src, startup,
                   [d for d in items if d["m"]["id"] in ids], phases_of,
                   timeout, lambda d, o: verdict(d, o, name), limits)


def run(args):
    workspace = os.path.abspath(args.workspace)
    mutants = json.load(open(args.mutants))
    whole = sorted(mutants, key=lambda m: m["id"])  # before any slicing
    if args.only:
        wanted = {int(x) for x in args.only.split(",")}
        mutants = [m for m in mutants if m["id"] in wanted]
    if args.shard:
        k, n = (int(x) for x in args.shard.split("/"))
        mutants = shard_of(mutants, k, n)
    mutants, suppressed = split_suppressed(
        mutants, load_equivalent(getattr(args, "equivalent", "")))
    if args.sample and args.sample < len(mutants):
        mutants = [m for m in take_turns(mutants, args.seed)][:args.sample]
        mutants.sort(key=lambda m: m["id"])
    if getattr(args, "manifest_out", ""):
        write_manifest(args.manifest_out, mutants, suppressed, whole)
    install_sigterm()
    lang = mutants[0].get("lang", "cpp") if mutants else (
        suppressed[0].get("lang", "cpp") if suppressed else "cpp")
    judge_one = judge_tla if lang == "tla" else judge
    if getattr(args, "time_budget", 0) and not getattr(args, "deadline",
                                                      None):
        args.deadline = time.time() + 60 * args.time_budget
    # Phases, in order; a mutant that survives one goes on to the next. (A
    # size filter such as --config=fast applies to every target of its
    # invocation, so trace validation, a medium test, needs a phase of its
    # own.)
    killers = args.killers or default_killers(
        lang, getattr(args, "tier", "medium"))
    phases = [ph.split() for ph in killers.split(";")]
    results = [dict(m, status="suppressed", seconds=0, killer="")
               for m in suppressed]
    scratch = tempfile.mkdtemp(prefix="dcfs-mutate.")
    src = os.path.join(scratch, "src")
    # Its own output base, inside the scratch tree: removed with it.
    startup = ["--output_base=" + os.path.join(scratch, "base")]
    started = time.time()
    limits = None

    def save():
        with open(args.result, "w") as f:
            json.dump(results, f, indent=1)

    library_kinds = {}  # target -> kinds_of_tests, asked at the first need
    reach = load_reach(args.reach) if getattr(args, "reach", "") else None
    deferred = []  # what phase A of --reach left to phase B
    if reach:
        if getattr(args, "count_killers", False):
            fail("--reach does not count killers: leave out --count-killers")
        args.outside_tests = True  # the three lists need the outside tests
    try:
        os.makedirs(src)
        copy_tree(workspace, src)
        if mutants and getattr(args, "baseline", True):
            # The unmutated tree must pass: otherwise every mutant would be
            # "killed", and the first mutant would pay for the cold build
            # and time out. This run warms the scratch tree's caches.
            print("baseline: the killers on the unmutated tree",
                  file=sys.stderr)
            # With the outside tests of every library of this run: one that
            # fails here would kill all of its mutants.
            if getattr(args, "outside_tests", False):
                for target in sorted({m["target"] for m in mutants
                                      if notices(lang, m)}):
                    library_kinds[target] = kinds_of_tests(
                        args, src, startup, target)
            outside = sorted({t for known in library_kinds.values()
                              for t in known["outside"]})
            rc, tail = run_phases(
                args, src, phases + ([outside_phase(outside)] if outside
                                     else []),
                args.baseline_timeout, startup)
            if rc != 0:
                print("the killers fail on the unmutated tree (exit %d), so "
                      "no mutant can be judged:\n%s" % (rc, tail[-1500:]),
                      file=sys.stderr)
                return 2
        disk_cache = getattr(args, "trim_disk_cache", "")
        kept = disk_cache_entries(disk_cache) if disk_cache else set()
        if disk_cache and not kept:
            fail("no entry of a disk cache in %s after the baseline: name "
                 "the directory of --disk_cache" % disk_cache)
        started = time.time()
        limits = Limits(args, scratch, disk_cache, kept, save)
        for i, m in enumerate(mutants, 1):
            if limits.stop([x["id"] for x in mutants[i - 1:]]):
                break
            t = time.time()
            kind, outside_ran, killers = None, False, None
            complete = True
            with applied(src, [m]):
                if notices(lang, m):
                    if m["target"] not in library_kinds:
                        library_kinds[m["target"]] = kinds_of_tests(
                            args, src, startup, m["target"])
                    if reach:
                        rc, tail, kind, outside_ran, complete = (
                            judge_reached(args, src, startup, phases,
                                          library_kinds[m["target"]], m,
                                          reach, args.timeout))
                    else:
                        rc, tail, kind, outside_ran = judge_by_kind(
                            args, src, startup, phases,
                            library_kinds[m["target"]], m, args.timeout)
                else:
                    rc, tail = run_phases(args, src, phases, args.timeout,
                                          startup)
                status, killer = judge_one(rc, tail, m)
                if (status == "killed" and killer
                        and needs_confirm(lang, tail)
                        and not confirm_kill(args, src, startup, killer,
                                             args.timeout)):
                    status = "flaky"
                if (status == "killed" and kind == "inside"
                        and getattr(args, "count_killers", False)):
                    killers = count_inside_killers(
                        args, src, startup,
                        [t for t, k in library_kinds[
                            m["target"]]["kinds"].items() if k == "inside"],
                        args.timeout)
            limits.trim()
            # What phase A of --reach did not settle: a mutant no reaching
            # test noticed, or one only a test linking the library did
            # while some of the outside tests have not run.
            wait = bool(reach and notices(lang, m) and (
                status == "survived"
                or (status == "killed" and kind == "inside"
                    and not complete)))
            r = dict(m, status="unconfirmed" if wait and status == "survived"
                     else status, seconds=round(time.time() - t, 1),
                     killer=killer)
            if wait:
                if status == "killed":
                    r["outside_unknown"] = True  # until B has run them
                deferred.append({"m": m, "r": r,
                                 "usual": status == "survived"})
            if kind and status == "killed":
                r["killer_kind"] = kind
                r["killers"] = killers  # None: not counted (see above)
            if m.get("operator") in WHO_NOTICES and m.get("target") in (
                    library_kinds):
                known = library_kinds[m["target"]]
                r["outside_ran"] = outside_ran
                r["tests_run"] = {
                    "inside": sum(1 for k in known["kinds"].values()
                                  if k == "inside"),
                    "outside": len(known["outside"]) if outside_ran else 0,
                    "outside_small": len(known["outside"]),
                    "not_run": known["not_run"]}
            if status == "error":
                r["tail"] = tail[-1500:]
            if status == "invalid" and lang == "tla":
                r["detail"] = (tla_error_line(failure_block(
                    tail, first_failure(tail)[0])) or "")[:200]
            if args.show_output and status == "killed":
                failing = [l for l in tail.splitlines() if re.search(
                    r"\[  FAILED  \]|Failure|Expected|Actual|Value of|FAIL"
                    r"|failed", l)]
                print("\n".join("    | " + l[:200] for l in failing[:12]),
                      file=sys.stderr)
            results.append(r)
            print("[%d/%d] mutant %d %s:%d %s: %s (%.0fs)%s" % (
                i, len(mutants), m["id"], m["file"], m["line"], m["op"],
                r["status"], r["seconds"],
                " by " + killer if killer else ""),
                file=sys.stderr)
            save()
        if deferred:
            confirm_deferred(args, src, startup, library_kinds, phases,
                             deferred, args.timeout, limits)
    finally:
        cleanup(args, src, startup, scratch)
    not_run_time = len(limits.unrun["time"]) if limits else 0
    not_run_disk = len(limits.unrun["disk"]) if limits else 0
    wall = time.time() - started
    if not mutants:
        with open(args.result, "w") as f:
            json.dump(results, f, indent=1)
    summary = summarize(results, wall if mutants else None)
    table = format_summary(summary, getattr(args, "not_run", 0),
                           not_run_time, not_run_disk)
    print(table, file=sys.stderr)
    lines = format_survivors(results)
    print("\n".join(lines + format_who_noticed(results)))
    if args.survivors_out:
        with open(args.survivors_out, "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + ("\n" if lines else ""))
    if getattr(args, "summary_out", ""):
        with open(args.summary_out, "w", encoding="utf-8") as f:
            f.write(table + "\n")
    if not_run_disk:
        return 2  # or the nightly would mark the range of commits as done
    return exit_code(results, args.fail_on_survivor)


def report(args):
    """Print the table and the grouped survivors of result files, or of the
    shards of one run (`--shards-dir`: the backfill's), which is then
    checked for shards that are missing, cut or disagree: exit status 1."""
    results, problems = [], []
    if not args.results and not getattr(args, "shards_dir", ""):
        fail("report: name result files or --shards-dir")
    for path in args.results:
        with open(path, encoding="utf-8") as f:
            results.extend(json.load(f))
    shards_dir = getattr(args, "shards_dir", "")
    if shards_dir:
        found, problems = read_shards(shards_dir, ("cpp",))
        results.extend(found)
    if getattr(args, "merged_out", ""):
        with open(args.merged_out, "w", encoding="utf-8") as f:
            json.dump(results, f)
    print("## Mutation results\n")
    print(format_summary(summarize(results)))
    lines = format_survivors(results)
    print("\n## Survivors by function (%d)\n" % sum(
        1 for l in lines if l.startswith("SURVIVOR")))
    print("```")
    print("\n".join(lines))
    print("```")
    who = format_who_noticed(results)
    if who:
        print("\n## Who notices\n\n```")
        print("\n".join(who))
        print("```")
    left = []
    plan = getattr(args, "plan_problems", "")
    if plan and os.path.exists(plan):
        with open(plan, encoding="utf-8") as f:
            left = [l.rstrip("\n") for l in f if l.strip()]
    if left:
        print("\n## Files not mutated (%d)\n\n```" % len(left))
        print("\n".join(left))
        print("```")
    omitted = {}
    counts = getattr(args, "plan_skipped", "")
    if counts and os.path.exists(counts):
        with open(counts, encoding="utf-8") as f:
            omitted = json.load(f)
    if omitted:
        print("\n## %d branches not mutated\n\n```" % sum(omitted.values()))
        for reason, count in sorted(omitted.items()):
            print("%d: %s" % (count, reason))
        print("```")
    if problems:
        print("\n## Problems: the run is incomplete\n")
        print("\n".join("- " + p for p in problems))
    return 1 if problems else 0


# ---- the rotation's report -------------------------------------------------

LANGS = ("cpp", "tla")
SHARD_FILE = re.compile(r"rotation-(cpp|tla)-(\d+)of(\d+)(\.manifest)?\.json$")


def ident(m):
    """What names a mutant from one run to the next: language, stable key
    and `nth` (never its id or line)."""
    return [m.get("lang", "cpp"), m["key"], m.get("nth", 1)]


def group_digest(mutants):
    """A sha256 over the identities of a group's list in order: language,
    key, nth, start and end."""
    h = hashlib.sha256()
    for m in mutants:
        h.update(("%s|%s|%d|%d|%d\n" % (
            m.get("lang", "cpp"), m["key"], m.get("nth", 1), m["start"],
            m["end"])).encode("utf-8"))
    return h.hexdigest()


def write_manifest(path, mutants, suppressed, whole):
    """What a shard is to cover, written before anything can fail, so that
    `rotation` finds what a cut or dead shard left undone; and the size and
    digest of the whole group's list before slicing (`whole`), so that it
    finds shards whose lists differ and slices that do not tile."""
    with open(path, "w", encoding="utf-8") as f:
        json.dump({"mutants": [ident(m) for m in mutants + suppressed],
                   "group_size": len(whole),
                   "group_digest": group_digest(whole)}, f)


def tiling_problems(lang, lists, slices):
    """The shards of a language must have generated one list, and their
    slices must tile it: its size, each mutant in one slice."""
    if len(lists) > 1:
        return ["the %s shards disagree on the group's list (%s): they did "
                "not generate the same mutants" % (lang, "; ".join(
                    "%d mutants, digest %s" % (n, d[:12])
                    for n, d in sorted(lists)))]
    if not lists:
        return []
    size = next(iter(lists))[0]
    doubled = len(slices) - len(set(slices))
    out = []
    if doubled:
        out.append("%d %s mutants are in two slices" % (doubled, lang))
    if len(set(slices)) != size:
        out.append("the %s slices hold %d of the group's %d mutants" % (
            lang, len(set(slices)), size))
    return out


def read_shards(directory, langs=LANGS):
    """(results, problems) of the shard files of one group's run. A shard
    is missing when its result or manifest file is, and a mutant when the
    manifest names it and the result does not (a cut or hung shard), and an
    `error` result is a problem too."""
    found = {}
    for name in sorted(os.listdir(directory)):
        m = SHARD_FILE.match(name)
        if m:
            lang, k, n, manifest = m.group(1), int(m.group(2)), \
                int(m.group(3)), bool(m.group(4))
            found.setdefault(lang, {}).setdefault(
                (k, n), {})["manifest" if manifest else "result"] = \
                os.path.join(directory, name)
    results, problems = [], []
    for lang in langs:
        shards = found.get(lang, {})
        lists, slices = set(), []
        counts = {n for _, n in shards}
        if not shards:
            problems.append("no shard of %s reported at all" % lang)
            continue
        if len(counts) != 1:
            problems.append("the %s shards disagree on their number: %s" % (
                lang, sorted(counts)))
            continue
        n = counts.pop()
        for k in range(1, n + 1):
            files = shards.get((k, n), {})
            if "manifest" not in files:
                problems.append("%s shard %d of %d never started" % (
                    lang, k, n))
                continue
            with open(files["manifest"], encoding="utf-8") as f:
                manifest = json.load(f)
            expected = [tuple(x) for x in manifest["mutants"]]
            lists.add((manifest["group_size"], manifest["group_digest"]))
            slices.extend(expected)
            got = []
            if "result" in files:
                with open(files["result"], encoding="utf-8") as f:
                    got = json.load(f)
            results.extend(got)
            have = collections.Counter(tuple(ident(r)) for r in got)
            missing = collections.Counter(expected) - have
            if missing:
                problems.append(
                    "%s shard %d of %d is missing %d of its %d mutants" % (
                        lang, k, n, sum(missing.values()), len(expected)))
        problems.extend(tiling_problems(lang, lists, slices))
    errors = sum(1 for r in results if r["status"] == "error")
    if errors:
        problems.append("%d mutants ended in a tooling error" % errors)
    return results, problems


def survivors_of(results):
    """{identity: result} of the survivors."""
    return {tuple(ident(r)): r for r in results
            if r["status"] == "survived"}


def compare(current, previous):
    """(new, gone, standing) of the survivors, by identity: new are those
    that survive now and did not survive then (or were not there), gone
    those that survived then and do not now (killed, or code changed)."""
    now, then = survivors_of(current), survivors_of(previous)
    new = [now[i] for i in now if i not in then]
    gone = [then[i] for i in then if i not in now]
    return new, gone, len(now.keys() & then.keys())


def sorted_survivors(rs):
    return sorted(rs, key=lambda r: (r["file"], r["line"], r["op"]))


def rotation_report(group, results, problems, previous, label, groups):
    """The job summary, in Markdown."""
    k, n = group
    out = ["## Mutation rotation: group %d of %d\n" % (k, n)]
    if problems:
        out.append("**Incomplete, so this run is red:**\n")
        out.extend("- " + p for p in problems)
        out.append("")
    for lang in LANGS:
        mine = [r for r in results if r.get("lang", "cpp") == lang]
        out.append("### %s\n" % ("C++" if lang == "cpp" else "TLA+"))
        out.append(format_summary(summarize(mine)))
        out.append("")
    out.append("TLA+ survivors of the small tier are candidates, not gaps: "
               "the medium and large tests may still kill them (of 20 drawn "
               "on 2026-12-24, 14 were).\n")
    if problems:
        out.append("### Against the last run of group %d\n" % k)
        out.append("Not compared: this run is incomplete, and its missing "
                   "mutants would all read as gone.\n")
        new, gone, standing = [], [], 0
    elif previous is None:
        out.append("### Against the last run of group %d\n" % k)
        out.append("No earlier completed run of group %d has an artifact "
                   "(a first run, or the earlier one expired), so nothing "
                   "is compared.\n" % k)
        new, gone, standing = sorted_survivors(
            survivors_of(results).values()), [], 0
    else:
        out.append("### Against the last run of group %d (%s)\n" % (
            k, label or "date unknown"))
        new, gone, standing = compare(results, previous)
        new, gone = sorted_survivors(new), sorted_survivors(gone)
    out.append("#### New survivors (%d)\n" % len(new))
    out.extend("- " + survivor_line(r) for r in new)
    out.append("\n#### Survivors gone (%d): killed now, or their code "
               "changed\n" % len(gone))
    out.extend("- " + survivor_line(r) for r in gone)
    out.append("\n#### Standing survivors: %d\n" % standing)
    out.append("The full list is in the artifact `mutation-group-%d-"
               "survivors`.\n" % k)
    out.append("The badge rests on %d of %d groups." % (len(groups), n))
    return "\n".join(out) + "\n"


def read_groups(directory, n):
    """{g: results} of the latest result of each group present at
    DIRECTORY/g/group.json."""
    groups = {}
    for g in range(1, n + 1):
        path = os.path.join(directory, str(g), "group.json")
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                groups[g] = json.load(f)
    return groups


def rotation(args):
    """Merge the shards of one group, compare with the last run of the same
    group and write the badge's input. 2 when a shard is missing or cut or a
    mutant ended in error; a survivor is not a failure."""
    k, n = parse_group(args.group)
    results, problems = read_shards(args.shards_dir)
    groups = read_groups(args.groups_dir, n)
    previous = groups.get(k)
    if not problems:
        groups[k] = results
        with open(args.merged_out, "w", encoding="utf-8") as f:
            json.dump(results, f)
    lines = format_survivors(results)
    with open(args.survivors_out, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + ("\n" if lines else ""))
    print(rotation_report((k, n), results, problems, previous,
                          args.previous_label, groups))
    cpp = [r for g in groups.values() for r in g
           if r.get("lang", "cpp") != "tla"]
    if cpp:
        with open(args.badge_out, "w", encoding="utf-8") as f:
            f.write("## Mutation results\n\n")
            f.write(format_summary(summarize(cpp)) + "\n\n")
            f.write("Rests on %d of %d groups: %s.\n" % (
                len(groups), n, ", ".join(str(g) for g in sorted(groups))))
    return 2 if problems else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)
    workspace = os.environ.get("BUILD_WORKSPACE_DIRECTORY", ".")
    here = os.path.join(workspace, "tools/mutation")
    scope = os.path.join(here, "scope.txt")
    arid = os.path.join(here, "arid.txt")
    equivalent = os.path.join(here, "equivalent.txt")
    gate = os.path.abspath(
        os.path.join(workspace, "tools/agents/bazel_gate.py"))
    tla_scope = os.path.join(here, "tla_scope.txt")
    tla_arid = os.path.join(here, "tla_arid.txt")
    tla_sets = os.path.join(here, "tla_sets.txt")
    # None: the language's default (default_killers).
    killers = None

    def add_lang(p):
        p.add_argument("--lang", choices=("cpp", "tla"), default="cpp",
                       help="what to mutate: the C++ of scope.txt (default) "
                       "or the TLA+ modules of tla_scope.txt")
        p.add_argument("--module", action="append", default=[],
                       metavar="PATH", help="with --lang tla: only this "
                       "module (repeatable), instead of tla_scope.txt")
        p.add_argument("--sets", default=tla_sets,
                       help="with --lang tla: the sets of constants that "
                       "stand for each other")

    def add_bazel(p):
        p.add_argument("--bazel", default="bazel",
                       help="the Bazel program the gate runs (a file named "
                       "bazel or bazelisk)")
        p.add_argument("--bazelrc", default="", metavar="FILE",
                       help="one more rc file for every Bazel the tool "
                       "runs (a startup option), e.g. one that says "
                       "`common --config=remote`")
        p.add_argument("--gate", default=gate,
                       help="the Bazel gate every Bazel run goes through")
        p.add_argument("--jobs", type=int, default=DEFAULT_JOBS, metavar="N",
                       help="Bazel's --jobs and --local_test_jobs for the "
                       "baseline and each mutant")
        p.add_argument("--trim-disk-cache", default="", metavar="DIR",
                       help="after each mutant, remove from the Bazel disk "
                       "cache in DIR what was added since the baseline; only "
                       "for a cache that nothing else uses (CI's)")

    def add_tier(p):
        p.add_argument("--tier", choices=("small", "medium"),
                       default="medium",
                       help="with --lang tla: the //formal tiers that kill "
                       "a mutant (small: the small tier only)")

    g = sub.add_parser("generate")
    add_lang(g)
    g.add_argument("--workspace", default=workspace)
    g.add_argument("--scope", default=None)
    g.add_argument("--arid", default=None)
    g.add_argument("--max-mutants", type=int, default=0,
                   help="keep this many of the sample (seeded, the operators "
                   "in turn; 0: all)")
    g.add_argument("--equivalent", default=equivalent)
    g.add_argument("--out", required=True)
    g.add_argument("--seed", type=int, default=None,
                   help="the sample's seed (default 1; not with --group)")
    g.add_argument("--per-function", type=int, default=None,
                   help="at most this many mutants per function (0: no "
                   "bound; default 2; not with --group)")
    g.add_argument("--group", default="", metavar="K/N",
                   help="every candidate of the language that falls in "
                   "group K of N (a hash of the stable key): the rotation. "
                   "No sample, seed or budget goes with it")
    g.add_argument("--all", action="store_true",
                   help="every candidate, unsampled (to look at them)")
    g.add_argument("--from-graph", action="store_true",
                   help="the files to mutate come from the build graph "
                   "(every shipped .cc and .h of dcfs/, scope_graph.py), "
                   "not from scope.txt")
    g.add_argument("--files", default="", metavar="PREFIX",
                   help="with --from-graph: only the files whose path "
                   "starts with this")
    g.add_argument("--problems-out", default="", metavar="FILE",
                   help="with --from-graph: the files left out and why")
    g.add_argument("--skipped-out", default="", metavar="FILE",
                   help="the branches left out, counted by reason (JSON)")
    g.add_argument("--operator", action="append", default=[], metavar="NAME",
                   help="only this operator (repeatable; any in the README's "
                   "table, drop-branch too): the default is all but "
                   "drop-branch")
    g.add_argument("--changed", default="", metavar="RANGE",
                   help="only functions whose lines this git range touches")
    add_bazel(g)
    r = sub.add_parser("run")
    r.add_argument("--workspace", default=workspace)
    r.add_argument("--mutants", required=True)
    r.add_argument("--result", required=True)
    r.add_argument("--sample", type=int, default=0)
    r.add_argument("--seed", type=int, default=DEFAULT_SEED)
    r.add_argument("--only", default="")
    r.add_argument("--shard", default="", metavar="K/N",
                   help="the K-th of N shards of the ids (the scheduled "
                   "job's matrix)")
    r.add_argument("--equivalent", default=equivalent)
    r.add_argument("--fail-on-survivor", action="store_true")
    r.add_argument("--survivors-out", default="")
    r.add_argument("--summary-out", default="")
    r.add_argument("--manifest-out", default="",
                   help="write the identities of the mutants this run is to "
                   "cover (for `rotation`'s completeness check)")
    add_bazel(r)
    r.add_argument("--timeout", type=int, default=1800)
    r.add_argument("--baseline-timeout", type=int, default=7200,
                   help="the unmutated run that warms the caches first")
    r.add_argument("--no-baseline", dest="baseline", action="store_false")
    r.add_argument("--show-output", action="store_true",
                   help="print the failing lines of the test that killed a "
                   "mutant")
    r.add_argument("--killers", default=killers)
    r.add_argument("--count-killers", action="store_true",
                   help="for a mutant of drop-branch killed by tests that "
                   "link the library: run all of those tests to count how "
                   "many kill it (over 30 minutes for the first mutant of a "
                   "small file, remote, with the cache cold: the tests "
                   "are guests)")
    r.add_argument("--outside-tests", action="store_true",
                   help="for the mutants of drop-branch: run first the small "
                   "tests that only run the finished daemon (//test/...), to "
                   "tell who notices; they are not among the usual killers")
    r.add_argument("--reach", default="", metavar="FILE",
                   help="the output of `reach`: run first the tests that saw "
                   "the side of its condition that a drop-branch mutant "
                   "needs, then confirm the survivors in batches (implies "
                   "--outside-tests)")
    r.add_argument("--batch", type=int, default=DEFAULT_BATCH, metavar="N",
                   help="with --reach: mutants confirmed in one tree")
    add_tier(r)
    r.add_argument("--time-budget", type=int, default=0, metavar="MIN",
                   help="wall-clock minutes after which no further mutant "
                   "is started (0: none)")
    ra = sub.add_parser("reach", help="which tests saw which side of each "
                        "condition (the input of `run --reach`)")
    ra.add_argument("--testlogs", required=True, metavar="DIR",
                    help="the coverage run's testlogs directory")
    ra.add_argument("--bep", required=True, metavar="FILE",
                    help="its --build_event_json_file: only the labels of "
                    "its test summaries are read")
    ra.add_argument("--workspace", default=workspace)
    ra.add_argument("--out", required=True)
    c = sub.add_parser("changed", help="per-push mode (see the docstring)")
    add_lang(c)
    add_tier(c)
    c.add_argument("--workspace", default=workspace)
    c.add_argument("--scope", default=None)
    c.add_argument("--arid", default=None)
    c.add_argument("--equivalent", default=equivalent)
    c.add_argument("--range", required=True, dest="changed")
    c.add_argument("--max-mutants", type=int, default=DEFAULT_BUDGET,
                   help="the seeded budget (0: none; every candidate of the "
                   "changed functions runs, unsampled, with no seed)")
    c.add_argument("--shard", default="", metavar="K/N",
                   help="run only the K-th of N shards of the "
                   "mutants (every shard makes the same selection, so the "
                   "slices tile it)")
    c.add_argument("--time-budget", type=int, default=120, metavar="MIN",
                   help="wall-clock minutes (from the start, the cold build "
                   "included) after which the remaining mutants are not run "
                   "(0: none)")
    c.add_argument("--seed", type=int, default=DEFAULT_SEED)
    c.add_argument("--result", required=True)
    c.add_argument("--fail-on-survivor", action="store_true")
    c.add_argument("--survivors-out", default="")
    c.add_argument("--summary-out", default="")
    c.add_argument("--timeout", type=int, default=1800)
    c.add_argument("--baseline-timeout", type=int, default=7200)
    c.add_argument("--no-baseline", dest="baseline", action="store_false")
    add_bazel(c)
    c.add_argument("--killers", default=killers)
    c.add_argument("--outside-tests", action="store_true")
    c.add_argument("--count-killers", action="store_true")
    o = sub.add_parser("rotation", help="merge one group's shards and "
                       "compare with its last run")
    o.add_argument("--group", required=True, metavar="K/N")
    o.add_argument("--shards-dir", required=True,
                   help="the rotation-LANG-KofN[.manifest].json files")
    o.add_argument("--groups-dir", required=True,
                   help="G/group.json: the latest result of each group "
                   "(the own group's is the one to compare with)")
    o.add_argument("--previous-label", default="")
    o.add_argument("--merged-out", required=True,
                   help="the group's merged result (only if complete)")
    o.add_argument("--survivors-out", required=True)
    o.add_argument("--badge-out", required=True,
                   help="the C++ table over the latest result of each group")
    p = sub.add_parser("report", help="merge result files")
    p.add_argument("results", nargs="*")
    p.add_argument("--shards-dir", default="",
                   help="the rotation-cpp-KofN[.manifest].json files of one "
                   "run: exit status 1 when a shard is missing or was cut")
    p.add_argument("--merged-out", default="",
                   help="the merged results, one file")
    p.add_argument("--plan-problems", default="",
                   help="generate --problems-out's file: the files left out")
    p.add_argument("--plan-skipped", default="",
                   help="generate --skipped-out's file: the branches left "
                   "out, by reason")
    a = ap.parse_args(argv)
    if a.cmd in ("generate", "changed"):
        a.scope = a.scope or (tla_scope if a.lang == "tla" else scope)
        a.arid = a.arid or (tla_arid if a.lang == "tla" else arid)
    if a.cmd == "generate":
        generate(a)
        return 0
    if a.cmd == "report":
        return report(a)
    if a.cmd == "reach":
        return reach_lib.main(a)
    if a.cmd == "rotation":
        return rotation(a)
    if a.cmd == "changed":
        print("seed %d, budget %s mutants, %s minutes, shard %s" % (
            a.seed, a.max_mutants or "no", a.time_budget or "no",
            a.shard or "all"), file=sys.stderr)
        if a.time_budget:
            a.deadline = time.time() + 60 * a.time_budget
        found = candidates(a)
        chosen, suppressed, a.not_run = select_changed(
            found, load_equivalent(a.equivalent), a.seed, a.max_mutants)
        print("%d mutants in the changed functions: %d suppressed, %d to "
              "run, %d not run" % (len(found), len(suppressed), len(chosen),
                                   a.not_run), file=sys.stderr)
        if not found:
            print("no mutants: the range touches no function in scope")
            return 0
        a.out = a.result + ".mutants.json"
        json.dump(number(chosen + suppressed), open(a.out, "w"), indent=1)
        a.mutants, a.only = a.out, ""
        a.sample = 0
        a.show_output = False
        return run(a)
    return run(a)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
