#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Prepares the `osv` job (plan step 5.3): checks osv-scanner.toml's ignores
# (every one needs a reason and an expiry date that has not passed), checks
# the pinned upstream tags against their commits (network), and writes to osv/:
#   shipped.cdx.json   the SBOM of what the dcfs binary links (gates)
#   shipped-debs.cdx.json  its Debian package (glibc's startfiles), scanned by package (gates)
#   testonly.cdx.json  the SBOM of everything else (informational)
#   shipped-git/       one detached git root per shipped component, the form
#                      in which osv-scanner takes commits (tools/sbom/README.md)
#   seeded-git/        the same for the known-vulnerable self-check fixture
# Uses the runner's python3 (3.11 or newer: tomllib); //tools/sbom:sbom_test
# runs the same code under Bazel's hermetic interpreter.
set -euo pipefail
cd "$(dirname "$0")/../.."
python3 tools/sbom/sbom.py check-ignores --config osv-scanner.toml
python3 tools/sbom/sbom.py verify-commits
rm -rf osv
mkdir -p osv
# The Debian packages of every set: the NFS rootfs's and the trixie sets'
# locks (//third_party/debian:sbom_debs builds the same file for sbom_test).
cat third_party/debian/debs.lock third_party/debian/trixie_host.lock \
  third_party/debian/trixie_guest.lock third_party/debian/trixie_python.lock \
  third_party/debian/trixie_xfstests.lock \
  third_party/debian/trixie_xfstests_build.lock |
  LC_ALL=C sort -u >osv/debs.lock
python3 tools/sbom/sbom.py generate --out-dir osv --debs-lock osv/debs.lock
python3 tools/sbom/sbom.py git-roots --sbom osv/shipped.cdx.json --out-dir osv/shipped-git
python3 tools/sbom/sbom.py git-roots --sbom tools/sbom/testdata/seeded_vulnerable.cdx.json \
  --out-dir osv/seeded-git
