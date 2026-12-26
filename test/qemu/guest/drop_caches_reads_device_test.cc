// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// After the guest's DropCachesQuiesced, the first stat of a file made before it
// reads the disk, in a QEMU guest and a UML guest alike. A UML kernel has no
// SMP, and with none Linux's mm/swap.c:lru_add_drain_all only drains the page
// batches of the one CPU (lru_add_drain) and never lru_add_and_bh_lrus_drain,
// which empties its buffer-head LRU (Linux v6.18.68, which the UML guest is).
// The filesystem's recently used metadata buffers then stay in memory across
// the drop, and a test that expects a read of the device after it reads
// nothing. DropCaches also flushes the buffers of every block device
// (BLKFLSBUF), which invalidates that LRU.
#include <cstdint>
#include <string>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

TEST(DropCachesReadsDeviceTest, TheFirstStatAfterTheDropReadsTheDisk) {
  std::string file = absl::StrCat(TestTmp(), "/cold");
  ASSERT_THAT(WriteFile(file), IsOk());
  ASSERT_THAT(DropCachesQuiesced(TestTmp()), IsOk());

  // vdb is the disk TestTmp() is on.
  ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
  ASSERT_THAT(syscalls::stat(file), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t after, CostCgroupReadRequests("vdb"));

  EXPECT_GT(after, before) << "the stat of a file the drop forgot read nothing";
}

}  // namespace
}  // namespace dcfs
