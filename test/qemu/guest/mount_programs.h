// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the tests of mount(8), umount(8) and fsck(8) with dcfs share: how such
// a program ended, the mounts at a path, and the dcfs daemons that run.
#ifndef TEST_QEMU_GUEST_MOUNT_PROGRAMS_H_
#define TEST_QEMU_GUEST_MOUNT_PROGRAMS_H_

#include <sys/types.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "gmock/gmock.h"

namespace dcfs {

// How a program ended and what it said.
struct Outcome {
  int status = -1;  // -1 if a signal ended it
  std::string said;
};

inline auto Exits(const testing::Matcher<int> &status,
                  const testing::Matcher<std::string> &said) {
  return absl_testing::IsOkAndHolds(
      testing::AllOf(testing::Field("status", &Outcome::status, status),
                     testing::Field("said", &Outcome::said, said)));
}

// Runs `path` as `argv`. What it says ends with it: a daemon that it leaves
// running is not waited for.
absl::StatusOr<Outcome> RunAs(std::string_view path,
                              const std::vector<std::string> &argv,
                              ProgramSetting setting = {});

// A line of the mount table.
struct Mount {
  std::vector<std::string> options;  // the mount's own, not the filesystem's
  std::string type;
  std::string source;
};

// The mounts at exactly `mountpoint`, the topmost last.
absl::StatusOr<std::vector<Mount>> MountsAt(std::string_view mountpoint);

// The dcfs daemons that have not exited: each a pidfd, which becomes readable
// at the exit.
struct Daemon {
  pid_t pid;
  FileDescriptor pidfd;
};

absl::StatusOr<std::vector<Daemon>> Daemons();

absl::Status AwaitExit(const Daemon &daemon);

absl::StatusOr<bool> Runs(const Daemon &daemon);

// The one daemon that runs.
absl::StatusOr<Daemon> TheDaemon();

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_MOUNT_PROGRAMS_H_
