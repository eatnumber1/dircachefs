// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Kernel facts: what kernel_facts_listing_test.cc pins of each file system, for
// an NFS client of it: a name that nobody changes comes exactly once from one
// open directory, whether the other names change through the same client or
// behind it. By NFSv4.2: dcfs refuses a source of an earlier version than 4.1
// (nfs_client.cc).
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_served_disk.h"
#include "test/qemu/guest/listing_under_change.h"

namespace dcfs {
namespace {

struct ServedDevice {
  std::string_view name;
  // Empty for the test's own disk.
  std::string device;
  std::string fstype;
};

class NfsListingTest : public ServedDiskTest,
                       public testing::WithParamInterface<ServedDevice> {
 protected:
  static void ExpectNamesOnce() {
    std::string by_client = absl::StrCat(Server(), "/by_client");
    std::string behind_it = absl::StrCat(Server(), "/behind_it");
    ASSERT_THAT(Mkdir(by_client), absl_testing::IsOk());
    ASSERT_THAT(Mkdir(behind_it), absl_testing::IsOk());
    {
      SCOPED_TRACE("changed by the client");
      std::string client = absl::StrCat(Client(), "/by_client");
      ASSERT_NO_FATAL_FAILURE(
          ExpectKeptNamesOnceInEachShape(by_client, client, client));
    }
    SCOPED_TRACE("changed behind the client");
    ASSERT_NO_FATAL_FAILURE(ExpectKeptNamesOnceInEachShape(
        behind_it, absl::StrCat(Client(), "/behind_it"), behind_it));
  }
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NfsListingTest, AnUnchangedNameComesOnce) {
  if (GetParam().device.empty()) {
    ASSERT_NO_FATAL_FAILURE(ServeTestDisk());
  } else {
    ASSERT_NO_FATAL_FAILURE(ServeDevice(GetParam().device, GetParam().fstype));
  }
  ExpectNamesOnce();
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, NfsListingTest,
    testing::Values(ServedDevice{"AnUnchangedNameOfExt4ComesOnce", "", "ext4"},
                    ServedDevice{"AnUnchangedNameOfExt4WithoutAnIndexComesOnce",
                                 "/dev/dcfs-scsi/sdd", "ext4"},
                    ServedDevice{"AnUnchangedNameOfBtrfsComesOnce",
                                 "/dev/dcfs-scsi/sdb", "btrfs"},
                    ServedDevice{"AnUnchangedNameOfXfsComesOnce",
                                 "/dev/dcfs-scsi/sdc", "xfs"}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
