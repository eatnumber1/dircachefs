// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One function that `bazel coverage` measures (.bazelrc), for a guest test that
// would link none, as one whose subject is in a module does. A guest makes
// lcov of the test's profile (run-qemu.sh), and that fails for a program with
// no measured code: as a lost profile, as the profile runtime lacks a variable
// that the compiler defines there, and as "no coverage data found".

namespace dcfs {
namespace {

[[gnu::used]] void MeasuredCode() {}

}  // namespace
}  // namespace dcfs
