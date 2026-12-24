// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The short link by which host_sh_launcher puts a directory of tools on PATH.
#ifndef TEST_QEMU_HOST_TOOLS_LINK_H_
#define TEST_QEMU_HOST_TOOLS_LINK_H_

#include <string>

#include "absl/status/statusor.h"

namespace dcfs {

// A link to `directory` at a path that does not grow with it, since the
// kernel reads a #! line only so far and a sandbox or a deep output base
// makes the directory's own path long: PATH, and so every `#!$PATH/sh` a
// script writes, is that link. The link's parent is the user's own and
// closed to others, so no one else can put a different directory behind it;
// a symlink in its place is refused, not followed. Links accumulate, one per
// distinct directory, and are never removed: a link whose directory is gone
// dangles, which harms nothing. Never remove one, nor `parent`, in a test
// either: under Bazel's processwrapper-sandbox (GitHub's runners) all tests
// share /tmp, and one that runs meanwhile finds its PATH through its link.
absl::StatusOr<std::string> HostToolsLink(const std::string &parent,
                                          const std::string &directory);

}  // namespace dcfs

#endif  // TEST_QEMU_HOST_TOOLS_LINK_H_
