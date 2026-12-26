// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// bench/tree.h says on standard error, and returns false, when a file of the
// tree is not written whole: a write that stops short (the file-size limit of
// the process, RLIMIT_FSIZE of setrlimit(2): a write that starts below it
// writes up to it) and one that fails (at the limit, SIGXFSZ is ignored and
// write(2) fails with EFBIG).
#include <sys/resource.h>

// SIGXFSZ: misc-include-cleaner attributes the POSIX macros to this C header
// (docs/style.md, "A POSIX macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <signal.h>

#include <string>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls.h"
#include "bench/tree.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;

// chosen: below kBenchFileBytes, and above what the captured message needs.
constexpr rlim_t kShortBytes = 80;
constexpr rlim_t kNoBytes = 0;

// Lowers the file-size limit of this process for the test and puts it back.
class FileSizeLimit {
 public:
  explicit FileSizeLimit(rlim_t bytes) {
    absl::StatusOr<struct rlimit> got = syscalls::getrlimit(RLIMIT_FSIZE);
    EXPECT_THAT(got, IsOk());
    saved_ = got.ok() ? *got : saved_;
    struct rlimit lowered = saved_;
    lowered.rlim_cur = bytes;
    EXPECT_THAT(syscalls::setrlimit(RLIMIT_FSIZE, lowered), IsOk());
    ignored_ = syscalls::sigaction_handler(SIGXFSZ);
    EXPECT_THAT(syscalls::sigaction(SIGXFSZ, SIG_IGN), IsOk());
  }
  FileSizeLimit(const FileSizeLimit &) = delete;
  FileSizeLimit &operator=(const FileSizeLimit &) = delete;
  FileSizeLimit(FileSizeLimit &&) = delete;
  FileSizeLimit &operator=(FileSizeLimit &&) = delete;
  ~FileSizeLimit() {
    syscalls::setrlimit(RLIMIT_FSIZE, saved_).IgnoreError();
    if (ignored_.ok()) syscalls::sigaction(SIGXFSZ, *ignored_).IgnoreError();
  }

 private:
  struct rlimit saved_{};
  absl::StatusOr<syscalls::SignalHandler> ignored_ = SIG_DFL;
};

TEST(BenchTreeTest, AWriteThatStopsShortIsReported) {
  absl::StatusOr<std::string> root = ScriptNewDirectory("tree_short");
  ASSERT_THAT(root, IsOk());
  // Above what the captured message needs: the limit holds for every regular
  // file of the process, the capture of standard error among them.
  FileSizeLimit limit(kShortBytes);
  testing::internal::CaptureStderr();
  EXPECT_FALSE(MakeBenchTree(*root, 1, 0));
  EXPECT_THAT(testing::internal::GetCapturedStderr(),
              HasSubstr("wrote 80 of 100 bytes"));
}

TEST(BenchTreeTest, AWriteThatFailsIsNoTree) {
  absl::StatusOr<std::string> root = ScriptNewDirectory("tree_fail");
  ASSERT_THAT(root, IsOk());
  // The report goes to the log, not to a file the limit would cut.
  FileSizeLimit limit(kNoBytes);
  EXPECT_FALSE(MakeBenchTree(*root, 1, 0));
}

}  // namespace
}  // namespace dcfs
