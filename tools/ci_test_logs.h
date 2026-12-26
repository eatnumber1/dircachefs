// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_CI_TEST_LOGS_H_
#define DCFS_TOOLS_CI_TEST_LOGS_H_

// What a CI job says and keeps of the tests it ran, read from the directory
// that `bazel-testlogs` links to.
#include <string>

#include "absl/status/status.h"

namespace dcfs {

// Copies every test's log, result and guest console (test.outputs/) from the
// directory `testlogs` to the same path under `out`: a link into the output
// base is not followed by actions/upload-artifact. Bazel leaves its outputs
// read-only; the copies are the job's own to write. A file that cannot be
// copied does not keep the others from it, and is the error.
absl::Status CopyTestLogs(const std::string &testlogs, const std::string &out);

// One line that says which accelerator the tests of `testlogs` used:
// run-qemu.sh logs "using tcg" when it falls back to emulation and nothing
// when it uses KVM.
std::string AcceleratorOf(const std::string &testlogs);

}  // namespace dcfs

#endif  // DCFS_TOOLS_CI_TEST_LOGS_H_
