#!/bin/bash
# SPDX-License-Identifier: MIT
# Every package of the repository that defines a test target is a test root of
# //tools:test_graph (F200): it is listed in TEST_ROOT_PACKAGES
# (tools/test_roots.bzl) and defines `every_test`, the test_suite that holds all
# its tests, which is the genquery's scope. A new package with tests that is in
# neither would silently fall outside the graph test_first_tool reads, and a
# slice's tests there would not be found.
#
# The packages are the BUILD.bazel files git tracks (as format_test and
# repo_shape_test walk the tree, through MODULE.bazel's real path), and a test
# target is a rule buildozer reports as a *_test or a test_suite, read as
# syntax like test_first_tool reads BUILD files.
set -euo pipefail

anchor=$(realpath "$1")
buildozer=$(realpath "$2")
workspace=$(dirname "${anchor}")
roots_file=${workspace}/tools/test_roots.bzl

if [ ! -f "${roots_file}" ]; then
  echo "FAIL: ${roots_file} does not exist (TEST_ROOT_PACKAGES)" >&2
  exit 1
fi
mapfile -t roots < <(sed -n '/^TEST_ROOT_PACKAGES = \[/,/^]/p' "${roots_file}" |
  grep -o '"[^"]*"' | tr -d '"')
if [ "${#roots[@]}" -eq 0 ]; then
  echo "FAIL: ${roots_file} lists no TEST_ROOT_PACKAGES" >&2
  exit 1
fi

cd "${workspace}"
failed=0
while IFS= read -r build; do
  package=$(dirname "${build}")
  [ "${package}" = "." ] && package=""
  # A rule that is a test, or a test_suite other than every_test itself.
  tests=$("${buildozer}" 'print kind label' "//${package}:*" 2>/dev/null |
    awk '($1 ~ /_test$/ || $1 == "test_suite") && $2 !~ /:every_test$/' || true)
  [ -n "${tests}" ] || continue
  listed=0
  for root in "${roots[@]}"; do
    [ "${root}" = "${package}" ] && listed=1
  done
  if [ "${listed}" -eq 0 ]; then
    echo "FAIL: ${build} defines tests but ${package:-the root package} is not in TEST_ROOT_PACKAGES" >&2
    failed=1
  elif ! grep -q 'name = "every_test"' "${build}"; then
    echo "FAIL: ${build} defines no test_suite every_test" >&2
    failed=1
  fi
done < <(git ls-files -- 'BUILD.bazel' '*/BUILD.bazel')

for root in "${roots[@]}"; do
  if [ ! -f "${root}/BUILD.bazel" ]; then
    echo "FAIL: TEST_ROOT_PACKAGES lists ${root}, which has no BUILD.bazel" >&2
    failed=1
  fi
done
exit "${failed}"
