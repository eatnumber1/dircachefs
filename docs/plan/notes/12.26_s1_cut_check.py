# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""One-off migration check for step 12.26 item 5 slice S1 (the dcfs.tla cut).

Reads the ten TLA+ modules in formal/, verifies every module's wrapper
(SPDX line, MODULE header, single EXTENDS of its predecessor or the
standard modules for dcfs_base, closing ==== line, and nothing else
outside the copied body), and compares the concatenated bodies byte for
byte against git show <base>:formal/dcfs.tla. Includes the four
known-bad self-checks required by section 4.2 of
docs/plan/notes/dcfs-tla-split-2026-11-06.md.
"""

import argparse
import os
import re
import subprocess
import sys

CHAIN = (
    ("dcfs_base", 1, 829),
    ("dcfs_ns_reads", 830, 914),
    ("dcfs_phase1", 915, 1006),
    ("dcfs_ns_mutations", 1007, 1386),
    ("dcfs_sync", 1387, 1533),
    ("dcfs_interrupt", 1534, 1618),
    ("dcfs_atime", 1619, 1816),
    ("dcfs_borndirty", 1817, 1986),
    ("dcfs_steps", 1987, 2515),
    ("dcfs", 2516, 3062),
)
CHAIN_NAMES = tuple(name for name, _, _ in CHAIN)

SPDX_LINE = b"\\* SPDX-License-Identifier: MIT\n"
ORIG_HEADER = (
    b"-------------------------------- MODULE dcfs "
    b"--------------------------------\n"
)
BASE_EXTENDS = b"EXTENDS Naturals, FiniteSets, Sequences, TLC\n"
CLOSING_LINE = b"=" * 77 + b"\n"
HEADER_RE = re.compile(rb"^-{4,}\s*MODULE\s+([A-Za-z0-9_]+)\s*-{4,}\n$")


def check_cut(modules_by_name, base_bytes):
    """Verify the ten module wrappers and byte-for-byte body equality."""
    if tuple(modules_by_name.keys()) != CHAIN_NAMES:
        raise ValueError(
            f"module list mismatch: {tuple(modules_by_name.keys())} != "
            f"{CHAIN_NAMES}"
        )

    reconstructed = bytearray()
    size_errors = []
    for idx, (name, start_line, end_line) in enumerate(CHAIN):
        raw = modules_by_name[name]
        lines = raw.splitlines(keepends=True)
        if len(lines) < 5:
            raise ValueError(f"{name}.tla: too short ({len(lines)} lines)")
        if lines[0] != SPDX_LINE:
            raise ValueError(f"{name}.tla: line 1 is not the SPDX header")

        match = HEADER_RE.match(lines[1])
        if not match:
            raise ValueError(
                f"{name}.tla: line 2 is not a valid MODULE header: {lines[1]!r}"
            )
        actual_name = match.group(1).decode("ascii")
        if actual_name != name:
            raise ValueError(
                f"{name}.tla: wrong module name {actual_name!r} "
                f"(expected {name!r})"
            )

        expected_extends = (
            BASE_EXTENDS
            if idx == 0
            else f"EXTENDS {CHAIN_NAMES[idx - 1]}\n".encode("ascii")
        )
        if lines[-1] != CLOSING_LINE:
            raise ValueError(
                f"{name}.tla: closing line is not 77 '=' characters"
            )

        extends_lines = [
            (line_no, line)
            for line_no, line in enumerate(lines[2:-1], start=3)
            if line.lstrip().startswith(b"EXTENDS ")
        ]
        if len(extends_lines) != 1:
            raise ValueError(
                f"{name}.tla: expected exactly 1 EXTENDS line, "
                f"found {len(extends_lines)}: {extends_lines!r}"
            )
        ext_line_no, ext_line = extends_lines[0]
        if ext_line != expected_extends:
            raise ValueError(
                f"{name}.tla:{ext_line_no}: wrong EXTENDS line {ext_line!r} "
                f"(expected {expected_extends!r})"
            )
        if idx > 0 and ext_line_no != 3:
            raise ValueError(
                f"{name}.tla: EXTENDS must be on line 3, found on "
                f"line {ext_line_no}"
            )

        body_start = 2 if idx == 0 else 3
        body_lines = lines[body_start:-1]
        for line_no, line in enumerate(body_lines, start=body_start + 1):
            stripped = line.lstrip()
            if HEADER_RE.match(line):
                raise ValueError(
                    f"{name}.tla:{line_no}: extra MODULE header in body"
                )
            if stripped.startswith(b"===="):
                raise ValueError(
                    f"{name}.tla:{line_no}: closing ==== inside body"
                )

        if idx == 0:
            mod_orig_lines = [SPDX_LINE, ORIG_HEADER] + body_lines
        elif idx < len(CHAIN) - 1:
            mod_orig_lines = body_lines
        else:
            mod_orig_lines = body_lines + [lines[-1]]

        expected_count = end_line - start_line + 1
        if len(mod_orig_lines) != expected_count:
            size_errors.append(
                f"{name}.tla: body has {len(mod_orig_lines)} lines, "
                f"expected {expected_count} (lines {start_line}-{end_line})"
            )
        for line in mod_orig_lines:
            reconstructed.extend(line)

    reconstructed_bytes = bytes(reconstructed)
    if reconstructed_bytes != base_bytes:
        rec_lines = reconstructed_bytes.splitlines(keepends=True)
        base_lines = base_bytes.splitlines(keepends=True)
        for i, (r_line, b_line) in enumerate(zip(rec_lines, base_lines), 1):
            if r_line != b_line:
                raise ValueError(
                    f"body mismatch against base dcfs.tla at line {i}: "
                    f"got {r_line!r}, expected {b_line!r} "
                    f"(reconstructed {len(rec_lines)} lines / "
                    f"{len(reconstructed_bytes)} bytes, "
                    f"base {len(base_lines)} lines / {len(base_bytes)} bytes)"
                )
        raise ValueError(
            f"body length mismatch against base dcfs.tla: "
            f"reconstructed {len(rec_lines)} lines ({len(reconstructed_bytes)} "
            f"bytes), base {len(base_lines)} lines ({len(base_bytes)} bytes)"
        )
    if size_errors:
        raise ValueError("; ".join(size_errors))


def _expect_failure(check_name, modules, base_bytes, expected_substr):
    """Verify `check_cut` raises ValueError containing `expected_substr`."""
    try:
        check_cut(modules, base_bytes)
    except ValueError as err:
        msg = str(err)
        if expected_substr not in msg:
            raise AssertionError(
                f"self-check {check_name} failed for wrong reason: "
                f"expected {expected_substr!r} in {msg!r}"
            ) from err
        return (check_name, f"FAIL as expected: {msg}")
    raise AssertionError(f"self-check {check_name} unexpectedly passed")


def run_self_checks(modules_by_name, base_bytes):
    """Run the self-checks and assert each expected error substring."""
    results = []

    # 1. A dropped line.
    bad_dropped = dict(modules_by_name)
    sync_lines = bad_dropped["dcfs_sync"].splitlines(keepends=True)
    bad_dropped["dcfs_sync"] = b"".join(sync_lines[:10] + sync_lines[11:])
    results.append(
        _expect_failure(
            "dropped_line",
            bad_dropped,
            base_bytes,
            "body mismatch against base dcfs.tla at line 1394",
        )
    )

    # 2. A moved definition (shifts a slice boundary while keeping total
    # concatenation identical).
    bad_moved = dict(modules_by_name)
    nr_lines = bad_moved["dcfs_ns_reads"].splitlines(keepends=True)
    p1_lines = bad_moved["dcfs_phase1"].splitlines(keepends=True)
    moved_chunk = nr_lines[-11:-1]
    bad_moved["dcfs_ns_reads"] = b"".join(nr_lines[:-11] + [nr_lines[-1]])
    bad_moved["dcfs_phase1"] = b"".join(
        p1_lines[:3] + moved_chunk + p1_lines[3:]
    )
    results.append(
        _expect_failure(
            "moved_definition",
            bad_moved,
            base_bytes,
            "dcfs_ns_reads.tla: body has 75 lines, expected 85",
        )
    )

    # 3. An extra EXTENDS.
    bad_extends = dict(modules_by_name)
    ns_lines = bad_extends["dcfs_ns_mutations"].splitlines(keepends=True)
    bad_extends["dcfs_ns_mutations"] = b"".join(
        ns_lines[:3] + [b"EXTENDS TLC\n"] + ns_lines[3:]
    )
    results.append(
        _expect_failure(
            "extra_extends",
            bad_extends,
            base_bytes,
            "dcfs_ns_mutations.tla: expected exactly 1 EXTENDS line, found 2",
        )
    )

    # 4. A wrong module name.
    bad_name = dict(modules_by_name)
    atime_lines = bad_name["dcfs_atime"].splitlines(keepends=True)
    atime_lines[1] = (
        b"----------------------------- MODULE dcfs_wrong "
        b"----------------------------\n"
    )
    bad_name["dcfs_atime"] = b"".join(atime_lines)
    results.append(
        _expect_failure(
            "wrong_module_name",
            bad_name,
            base_bytes,
            "dcfs_atime.tla: wrong module name 'dcfs_wrong' "
            "(expected 'dcfs_atime')",
        )
    )

    # 5. A wrong-reason failure is rejected by _expect_failure.
    bad_wrong_reason = dict(modules_by_name)
    swap_lines = bad_wrong_reason["dcfs_ns_reads"].splitlines(keepends=True)
    swap_lines[5:10], swap_lines[10:15] = swap_lines[10:15], swap_lines[5:10]
    bad_wrong_reason["dcfs_ns_reads"] = b"".join(swap_lines)
    try:
        _expect_failure(
            "moved_definition",
            bad_wrong_reason,
            base_bytes,
            "dcfs_ns_reads.tla: body has 75 lines, expected 85",
        )
    except AssertionError as err:
        msg = str(err)
        if "failed for wrong reason" not in msg:
            raise AssertionError(
                "self-check wrong_reason_rejected caught wrong "
                f"AssertionError: expected 'failed for wrong reason' in {msg!r}"
            ) from err
        results.append(("wrong_reason_rejected", f"PASS: {msg}"))
    else:
        raise AssertionError(
            "self-check wrong_reason_rejected failed to catch wrong reason"
        )

    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--base",
        default="f4bde0b9",
        help="Base git revision holding the pre-split formal/dcfs.tla.",
    )
    parser.add_argument(
        "--formal-dir",
        default="formal",
        help="Directory holding the ten split TLA+ modules.",
    )
    parser.add_argument(
        "--self-check",
        action="store_true",
        help="Also run the four known-bad self-checks.",
    )
    args = parser.parse_args()

    base_bytes = subprocess.check_output(
        ["git", "show", f"{args.base}:formal/dcfs.tla"]
    )
    modules_by_name = {}
    for name in CHAIN_NAMES:
        path = os.path.join(args.formal_dir, f"{name}.tla")
        with open(path, "rb") as f:
            modules_by_name[name] = f.read()

    check_cut(modules_by_name, base_bytes)
    print(
        f"PASS: 10 modules in {args.formal_dir}/ match "
        f"{args.base}:formal/dcfs.tla byte for byte "
        f"({len(base_bytes)} bytes, "
        f"{len(base_bytes.splitlines())} lines)."
    )

    if args.self_check:
        for check_name, outcome in run_self_checks(modules_by_name, base_bytes):
            print(f"SELF-CHECK {check_name}: {outcome}")


if __name__ == "__main__":
    sys.exit(main())
