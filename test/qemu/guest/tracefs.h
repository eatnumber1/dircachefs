// SPDX-License-Identifier: MIT
// Tracefs helpers for guest tests
// (docs/plan/notes/kernel-tracing-2026-10-31.md, S1.1): ensure tracefs is
// mounted, write control files, and create/remove tracefs instances.
#ifndef TEST_QEMU_GUEST_TRACEFS_H_
#define TEST_QEMU_GUEST_TRACEFS_H_

#include <sys/types.h>

#include <string>
#include <string_view>

#include "absl/status/status.h"

namespace dcfs::testonly {

inline constexpr std::string_view kTracing = "/sys/kernel/tracing";
// Guest tests share this default instance. A guest is isolated, so the name
// need not name the test.
inline constexpr std::string_view kDefaultInstance = "dcfs_flight";
inline constexpr mode_t kDirMode = 0755;
inline constexpr mode_t kFileMode = 0600;

// One instance's directory, /sys/kernel/tracing/instances/<instance>. The
// flight reader (docs/plan/notes/kernel-tracing-2026-10-31.md, S1.2b;
// test/qemu/guest/flight_reader.h) takes one, so the instance a test set up
// is the one it drains.
class Tracefs {
 public:
  explicit Tracefs(std::string_view instance = kDefaultInstance);

  // The instance name the directory is for.
  std::string_view instance() const { return instance_; }

  // Returns the full path to `name` inside the instance directory.
  std::string Path(std::string_view name) const;

 private:
  std::string instance_;
};

// Mounts tracefs under /sys/kernel/tracing if it is not already mounted.
absl::Status EnsureTracefs();

// Writes `text` to `path` with O_WRONLY | O_TRUNC and kFileMode.
absl::Status Write(std::string_view path, std::string_view text);

// Returns the full path to `name` inside the default instance directory
// (/sys/kernel/tracing/instances/dcfs_flight/<name>).
std::string Path(std::string_view name);

// Returns the full path to `name` inside the given instance directory
// (/sys/kernel/tracing/instances/<instance>/<name>).
std::string Path(std::string_view instance, std::string_view name);

// Removes the tracefs instance and disables its events
// (Documentation/trace/ftrace.rst, "Instances", Linux v6.18.59).
void RemoveInstance(std::string_view instance = kDefaultInstance);

// Ensures tracefs is mounted, cleans up any existing instance, and creates a
// fresh instance directory.
absl::Status NewInstance(std::string_view instance = kDefaultInstance);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_GUEST_TRACEFS_H_
