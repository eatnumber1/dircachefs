// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/kernel_facts_btrfs_subvol.h"

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/source_clone.h"

namespace dcfs {

void SubvolFactsTest::SetUp() {
  base_ = absl::StrCat(
      TestTmp(), "/",
      ::testing::UnitTest::GetInstance()->current_test_info()->name());
  ASSERT_THAT(Mkdir(base_), ::absl_testing::IsOk());
  ASSERT_THAT(Mkdir(Src()), ::absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(clone_, CloneInPrivateNamespace(Src()));
  ASSERT_OK_AND_ASSIGN(root_, OpenRoot(clone_));
}

void SubvolFactsTest::TearDown() {
  subvolumes_.DeleteAll();
  RemoveAll(base_);
}

}  // namespace dcfs
