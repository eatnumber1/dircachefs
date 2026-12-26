# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Test of .bazelrc's downloader config (step 25.84): .bazelrc enables
tools/bazel_downloader.cfg, and the config rewrites libpfm's registry host,
which did not resolve on 2026-10-21, to downloads.sourceforge.net, and gives
libaio a second address. Without this test a dropped .bazelrc line passes every
warm-cache run.

It also checks .bazelrc's bounds on a Bazel server's memory (2026-12-19; 25
servers held 23 GB resident because no -Xmx was set): a maximum heap, a
periodic collection that returns an idle heap, and a short idle exit.

The config is applied as Bazel 9.2 does for the `rewrite` directive this
config uses (downloader/UrlRewriterConfig.java, tag 9.2.0): lines split on
whitespace, `#` lines skipped, `rewrite` takes exactly three fields; and
UrlRewriter.applyRewriteRules: the pattern must match the whole URL without
its scheme, and `$N` is substituted.
"""

import os
import re
import sys
import unittest

BAZELRC = ""  # set from the command line: bazelrc=<path>

# libpfm's url in https://bcr.bazel.build/modules/libpfm/4.11.0.bcr.1/
# source.json, which MODULE.bazel.lock pins (line 129).
REGISTRY_URL = (
    "https://netcologne.dl.sourceforge.net/project/perfmon2/libpfm4/"
    "libpfm-4.11.0.tar.gz"
)
FIXED_URL = (
    "downloads.sourceforge.net/project/perfmon2/libpfm4/"
    "libpfm-4.11.0.tar.gz"
)
# libaio's url in https://bcr.bazel.build/modules/libaio/0.3.113.bcr.2/
# source.json, which MODULE.bazel.lock pins.
LIBAIO_URL = (
    "https://codeberg.org/jmoyer/libaio/releases/download/libaio-0.3.113/"
    "libaio-0.3.113.tar.gz"
)
LIBAIO_DEBIAN_URL = (
    "snapshot.debian.org/archive/debian/20261006T082722Z/pool/main/liba/"
    "libaio/libaio_0.3.113.orig.tar.gz"
)
BAZELRC_LINE = "common --downloader_config=tools/bazel_downloader.cfg"


def read_lines(path):
    with open(path, encoding="utf-8") as f:
        return f.read().splitlines()


def rewrite_rules(path):
    """The (pattern, replacement) pairs of a config file, in order."""
    rules = []
    for line in read_lines(path):
        parts = line.split()
        if not parts or parts[0].startswith("#"):
            continue
        if parts[0] == "rewrite":
            if len(parts) != 3:
                raise ValueError(
                    "`rewrite` needs a pattern and a replacement: " + line
                )
            rules.append((re.compile(parts[1]), parts[2]))
        elif parts[0] not in ("allow", "block", "all_blocked_message"):
            raise ValueError("unknown directive: " + line)
    return rules


def apply_rules(rules, url):
    """UrlRewriter.applyRewriteRules: the rewritten URLs without scheme."""
    without_scheme = url.split("://", 1)[1]
    out = []
    for pattern, replacement in rules:
        m = pattern.fullmatch(without_scheme)
        if m:
            out.append(m.expand(re.sub(r"\$(\d+)", r"\\g<\1>", replacement)))
    return out or [without_scheme]


def config_rules():
    cfg = os.path.join(os.path.dirname(BAZELRC), "tools/bazel_downloader.cfg")
    return rewrite_rules(cfg)


class DownloaderConfigTest(unittest.TestCase):
    def test_bazelrc_enables_the_config(self):
        self.assertIn(BAZELRC_LINE, read_lines(BAZELRC))

    def test_config_rewrites_the_dead_mirror(self):
        self.assertEqual(
            apply_rules(config_rules(), REGISTRY_URL), [FIXED_URL]
        )

    def test_libaio_has_a_second_address(self):
        self.assertEqual(
            apply_rules(config_rules(), LIBAIO_URL),
            [LIBAIO_URL.removeprefix("https://"), LIBAIO_DEBIAN_URL],
        )

    def test_other_hosts_are_untouched(self):
        url = "https://github.com/google/benchmark/archive/v1.tar.gz"
        self.assertEqual(
            apply_rules(config_rules(), url),
            ["github.com/google/benchmark/archive/v1.tar.gz"],
        )


class BazelServerMemoryTest(unittest.TestCase):
    def jvm_args(self):
        return [
            line.split("=", 1)[1]
            for line in read_lines(BAZELRC)
            if line.startswith("startup --host_jvm_args=")
        ]

    def test_the_heap_has_a_maximum(self):
        maxima = [a for a in self.jvm_args() if a.startswith("-Xmx")]
        self.assertEqual(len(maxima), 1, maxima)
        self.assertRegex(maxima[0], r"-Xmx\d+[gGmM]")

    def test_the_collector_is_the_parallel_one(self):
        # Two collectors chosen at once, or an option of G1's without its use,
        # is a server that does not start or a setting that does nothing.
        options = [a for a in self.jvm_args() if "GC" in a]
        self.assertEqual(
            options, ["-XX:+UseParallelGC", "-XX:ParallelGCThreads=2"]
        )

    def test_an_idle_server_exits(self):
        self.assertIn("startup --max_idle_secs=2700", read_lines(BAZELRC))


if __name__ == "__main__":
    prefix = "bazelrc="
    BAZELRC = next(a for a in sys.argv if a.startswith(prefix))[len(prefix) :]
    sys.argv = [a for a in sys.argv if not a.startswith(prefix)]
    unittest.main()
