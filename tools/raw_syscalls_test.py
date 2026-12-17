# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Fails on a raw libc syscall call outside dcfs/syscalls.cc (docs/style.md).

Every syscall goes through dcfs/syscalls.h, which turns the failure into a
Status; this test scans the tree's C++ for a call of any name in
raw_syscalls_names.txt that is not qualified with `syscalls::`.

What it catches: `name(`, `::name(`, `std::name(`, `(name)(` and `x>name(`
in code (comments and string/char literals are blanked first; a `'` inside a
number is a digit separator, not a char literal), any use of
`std::filesystem`, `std::ifstream`, `std::ofstream` and `std::fstream`, and
`absl::Now(`.
What it ignores: `syscalls::name(`, any other `Scope::name(`, `.name(` and
`->name(` (a member or another namespace's function), and
`__wrap_name`/`__real_name` (the link-time fault fakes of the *_test.cc
files define and call those: the negative lookbehind on a word character
keeps the pattern from matching inside a longer identifier). `remove` is not
a name (it would flag the `std::remove` algorithm); the file calls are
`unlink` and `unlinkat`. What it cannot catch: a call through a macro or
function pointer, a name not in the list, a stream or filesystem type named
without `std::` (a using-declaration), a raw string literal containing a
quote, and a call whose name is a local function or lambda of the same
spelling (a false positive: rename it).

Scanned: all our C++ (every package outside third_party/, and
third_party/linux): dcfs/, dcfs/testonly/, bench/, test/qemu/ (with guest/
and testdata/), tools/ and tools/agents, dedup, mutation, style_matchers and
warnings.
Excluded: dcfs/syscalls.cc, dcfs/syscalls_process.cc, dcfs/syscalls_flock.cc
(the wrappers), dcfs/testonly/syscalls_extra.cc (the wrappers of the calls only
tests make) and their headers. dcfs/backing_syscalls.{h,cc} are scanned: the
overloads of the thin names on the backing types (F1556) are declared in the
`namespace syscalls` block of the header under the thin names, so there (and
only there) a name directly in the block's braces and outside parentheses is
a declaration and not a call (a name in a body, a default argument or a
requires-clause is still checked); the
definitions in the .cc are qualified (syscalls::read), which is no raw call.
Not scanned: tools/fhtest.c and tools/testutil.c (C programs run in the
guest) and tools/banned_symbols_fixture.cc (it has banned calls on purpose).

The findings of a file that predates the widening are counted in
tools/raw_syscalls_known.txt (`path count`, sorted): a file fails when it
has more findings than its count, when it is not on the list and has any,
and when its count is higher than its findings. The list only shrinks: lower
a count as findings go, and remove the row at zero. Migrate to
//dcfs/testonly:files (ReadFileToString, WriteStringToFile, ListDirectory,
ListTree, RemoveAll, FileSize, MakeTempDirectory) for file and directory
use, and to dcfs::syscalls for the rest
(russ, 2026-12-14: everything goes through //dcfs:syscalls; a non-production
wrapper belongs in //dcfs/testonly:files).
"""

import re
import sys
import unittest

EXCLUDED = (
    "dcfs/syscalls.cc",
    "dcfs/syscalls.h",
    "dcfs/syscalls_process.cc",
    "dcfs/syscalls_process.h",
    "dcfs/syscalls_flock.cc",
    "dcfs/syscalls_flock.h",
    "dcfs/testonly/syscalls_extra.cc",
    "dcfs/testonly/syscalls_extra.h",
    "tools/banned_symbols_fixture.cc",
)



OVERLOAD_HEADER = "dcfs/backing_syscalls.h"


def is_excluded(path):
    """True for the wrapper files, whose raw calls are the point."""
    return path.endswith(EXCLUDED)


KNOWN_LIST = "tools/raw_syscalls_known.txt"
MIGRATE = ("use //dcfs/testonly:files (read: ReadFileToString; write: "
           "WriteStringToFile; list: ListDirectory/ListTree; remove: "
           "RemoveAll; size: FileSize; temp dir: MakeTempDirectory) or "
           "dcfs::syscalls (the rest)")


def load_names(path):
    with open(path) as f:
        return [l.strip() for l in f if l.strip() and not l.startswith("#")]


def pattern(names):
    alt = "|".join(map(re.escape, names))
    # group 1 the qualifier, group 2 the name; `(name)(` has the same groups.
    return re.compile(
        r"(?<![\w.])(?<!->)((?:\w+::)*)(%s)\s*\(|"
        r"(?<![\w.])(?<!->)\(\s*((?:\w+::)*)(%s)\s*\)\s*\(" % (alt, alt)
    )


QUALIFIERS = ("", "std::")

# std::filesystem and the file streams open and walk files behind
# syscalls.h's back.
LIBRARY_IO = re.compile(r"\bstd::(filesystem|ifstream|ofstream|fstream)\b")

# absl::Now() reads the wall clock behind Context::clock (step 26.10).
ABSL_NOW = re.compile(r"(?<![\w.])absl::Now\s*\(")


def is_digit_separator(src, i):
    """True when the `'` at src[i] sits inside a numeric literal (1'000)."""
    j = i
    while j > 0 and (src[j - 1].isalnum() or src[j - 1] in "_'"):
        j -= 1
    return j < i and src[j].isdigit() and i + 1 < len(src) and src[i + 1].isalnum()


def blank(src):
    """Removes comments and the contents of string and char literals."""
    out = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if src.startswith("//", i):
            j = src.find("\n", i)
            i = n if j < 0 else j
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", "", src[i:j]))
            i = j
        elif c == "'" and is_digit_separator(src, i):
            out.append(c)
            i += 1
        elif c in "\"'":
            j = i + 1
            while j < n and src[j] != c:
                j += 2 if src[j] == "\\" else 1
            out.append(c + c)
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def find_raw_calls(src, pat, declarations_in_overload_block=False):
    """Returns [(line, name)] of the raw calls in `src`."""
    # With `declarations_in_overload_block`, an unqualified name directly in
    # the braces of the `namespace syscalls` block, outside any parentheses
    # and not an initializer, is the declaration of an overload, not a call.
    # Only an unqualified name is skipped: inside that namespace it names the
    # wrapper, so `::fsync(` or `std::fsync(` there is always reported.
    s = blank(src)
    block = overload_block(s) if declarations_in_overload_block else None
    found = []
    for m in pat.finditer(s):
        qualifier = m.group(1) if m.group(2) else m.group(3)
        name = m.group(2) or m.group(4)
        if qualifier not in QUALIFIERS:
            continue
        name_at = m.start(2) if m.group(2) else m.start(4)
        unqualified = qualifier == "" and not s[:name_at].endswith("::")
        if (unqualified and block and block[0] <= m.start() < block[1]
                and at_declaration_depth(s, block, m.start())):
            continue
        found.append((s.count("\n", 0, m.start()) + 1, name))
    for m in LIBRARY_IO.finditer(s):
        found.append((s.count("\n", 0, m.start()) + 1, "std::" + m.group(1)))
    for m in ABSL_NOW.finditer(s):
        found.append((s.count("\n", 0, m.start()) + 1, "absl::Now"))
    return sorted(found)


def overload_block(s):
    """(start, end) of the first `namespace syscalls {` block of the blanked
    source `s`, `start` just after its brace, else None: where
    backing_syscalls.h declares the overloads."""
    m = re.search(r"\bnamespace\s+syscalls\s*\{", s)
    if not m:
        return None
    depth, i = 1, m.end()
    while i < len(s) and depth:
        depth += {"{": 1, "}": -1}.get(s[i], 0)
        i += 1
    return m.end(), i


def at_declaration_depth(s, block, at):
    """True when s[at] stands directly in the block's namespace braces and in
    no parentheses and no initializer: where a declaration's name is. A name
    in a function body, a default argument or a requires-clause is deeper, so
    it is never skipped."""
    braces = parens = 0
    for c in s[block[0]:at]:
        braces += {"{": 1, "}": -1}.get(c, 0)
        parens += {"(": 1, ")": -1}.get(c, 0)
    # An initializer at the block's depth (`int x = fsync(1);`) is a call.
    initializer = s[:at].rstrip().endswith(("=", ",", "{"))
    return braces == 0 and parens == 0 and not initializer


class FinderTest(unittest.TestCase):
    pat = pattern(["open", "mkdir", "close"])

    def calls(self, src):
        return [n for _, n in find_raw_calls(src, self.pat)]

    def test_flags_raw_calls(self):
        self.assertEqual(self.calls("int fd = open(p, 0);"), ["open"])
        self.assertEqual(self.calls("::mkdir(p, 0700);"), ["mkdir"])
        self.assertEqual(self.calls("if (close (fd) != 0) {}"), ["close"])

    def test_allows_wrappers_members_and_fakes(self):
        for src in (
            "syscalls::open(a, b);",
            "x.open(a);",
            "x->close();",
            "Foo::open(a);",
            "__wrap_open(a); __real_close(fd);",
            "int reopen(int fd);",
        ):
            self.assertEqual(self.calls(src), [], src)

    def test_ignores_comments_and_strings(self):
        for src in (
            "// open(x)\n",
            "/* mkdir(x) */",
            'LOG(INFO) << "open(x)";',
            "char c = '(';",
        ):
            self.assertEqual(self.calls(src), [], src)

    def test_flags_std_parenthesized_and_after_angle(self):
        self.assertEqual(self.calls("std::close(fd);"), ["close"])
        self.assertEqual(self.calls("::std::close(fd);"), ["close"])
        self.assertEqual(self.calls("int rc = (open)(p, 0);"), ["open"])
        self.assertEqual(self.calls("if (a>close(fd)) {}"), ["close"])
        self.assertEqual(self.calls("p = x->close(1);"), [])
        self.assertEqual(self.calls("(syscalls::open)(p);"), [])

    def test_digit_separators_are_not_char_literals(self):
        self.assertEqual(self.calls("int n = 1'000'000; close(fd);"),
                         ["close"])
        self.assertEqual(self.calls("auto m = 0x1'F; open(p);"), ["open"])
        # A real char literal still hides what follows on its line.
        self.assertEqual(self.calls("char c = 'a'; // open(x)"), [])
        self.assertEqual(self.calls("f('\\''); close(1);"), ["close"])

    def test_flags_std_filesystem_and_file_streams(self):
        for src, name in (
            ("auto n = std::filesystem::file_size(p);", "std::filesystem"),
            ("namespace fs = std::filesystem;", "std::filesystem"),
            ("std::ifstream in(path);", "std::ifstream"),
            ("std::ofstream out(path);", "std::ofstream"),
            ("std::fstream f(path);", "std::fstream"),
        ):
            self.assertEqual(
                [n for _, n in find_raw_calls(src, self.pat)], [name], src)
        self.assertEqual(self.calls("std::string fstream_name;"), [])
        self.assertEqual(self.calls("// std::ifstream in(p);"), [])

    def test_flags_absl_now_and_the_clock_calls(self):
        pat = pattern(["clock_gettime", "time"])
        found = lambda src: [n for _, n in find_raw_calls(src, pat)]
        self.assertEqual(found("auto t = absl::Now();"), ["absl::Now"])
        self.assertEqual(found("clock_gettime(CLOCK_REALTIME, &ts);"),
                         ["clock_gettime"])
        self.assertEqual(found("time(nullptr);"), ["time"])
        self.assertEqual(found("syscalls::clock_gettime(CLOCK_REALTIME);"), [])
        self.assertEqual(found("clock_->TimeNow(); ctx.clock->TimeNow();"), [])
        self.assertEqual(found("// absl::Now()"), [])

    def test_a_file_with_more_findings_than_its_count_fails(self):
        problems = judge({"a.cc": [(1, "open"), (2, "close")]}, {"a.cc": 1})
        self.assertEqual(3, len(problems), problems)
        self.assertIn("a.cc: 2 raw calls, 1 known", problems[2])
        self.assertIn("//dcfs/testonly:files", problems[2])
        self.assertIn("dcfs::syscalls", problems[2])

    def test_a_file_off_the_list_with_findings_fails(self):
        problems = judge({"a.cc": [(1, "open")]}, {})
        self.assertEqual(2, len(problems), problems)
        self.assertIn("not on tools/raw_syscalls_known.txt", problems[1])

    def test_a_count_higher_than_the_findings_fails(self):
        problems = judge({"a.cc": [(1, "open")]}, {"a.cc": 3})
        self.assertEqual(1, len(problems), problems)
        self.assertIn("lower the count to 1", problems[0])
        problems = judge({"a.cc": []}, {"a.cc": 1, "gone.cc": 2})
        self.assertEqual(2, len(problems), problems)
        self.assertIn("remove its row", problems[0])
        self.assertIn("gone.cc at 2", problems[1])

    def test_an_exact_count_and_a_clean_file_pass(self):
        self.assertEqual([], judge(
            {"a.cc": [(1, "open")], "b.cc": []}, {"a.cc": 1}))

    def test_only_the_wrapper_files_are_excluded(self):
        for path in ("dcfs/syscalls.cc", "dcfs/syscalls_flock.h",
                     "dcfs/testonly/syscalls_extra.cc",
                     "dcfs/testonly/syscalls_extra.h"):
            self.assertTrue(is_excluded(path), path)
        # A raw call in any other testonly file is still a finding.
        for path in ("dcfs/testonly/files.h", "dcfs/testonly/process.cc",
                     "dcfs/testonly/syscalls_extra_test.cc",
                     "test/qemu/syscalls_extra.cc"):
            self.assertFalse(is_excluded(path), path)

    def test_overload_declarations_are_not_calls_but_calls_are(self):
        pat = pattern(["read", "fsync"])

        def hits(src, in_header=True):
            return [n for _, n in find_raw_calls(
                src, pat, declarations_in_overload_block=in_header)]

        def block(body):
            return ("namespace syscalls {\n" + body +
                    "\n}  // namespace syscalls\n")

        # A declaration directly in the block's braces is no call.
        self.assertEqual(
            hits(block("absl::StatusOr<size_t> read(const BackingFd &fd);\n"
                       "template <int k>\n"
                       "absl::Status fsync(const BackingFd &fd);")), [])
        # Scanned as any other file, the same declarations are findings.
        self.assertEqual(
            hits(block("absl::Status fsync(const BackingFd &fd);"), False),
            ["fsync"])
        # A call in a body of the block is a finding, whatever precedes it.
        for call in ("a.ok() && fsync(x)", "*fsync(x)", "a > fsync(b)",
                     "co_await fsync(x)", "fsync(x)", "MACRO fsync(x)"):
            self.assertEqual(
                hits(block("inline int f(int x) { return %s; }" % call)),
                ["fsync"], call)
        # A call after a preprocessor line is a finding too.
        self.assertEqual(
            hits(block("#endif\ninline void f() {\n#ifdef X\n#endif\n"
                       "  fsync(1);\n}")), ["fsync"])
        # An initializer at the block's depth is a call.
        for init in ("int x = fsync(1);", "int a = 0, b = fsync(1);",
                     "auto x{fsync(1)};", "int y = 0, z{fsync(1)};"):
            self.assertEqual(hits(block(init)), ["fsync"], init)
        # A qualified name is never a declaration of an overload, whatever
        # stands before it.
        for qualified in ("int x = 1 + ::fsync(1);", "bool b = !::fsync(1);",
                          "int y = c ? 0 : ::fsync(1);",
                          "absl::Status ::fsync(int);",
                          "absl::Status std::fsync(int);"):
            self.assertEqual(hits(block(qualified)), ["fsync"], qualified)
        # A name in a default argument or a requires-clause is deeper.
        self.assertEqual(
            hits(block("absl::Status g(int mode = fsync(1));")), ["fsync"])
        self.assertEqual(
            hits(block("template <int k>\n  requires(fsync(1) == 0)\n"
                       "absl::Status g();")), ["fsync"])
        # The block ends at its closing brace: a type-preceded name after it
        # is a finding.
        self.assertEqual(
            hits(block("absl::Status ok(int);") + "absl::Status fsync(int);"),
            ["fsync"])
        # Scanned as the header, a call outside the block is a finding.
        self.assertEqual(
            hits(block("absl::Status ok(int);") +
                 "int f() { return read(1); }"),
            ["read"])

    def test_the_overload_header_is_scanned(self):
        self.assertFalse(is_excluded("dcfs/backing_syscalls.h"))
        self.assertFalse(is_excluded("dcfs/backing_syscalls.cc"))

    def test_reports_the_line(self):
        self.assertEqual(find_raw_calls("a;\n\nclose(1);", self.pat),
                         [(3, "close")])


def load_known(path):
    """{file: count} of a list of `path count` lines (# comments)."""
    known = {}
    for line in load_names(path):
        name, count = line.split()
        known[name] = int(count)
    return known


def judge(found, known):
    """The problems of {file: [(line, name)]} against the known counts:
    more findings than the count (or any, off the list) and a count higher
    than the findings (or a row for a file with none or not scanned)."""
    problems = []
    for path in sorted(found):
        hits = found[path]
        allowed = known.get(path, 0)
        if len(hits) > allowed:
            where = ("%d known" % allowed) if path in known else (
                "not on %s" % KNOWN_LIST)
            problems += ["%s:%d: raw %s" % (path, l, n) for l, n in hits]
            problems.append(
                "%s: %d raw calls, %s: %s (docs/style.md 1.5)" % (
                    path, len(hits), where, MIGRATE))
    for path in sorted(known):
        n = len(found.get(path, []))
        if n < known[path]:
            problems.append(
                "%s: lists %s at %d but it has %d raw calls: %s" % (
                    KNOWN_LIST, path, known[path], n,
                    "lower the count to %d" % n if n else
                    "remove its row"))
    return problems


def main(argv):
    names_file, known_file, files = argv[0], argv[1], argv[2:]
    pat = pattern(load_names(names_file))
    known = load_known(known_file)
    found = {}
    for path in sorted(files):
        if is_excluded(path):
            continue
        with open(path) as f:
            found[path] = find_raw_calls(
                f.read(), pat,
                declarations_in_overload_block=path.endswith(OVERLOAD_HEADER))
    problems = judge(found, known)
    if problems:
        print("\n".join(problems))
        return 1
    return 0


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "--scan":
        sys.exit(main(sys.argv[2:]))
    unittest.main()
