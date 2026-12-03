#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Enable tracked hooks locally; run with bazel run //tools:install_hooks.
set -euo pipefail

# Bazel's run command sets BUILD_WORKSPACE_DIRECTORY to the invoking checkout.
# git-config(1), core.hooksPath: relative paths use the hook's working
# directory.
cd "${BUILD_WORKSPACE_DIRECTORY:-$PWD}"
exec git config --local core.hooksPath tools/githooks
