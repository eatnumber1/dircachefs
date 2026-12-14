#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Enable tracked hooks locally; run with bazel run //tools:install_hooks.
# `-- --guard-main`, in the main checkout only, also makes
# tools/githooks/reference-transaction refuse to move main over a range the
# history gate (tools/history_gate.sh) has not passed. Then the hooks run from
# copies in GIT_COMMON_DIR/hooks, which a tip's work tree cannot replace before
# main moves (the hook's header says why and how they are refreshed).
set -euo pipefail

# Bazel's run command sets BUILD_WORKSPACE_DIRECTORY to the invoking checkout.
# git-config(1), core.hooksPath: relative paths use the hook's working
# directory.
cd "${BUILD_WORKSPACE_DIRECTORY:-$PWD}"
case "${1-}" in
  "") exec git config --local core.hooksPath tools/githooks ;;
  --guard-main) ;;
  *) echo "usage: install_hooks.sh [--guard-main]" >&2; exit 2 ;;
esac
hooks="$(git rev-parse --path-format=absolute --git-common-dir)/hooks"
mkdir -p "${hooks}"
cp tools/githooks/* tools/history_gate.sh "${hooks}/"
git config --local --type=bool dcfs.guardMain true
# pack-refs (which `git gc` runs) prunes main's loose ref in a transaction
# the hook cannot tell from main's deletion, so this checkout packs no refs.
git config --local --type=bool gc.packRefs false
exec git config --local core.hooksPath "${hooks}"
