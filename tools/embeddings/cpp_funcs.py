# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Extracts function definitions from C++ sources, step 25.27-exp use 0.

There is no clang on this host, so this is a comment- and string-aware
brace matcher: it walks the namespace and class scopes, decides from the
header before each `{` whether the brace opens a function body, and records
the body whole. Lambdas stay inside the body of their function.
"""

import re

_SCOPE = re.compile(r"\b(namespace|class|struct|union|enum)\b")
_FUNC_TAIL = re.compile(
        r"\)\s*(const|noexcept|override|final|->[^;{}]*)?\s*(:\s*[^;{}]*)?$",
        re.S)
_GTEST = re.compile(r"(TEST|TEST_F|TEST_P|TYPED_TEST|TYPED_TEST_P)\b")


def _blank_literals(src):
    """Returns (src with comments blanked, same with literals blanked too).

    Newlines and offsets are kept so line numbers survive.
    """
    keep, blank = [], []
    i, n = 0, len(src)
    while i < n:
        two = src[i:i + 2]
        raw = None
        if src[i] == "R":
            raw = re.match(r'R"([^(\s]*)\(', src[i:i + 20])
        if two == "//":
            j = src.find("\n", i)
            j = n if j < 0 else j
            seg = " " * (j - i)
            keep.append(seg)
            blank.append(seg)
            i = j
        elif two == "/*":
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            seg = "".join("\n" if ch == "\n" else " " for ch in src[i:j])
            keep.append(seg)
            blank.append(seg)
            i = j
        elif raw:
            end = src.find(")" + raw.group(1) + '"', i)
            j = n if end < 0 else end + len(raw.group(1)) + 2
            keep.append(src[i:j])
            blank.append(
                "".join("\n" if ch == "\n" else "x" for ch in src[i:j]))
            i = j
        elif src[i] in "\"'":
            quote = src[i]
            digit_separator = (
                quote == "'" and 0 < i < n - 1 and src[i - 1].isalnum()
                and src[i + 1].isalnum()
                and src[i - 1] in "0123456789abcdefABCDEF")
            if digit_separator:
                keep.append(quote)
                blank.append(quote)
                i += 1
                continue
            j = i + 1
            while j < n and src[j] != quote:
                j += 2 if src[j] == "\\" else 1
            j = min(j + 1, n)
            lit = src[i:j]
            keep.append(lit)
            inner = "".join("\n" if ch == "\n" else "x" for ch in lit[1:-1])
            blank.append(quote + inner + (quote if len(lit) > 1 else ""))
            i = j
        else:
            keep.append(src[i])
            blank.append(src[i])
            i += 1
    return "".join(keep), "".join(blank)


def _match_brace(blank, i):
    """Returns the index of the `}` closing the `{` at `i`."""
    depth = 0
    for j in range(i, len(blank)):
        if blank[j] == "{":
            depth += 1
        elif blank[j] == "}":
            depth -= 1
            if depth == 0:
                return j
    return len(blank) - 1


def _is_function_header(header):
    if "(" not in header:
        return False
    return bool(header.rstrip().endswith(
            (")", "const", "noexcept", "override", "final", "&", "&&")) or
                            _FUNC_TAIL.search(header))


def _name_of(header):
    """Returns (name, kind) for a function header."""
    head = header.split("(")[0].strip()
    if _GTEST.match(head):
        inner = header[header.index("(") + 1:header.rindex(")")]
        return head + "(" + re.sub(r"\s+", "", inner) + ")", "gtest"
    found = re.findall(r"[~\w:]+(?:\s*<[^<>]*>)?(?:::[~\w]+)*\s*$", head)
    name = re.sub(r"\s+", "", (found or [head])[-1]) or head
    return name, "function"


def extract(path):
    """Returns a list of dicts: file, name, kind, start, end, header, body."""
    with open(path, encoding="utf-8", errors="replace") as f:
        src = f.read()
    keep, blank = _blank_literals(src)
    funcs = []
    n = len(blank)
    i = 0
    stmt = 0
    while i < n:
        c = blank[i]
        at_line_start = (i == 0 or blank[i - 1] == "\n"
                         or not blank[stmt:i].strip())
        if c == "#" and at_line_start:
            j = i
            while j < n and blank[j] != "\n":
                j += 2 if blank[j] == "\\" else 1
            i = stmt = min(j, n)
            continue
        if c in ";}":
            i += 1
            stmt = i
            continue
        if c != "{":
            i += 1
            continue
        header = blank[stmt:i].strip()
        header = re.sub(r"^(public|private|protected)\s*:", "", header).strip()
        scope = (_SCOPE.search(header.split("(")[0]) and
                          not header.startswith('extern "C"'))
        if scope or not header or header.startswith("extern"):
            i += 1
            stmt = i
            continue
        end = _match_brace(blank, i)
        if _is_function_header(header):
            name, kind = _name_of(header)
            lead = len(blank[stmt:i]) - len(blank[stmt:i].lstrip())
            funcs.append({
                    "file": path, "name": name, "kind": kind,
                    "start": src.count("\n", 0, stmt + lead) + 1,
                    "end": src.count("\n", 0, end) + 1,
                    "header": re.sub(r"\s+", " ", keep[stmt:i].strip()),
                    "body": keep[i + 1:end],
            })
        i = stmt = end + 1
    return funcs
