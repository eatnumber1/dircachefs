// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tracefs helpers for guest tests
// (docs/plan/notes/kernel-tracing-2026-10-31.md, S1.1): ensure tracefs is
// mounted, write control files, and create/remove tracefs instances.
#ifndef TEST_QEMU_GUEST_TRACEFS_H_
#define TEST_QEMU_GUEST_TRACEFS_H_

#include <sys/types.h>

#include <initializer_list>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

inline constexpr std::string_view kTracing = "/sys/kernel/tracing";
// Guest tests share this default instance. A guest is isolated, so the name
// need not name the test.
inline constexpr std::string_view kDefaultInstance = "dcfs_flight";
inline constexpr mode_t kDirMode = 0755;
inline constexpr mode_t kFileMode = 0600;

// One instance's directory, /sys/kernel/tracing/instances/<instance>. The
// flight reader (docs/plan/notes/kernel-tracing-2026-10-31.md, S1.2;
// test/qemu/guest/flight_reader.h) takes one, so the instance a test set up
// is the one it drains.
class Tracefs {
 public:
  explicit Tracefs(std::string_view instance = kDefaultInstance);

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
std::string TracefsPath(std::string_view name);

// Returns the full path to `name` inside the given instance directory
// (/sys/kernel/tracing/instances/<instance>/<name>).
std::string TracefsPath(std::string_view instance, std::string_view name);

// Removes the tracefs instance and disables its events
// (Documentation/trace/ftrace.rst, "Instances", Linux v6.18.59).
void RemoveInstance(std::string_view instance = kDefaultInstance);

// Ensures tracefs is mounted, cleans up any existing instance, and creates a
// fresh instance directory.
absl::Status NewInstance(std::string_view instance = kDefaultInstance);

// The lines of an instance's trace_pipe, each given once. read(2) blocks until
// the ring buffer has an event (Documentation/trace/ftrace.rst, "trace_pipe").
// An open one keeps the instance: Close before RemoveInstance.
class TraceLines {
 public:
  absl::Status Open(std::string_view instance = kDefaultInstance);
  void Close() { pipe_ = FileDescriptor(); }

  // The next line that has all of `parts`; those before it are skipped.
  absl::StatusOr<std::string> NextWith(
      std::initializer_list<std::string_view> parts);

 private:
  FileDescriptor pipe_;
  std::string pending_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_TRACEFS_H_
