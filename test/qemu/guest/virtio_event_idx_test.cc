// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// No virtio device of a guest may have negotiated VIRTIO_RING_F_EVENT_IDX
// (row F1499). A one-CPU TCG guest has no memory fence (QEMU emits its LOCK
// ADD as a plain add), so the device's and the driver's notification
// suppression can each read the other's old index, and a queue then waits
// for ever: 36 of 241 runs of one test with the feature on, none of 80 with
// two CPUs. run-qemu.sh turns the feature off for every virtio device; this
// reads what the guest negotiated with a disk and with the SCSI controller.

#include <cstddef>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::Eq;
using ::testing::Ge;
using ::testing::Gt;
using ::testing::SizeIs;

// Bit 29 of a virtio device's features, as sysfs prints them: one character
// for each bit, bit 0 first.
constexpr size_t kEventIdxBit = 29;
constexpr char kDevices[] = "/sys/bus/virtio/devices";

TEST(VirtioEventIdxTest, NoDeviceNegotiatedIt) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       testonly::ListDirectory(kDevices));
  // The test's virtio-blk disk and its SCSI controller, at least.
  ASSERT_THAT(names, SizeIs(Ge(2))) << testing::PrintToString(names);
  for (const std::string &name : names) {
    ASSERT_OK_AND_ASSIGN(std::string features,
                         testonly::ReadFileToString(
                             absl::StrCat(kDevices, "/", name, "/features")));
    ASSERT_THAT(features, SizeIs(Gt(kEventIdxBit))) << name;
    EXPECT_THAT(features[kEventIdxBit], Eq('0')) << name << ": " << features;
  }
}

}  // namespace
}  // namespace dcfs
