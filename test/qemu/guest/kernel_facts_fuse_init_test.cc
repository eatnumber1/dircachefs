// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What each tested kernel offers in FUSE_INIT: the protocol minor,
// max_readahead and the 64-bit flags, as dcfs/testonly/fuse_init_offers.h
// records them. dcfs's own INIT reply is checked against libfuse's for
// exactly these offers (dcfs/fuse_wire_golden.txt), so a changed offer is a
// kernel change that reply must be checked against again. The offer is
// fs/fuse/inode.c:fuse_send_init's (Linux v7.3-rc7 and v6.12): a fixed set
// of flags, those the kernel's configuration adds, and max_readahead from
// the mount's backing device info.
#include <fcntl.h>
#include <linux/fuse.h>
#include <sys/utsname.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/fixed_array.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/fuse_init_offers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// "major.minor" of a uname release such as 6.12.122.
std::string SeriesOf(std::string_view release) {
  std::vector<std::string_view> parts =
      absl::StrSplit(release, absl::MaxSplits(absl::ByAnyChar(".-"), 2));
  return parts.size() < 2 ? std::string(release)
                          : absl::StrCat(parts[0], ".", parts[1]);
}

TEST(FuseInitFactsTest, TheKernelsOfferIsTheRecordedOne) {
  std::string mnt = absl::StrCat(TestTmp(), "/init_offer_mnt");
  ASSERT_THAT(Mkdir(mnt), IsOk());
  absl::Cleanup remove_mnt = [&] {
    EXPECT_THAT(BackingUnlinkat(DirFd::Cwd(), mnt, AT_REMOVEDIR), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(FileDescriptor device,
                       BackingOpenat(DirFd::Cwd(), "/dev/fuse", O_RDWR));
  std::string data = FuseMountData(device);
  ASSERT_THAT(BackingMount("init-offer-fact", mnt, "fuse", 0, data.c_str()),
              IsOk());
  absl::Cleanup unmount = [&] { EXPECT_THAT(BackingUmount2(mnt, 0), IsOk()); };

  // The mount queued the INIT (fs/fuse/inode.c:fuse_fill_super and
  // fuse_send_init); FUSE_MIN_READ_BUFFER is the smallest buffer a read of
  // the device takes (fs/fuse/dev.c:fuse_dev_do_read).
  absl::FixedArray<char> buffer(FUSE_MIN_READ_BUFFER);
  ASSERT_OK_AND_ASSIGN(size_t n,
                       BackingRead(device, buffer.data(), buffer.size()));
  ASSERT_EQ(n, sizeof(fuse_in_header) + sizeof(fuse_init_in));
  fuse_in_header header = {};
  std::memcpy(&header, buffer.data(), sizeof(header));
  ASSERT_EQ(header.opcode, FUSE_INIT);
  fuse_init_in init = {};
  std::memcpy(&init, buffer.data() + sizeof(header), sizeof(init));
  ASSERT_NE(init.flags & FUSE_INIT_EXT, 0u);
  // flags2 is the upper half of the 64-bit flags (the header's comment).
  constexpr int kFlags2Shift = 32;
  uint64_t flags = init.flags | (uint64_t{init.flags2} << kFlags2Shift);

  ASSERT_OK_AND_ASSIGN(struct utsname uts, syscalls::uname());
  std::string series = SeriesOf(uts.release);
  std::optional<InitOfferFacts> recorded = RecordedInitOffer(series);
  ASSERT_TRUE(recorded.has_value())
      << "no recorded INIT offer for Linux " << uts.release;
  InitOfferFacts expected = recorded.value_or(InitOfferFacts{});
  SCOPED_TRACE(absl::StrCat("Linux ", uts.release));
  EXPECT_EQ(init.major, FUSE_KERNEL_VERSION);
  EXPECT_EQ(init.minor, expected.minor);
  EXPECT_EQ(init.max_readahead, expected.max_readahead);
  EXPECT_EQ(flags, expected.flags)
      << absl::StrCat("offered 0x", absl::Hex(flags));
}

}  // namespace
}  // namespace dcfs
