// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_MOUNT_STATS_TEXT_H_
#define DCFS_TESTONLY_MOUNT_STATS_TEXT_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"

namespace dcfs {

// The /proc/PID/mountstats of a mount namespace with one NFS mount, whose
// client has made `count` silly renames (dcfs/silly_renames.h): the text of
// Linux 6.18, cut to what dcfs looks at.
inline std::string MountStatsText(uint64_t count,
                                  std::string_view type = "nfs4",
                                  std::string_view version = "1.1") {
  return absl::StrCat(
      "device tmpfs mounted on / with fstype tmpfs\n"
      "device server:/a\\040b mounted on /nfs with fstype ",
      type, " statvers=", version,
      "\n\topts:\trw,vers=4.2,hard,proto=tcp\n\tage:\t7\n"
      "\tevents:\t1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 21 ",
      count,
      " 23 24 25 26 27 \n\tbytes:\t0 0 0 0 0 0 0 0 \n"
      "\tRPC iostats version: 1.1  p/v: 100003/4 (nfs)\n");
}

}  // namespace dcfs

#endif  // DCFS_TESTONLY_MOUNT_STATS_TEXT_H_
