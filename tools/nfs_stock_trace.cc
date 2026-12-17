// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/nfs_stock_trace.h"

#include <fcntl.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/testonly/files.h"

namespace dcfs {
namespace {

// A tracefs instance of our own, so that nothing else's tracing (cost
// attribution, a developer's global buffer) shares or clears this buffer. The
// kernel's Documentation/trace/ftrace.rst ("Instances") has mkdir create an
// instance with its own buffer, events and tracing_on, and rmdir remove it,
// which also disables its events.
constexpr std::string_view kTracing = "/sys/kernel/tracing";
constexpr std::string_view kInstance =
    "/sys/kernel/tracing/instances/dcfs_nfs_stock";

// chosen: 1 MiB. ftrace.rst "buffer_size_kb" sizes each CPU's buffer, so the
// instance holds at most this many KiB per CPU and, once full, overwrites its
// oldest events (the "trace" header counts how many it lost, which verify
// reports). From the mount to the btime pair, nfs_backing_test recorded 49
// events on its one CPU, so 1 MiB leaves room for a large
// multiple of that, and the buffer stays small when a run is not a failure.
constexpr std::string_view kBufferKb = "1024";

// The client's stock events, all in fs/nfs/nfstrace.h and nfs4trace.h of the
// tested kernel (6.18): the GETATTRs and lookups that fill an inode's
// attributes, the client's own getattr and revalidation and the cache
// invalidations. No kprobe, BTF or other new tracing is involved; the events
// are the kernel's. Names are "<system>/<event>" under events/ (events.rst).
constexpr std::array<std::string_view, 14> kEvents = {
    "nfs4/nfs4_lookup_root",
    "nfs4/nfs4_getattr",
    "nfs4/nfs4_lookup",
    "nfs4/nfs4_open_file",
    "nfs4/nfs4_set_delegation",
    "nfs/nfs_fh_to_dentry",
    "nfs/nfs_lookup_exit",
    "nfs/nfs_atomic_open_exit",
    "nfs/nfs_getattr_enter",
    "nfs/nfs_getattr_exit",
    "nfs/nfs_revalidate_inode_exit",
    "nfs/nfs_refresh_inode_exit",
    "nfs/nfs_set_cache_invalid",
    "nfs/nfs_set_inode_stale",
};

absl::Status Write(std::string_view path, std::string_view text) {
  ASSIGN_OR_RETURN(auto fd, backing::BackingOpenat(DirFd::Cwd(), path,
                                                   O_WRONLY | O_TRUNC, 0600));
  // These controls return an error or the full count (Linux 6.18.58):
  // kernel/trace/trace.c:6969,9661 and kernel/trace/trace_events.c:1813.
  // vfs_write (fs/read_write.c:666) passes our one- or four-byte count
  // unchanged.
  RETURN_IF_ERROR(backing::BackingWrite(fd, text.data(), text.size()).status())
      << " to " << path << ": " << text;
  return absl::OkStatus();
}

// The guest's init mounts sysfs, not tracefs; tracefs is mounted once, at its
// canonical place, when the instances directory is not there yet.
absl::Status EnsureTracefs() {
  auto st = backing::BackingFstatat(DirFd::Cwd(),
                                    absl::StrCat(kTracing, "/instances"));
  if (st.ok()) return absl::OkStatus();
  if (!absl::IsNotFound(st.status())) return st.status();
  return backing::BackingMount("tracefs", kTracing, "tracefs", 0, nullptr);
}

absl::Status Disarm() {
  absl::Status status =
      backing::BackingUnlinkat(DirFd::Cwd(), kInstance, AT_REMOVEDIR);
  // No instance is the state disarm leaves, not an error: the test's cleanup
  // calls it after a run that never armed.
  if (absl::IsNotFound(status)) return absl::OkStatus();
  return status;
}

absl::Status Arm() {
  RETURN_IF_ERROR(EnsureTracefs());
  // A tracer left by an earlier run in the same guest would mix its events
  // into this capture.
  RETURN_IF_ERROR(Disarm());
  RETURN_IF_ERROR(backing::BackingMkdirat(DirFd::Cwd(), kInstance, 0755));
  RETURN_IF_ERROR(Write(absl::StrCat(kInstance, "/buffer_size_kb"), kBufferKb));
  for (std::string_view event : kEvents) {
    // A kernel without the event (an NFS client built without NFSv4 tracing)
    // is a failure to arm, not a capture that stays empty.
    RETURN_IF_ERROR(
        Write(absl::StrCat(kInstance, "/events/", event, "/enable"), "1"));
  }
  return Write(absl::StrCat(kInstance, "/tracing_on"), "1");
}

absl::Status Freeze() {
  return Write(absl::StrCat(kInstance, "/tracing_on"), "0");
}

absl::StatusOr<std::string> ReadTrace() {
  return ReadFileToString(absl::StrCat(kInstance, "/trace"));
}

absl::Status Dump() {
  ASSIGN_OR_RETURN(std::string trace, ReadTrace());
  absl::FPrintF(stdout,
                "== stock NFS trace, frozen at the btime queries ==\n%s== end "
                "of stock NFS trace ==\n",
                trace);
  return absl::OkStatus();
}

absl::Status Verify() {
  ASSIGN_OR_RETURN(std::string trace, ReadTrace());
  ASSIGN_OR_RETURN(std::string summary, SummarizeStockNfsTrace(trace));
  absl::FPrintF(stdout, "stock-trace: %s\n", summary);
  return absl::OkStatus();
}

absl::Status Run(std::string_view command) {
  if (command == "arm") return Arm();
  if (command == "freeze") return Freeze();
  if (command == "dump") return Dump();
  if (command == "verify") return Verify();
  if (command == "disarm") return Disarm();
  return InvalidArgumentErrorBuilder()
         << "nfs-trace: unknown command " << command
         << " (arm, freeze, dump, verify, disarm)";
}

}  // namespace

int RunNfsStockTrace(std::string_view command) {
  absl::Status status = Run(command);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "%s\n", status.ToString());
  return 1;
}

