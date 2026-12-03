# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Prints one section of the pinned Google style guides as Markdown.

    bazel run //tools:google_section -- cpp#Header_Files

The argument is `<guide>#<anchor>` (cpp, python or shell), the `source:` of a
stub under docs/rules/google/. The text comes from the pinned copy only, the
archive Bazel fetched (third_party/google_styleguide); the C++ guide is HTML
and goes through the pinned pandoc, the other two are Markdown already.
"""

import argparse
import os
import subprocess
import sys

import pinned_guides


def pandoc_converter(pandoc):
    def to_markdown(html):
        return subprocess.run(
            [pandoc, "-f", "html", "-t", "gfm-raw_html", "--wrap=none"],
            input=html, capture_output=True, text=True, check=True).stdout
    return to_markdown


def main(argv):
    parser = argparse.ArgumentParser(prog="google_section",
                                     description=__doc__)
    parser.add_argument("--pinned-file", required=True,
                        help="a file of the pinned archive (cppguide.html)")
    parser.add_argument("--pandoc", required=True, help="the pinned pandoc")
    parser.add_argument("source", help="<guide>#<anchor>")
    args = parser.parse_args(argv)
    guide, separator, anchor = args.source.partition("#")
    if not separator or not anchor:
        print("google_section: %r is not <guide>#<anchor>" % args.source,
              file=sys.stderr)
        return 1
    pinned = os.path.dirname(os.path.abspath(args.pinned_file))
    try:
        text = pinned_guides.section_text(
            pinned, guide, anchor, pandoc_converter(args.pandoc))
    except KeyError:
        found = ([s.anchor for s in pinned_guides.sections(pinned, guide)]
                 if guide in pinned_guides.GUIDES else [])
        print("google_section: %s is not a section of the pinned copy; "
              "the sections of %s: %s" % (args.source, guide, ", ".join(found)),
              file=sys.stderr)
        return 1
    sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
