// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every virtio device of a guest negotiates VIRTIO_RING_F_EVENT_IDX, QEMU's
// default (row F1499). With it on, a one-CPU TCG guest once lost a queue's
// notification, because QEMU emitted the guest's LOCK ADD (its memory fence)
// as a plain add; since the guest has a possible second CPU (maxcpus, row
// F1578) the fence is real, and 1600 runs of two tests showed no hang.
// run-qemu.sh passes no word about it; this reads what the guest negotiated
// with a disk and with the SCSI controller.

#include <cstddef>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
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

TEST(VirtioEventIdxTest, EveryDeviceNegotiatedIt) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names, ListDirectory(kDevices));
  // The test's virtio-blk disk and its SCSI controller, at least.
  ASSERT_THAT(names, SizeIs(Ge(2))) << testing::PrintToString(names);
  for (const std::string &name : names) {
    ASSERT_OK_AND_ASSIGN(
        std::string features,
        ReadFileToString(absl::StrCat(kDevices, "/", name, "/features")));
    ASSERT_THAT(features, SizeIs(Gt(kEventIdxBit))) << name;
    EXPECT_THAT(features[kEventIdxBit], Eq('1')) << name << ": " << features;
  }
}

}  // namespace
}  // namespace dcfs
