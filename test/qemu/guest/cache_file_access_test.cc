// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The cache's files must not give others an access that SOURCE's root
// directory does not (docs/design.md): they hold every cached name, attribute
// and symlink target. The owner's and the group's part of the check are in
// guest/cache_permissions.sh.
#include <sys/types.h>

#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;

// Starts dcfs on a new source, named `name`, whose root has the mode
// `source_mode`, with a cache database that is there already, empty, with the
// mode `cache_mode`.
absl::StatusOr<std::unique_ptr<DcfsMount>> StartWithModes(std::string_view name,
                                                          mode_t source_mode,
                                                          mode_t cache_mode) {
  std::string source = absl::StrCat(TestTmp(), "/", name);
  std::string cache_db = absl::StrCat(source, ".db");
  absl::Status made = Mkdir(source);
  made.Update(syscalls::chmod(source, source_mode));
  made.Update(WriteFile(cache_db));
  made.Update(syscalls::chmod(cache_db, cache_mode));
  if (!made.ok()) return made;
  return DcfsMount::Start(
      {.source = source, .mountpoint = "/mnt", .cache_db = cache_db});
}

TEST(CacheFileAccessTest,
     ACacheOthersCanReadIsRefusedIfTheSourceIsNotReadable) {
  EXPECT_THAT(StartWithModes("read", 0751, 0604),
              StatusIs(testing::_,
                       AllOf(HasSubstr("grants others read the backing root "
                                       "does not"),
                             HasSubstr("is mode 0604"))));
}

TEST(CacheFileAccessTest,
     ACacheOthersCanWriteIsRefusedIfTheSourceIsNotWritable) {
  EXPECT_THAT(StartWithModes("write", 0755, 0602),
              StatusIs(testing::_,
                       AllOf(HasSubstr("grants others write the backing root "
                                       "does not"),
                             HasSubstr("is mode 0602"))));
}

}  // namespace
}  // namespace dcfs