absl::StatusOr<std::string> SummarizeStockNfsTrace(std::string_view trace) {
  // The "trace" file starts with "# entries-in-buffer/entries-written: A/B
  // #P:N" (ftrace.rst, "trace"); A < B means the ring buffer overwrote B - A
  // of the oldest events.
  size_t events = 0;
  size_t getattrs = 0;
  uint64_t in_buffer = 0;
  uint64_t written = 0;
  constexpr std::string_view kCounts = "# entries-in-buffer/entries-written:";
  for (std::string_view line : absl::StrSplit(trace, '\n')) {
    if (line.starts_with(kCounts)) {
      std::string_view counts = line.substr(kCounts.size());
      counts = absl::StripLeadingAsciiWhitespace(counts);
      counts = counts.substr(0, counts.find(' '));
      std::pair<std::string_view, std::string_view> parts =
          absl::StrSplit(counts, '/');
      if (!absl::SimpleAtoi(parts.first, &in_buffer) ||
          !absl::SimpleAtoi(parts.second, &written)) {
        return InternalErrorBuilder() << "unreadable trace header: " << line;
      }
    } else if (!line.empty() && line.front() != '#') {
      ++events;
      if (absl::StrContains(line, " nfs_getattr_exit:")) ++getattrs;
    }
  }
  if (events == 0) {
    return NotFoundErrorBuilder() << "the frozen stock NFS trace is empty";
  }
  if (getattrs == 0) {
    return NotFoundErrorBuilder()
           << "the frozen stock NFS trace has no nfs_getattr_exit event, so "
              "it does not show the client's btime queries";
  }
  std::string summary =
      absl::StrCat(events, " events, ", getattrs, " nfs_getattr_exit");
  if (written > in_buffer) {
    absl::StrAppend(&summary, ", the oldest ", written - in_buffer, " of ",
                    written, " overwritten");
  }
  return summary;
}

}  // namespace dcfs

// The C command dispatcher passes counted bytes; see stress_phase.cc.
extern "C" int NfsStockTrace(const void *absl_nonnull command,
                             size_t command_size) {
  return dcfs::RunNfsStockTrace(
      std::string_view(static_cast<const char *>(command), command_size));
}
