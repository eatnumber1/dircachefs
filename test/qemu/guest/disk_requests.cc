// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/disk_requests.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"

namespace dcfs {
namespace {

// The fields of a line of /proc/diskstats, from 0
// (Documentation/admin-guide/iostats.rst, Linux v7.3-rc7).
constexpr size_t kName = 2;
constexpr size_t kReads = 3;
constexpr size_t kWrites = 7;
constexpr size_t kInFlight = 11;

// The requests of the disk `name`, or nothing while one is in flight.
absl::StatusOr<std::optional<DiskRequests>> Parse(std::string_view diskstats,
                                                  std::string_view name) {
  for (std::string_view line : absl::StrSplit(diskstats, '\n')) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (fields.size() <= kInFlight || fields[kName] != name) continue;
    DiskRequests requests;
    uint64_t in_flight = 0;
    if (!absl::SimpleAtoi(fields[kReads], &requests.reads) ||
        !absl::SimpleAtoi(fields[kWrites], &requests.writes) ||
        !absl::SimpleAtoi(fields[kInFlight], &in_flight)) {
      return InvalidArgumentErrorBuilder() << "no counters in: " << line;
    }
    if (in_flight != 0) return std::nullopt;
    return requests;
  }
  return NotFoundErrorBuilder() << "no disk " << name << " in: " << diskstats;
}

}  // namespace

absl::StatusOr<DiskRequests> RequestsOfQuietDisk(
    std::string_view name,
    absl::FunctionRef<absl::StatusOr<std::string>()> read) {
  std::optional<DiskRequests> requests;
  while (!requests.has_value()) {
    ASSIGN_OR_RETURN(std::string diskstats, read());
    ASSIGN_OR_RETURN(requests, Parse(diskstats, name));
  }
  return *requests;
}

absl::StatusOr<std::string> DiskMountedAt(std::string_view mounts,
                                          std::string_view mountpoint) {
  for (std::string_view line : absl::StrSplit(mounts, '\n')) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    if (fields.size() < 2 || fields[1] != mountpoint) continue;
    std::string_view device = fields[0];
    return std::string(device.substr(device.rfind('/') + 1));
  }
  return NotFoundErrorBuilder()
         << "nothing is mounted at " << mountpoint << " in: " << mounts;
}

}  // namespace dcfs
