// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/atime_fixture.h"

#include <fcntl.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)

#include <cstdint>
#include <optional>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/protocol_events.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

}  // namespace

absl::StatusOr<std::optional<DirtyNeeds>> NeedsIn(sqlite3::Connection &db,
                                                  InodeId id) {
  ASSIGN_OR_RETURN(sqlite3::Statement *absl_nonnull stmt,
                   db.Prepared("SELECT needs FROM dirty WHERE inode = ?"));
  absl::Cleanup reset = [stmt] { stmt->Reset().IgnoreError(); };
  RETURN_IF_ERROR(stmt->Bind(1, id));
  ASSIGN_OR_RETURN(bool found, stmt->Step());
  if (!found) return std::nullopt;
  return static_cast<DirtyNeeds>(stmt->Column<int64_t>(0));
}

void SyncCount::ObjectSyncing(Context & /*ctx*/, Ino /*id*/) { ++count; }

void AttrsAtTheProbesEnd::RecoveryDone(Context &ctx) {
  absl::StatusOr<CachedAttr> attr = GetAttr(ctx, id_);
  valid = attr.ok() && attr->valid;
}

void AtimeTest::TearDown() {
  if (remounted_) {
    BackingMount(nullptr, ::testing::TempDir(), nullptr,
                 MS_REMOUNT | MS_RELATIME, nullptr)
        .IgnoreError();
  }
  DirCacheFSTest::TearDown();
}

void DeadConnectionTest::SetUp() {
  AtimeTest::SetUp();
  // Beside the source tree, outside it.
  connections_path_ = absl::StrCat(source_, "-connections");
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), connections_path_, 0700), IsOk());
  ASSERT_OK_AND_ASSIGN(
      connections_,
      BackingOpenat(DirFd::Cwd(), connections_path_, O_RDONLY | O_DIRECTORY));
}

void DeadConnectionTest::TearDown() {
  AtimeTest::TearDown();
  if (!connections_path_.empty()) RemoveAll(connections_path_);
}

}  // namespace dcfs
