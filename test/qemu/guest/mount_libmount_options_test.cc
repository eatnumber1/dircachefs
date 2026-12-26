// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What util-linux's mount(8) hands a mount helper for the generic flags, in
// the systemd guest (its Debian mount(8) is a real machine's). The helper
// applies nosuid, nodev and noexec in the stricter direction only and refuses
// a typed suid, dev or exec the backing mount lacks (russ, 2026-12-21: "the
// mount helper may apply mount's generic flags to make our mount stricter,
// yes."), so it must tell typed flags from those libmount adds. The binary
// is its own recording helper: /sbin/mount.dcfsprobe is a symlink to it, run
// by libmount for `mount -t dcfsprobe`, which mounts nothing.
#include <sys/types.h>

#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"

namespace dcfs {
namespace {

constexpr std::string_view kSelf = "/usr/local/bin/mount_libmount_options";
constexpr std::string_view kHelper = "/sbin/mount.dcfsprobe";
constexpr std::string_view kHelperName = "mount.dcfsprobe";
constexpr std::string_view kLog = "/tmp/dcfsprobe.log";
constexpr std::string_view kSource = "/tmp/probe_src";
constexpr std::string_view kTarget = "/tmp/probe_dst";
constexpr mode_t kDirMode = 0755;

struct Case {
  std::string_view line;  // what mount -o is given
  std::string_view want;  // what the helper gets after -o
};

// defaults is dropped and rw added; a later flag wins an earlier one; user,
// users, owner and group add the stricter flags they imply unless the line
// names them; suid, dev and exec reach the helper only when the line has them.
constexpr Case kCases[] = {
    {.line = "defaults", .want = "rw"},
    {.line = "suid", .want = "rw,suid"},
    {.line = "user", .want = "rw,user,noexec,nosuid,nodev"},
    {.line = "user,suid", .want = "rw,user,noexec,nodev,suid"},
    {.line = "users", .want = "rw,users,noexec,nosuid,nodev"},
    {.line = "owner", .want = "rw,nosuid,nodev"},
    {.line = "group", .want = "rw,nosuid,nodev"},
    {.line = "suid,nosuid", .want = "rw,nosuid"},
    {.line = "nosuid,suid", .want = "rw,suid"},
    {.line = "defaults,suid,dev,exec", .want = "rw,suid,dev,exec"},
    // A quoted label: libmount keeps the quotes and the comma of an option it
    // does not know whole; an SELinux option it knows (context=) it takes for
    // itself, so that the helper never sees it (as measured on guests with
    // SELinux off); and a quote that opens a value and never closes it
    // gives up, with the rest of the line: the helper runs with what came
    // before and mount(8) says nothing.
    {.line = R"(dcfs.context="a:b:c:s0:c1,c2")",
     .want = R"(rw,dcfs.context="a:b:c:s0:c1,c2")"},
    {.line = R"(dcfs.context="a:b:c:s0:c1,c2",dcfs.ro)",
     .want = R"(rw,dcfs.context="a:b:c:s0:c1,c2",dcfs.ro)"},
    {.line = R"(context="a:b:c:s0:c1,c2")", .want = "rw"},
    {.line = R"(dcfs.ro,dcfs.context="a,dcfs.foreground)",
     .want = "rw,dcfs.ro"},
};

// What a check says: one line, read by run-qemu.sh.
class Report {
 public:
  void Check(std::string_view name, const absl::Status &status) {
    if (status.ok()) {
      absl::PrintF("TEST %s PASS\n", name);
    } else {
      absl::PrintF("TEST %s FAIL (%s)\n", name, status.ToString());
      failed_ = true;
    }
    if (std::fflush(stdout) != 0) failed_ = true;
  }
  bool failed() const { return failed_; }

 private:
  bool failed_ = false;
};

// Runs mount(8) on `line` and compares the helper's arguments with `want`.
absl::Status Probe(const Case &probe) {
  RETURN_IF_ERROR(WriteStringToFile(kLog, ""));
  RETURN_IF_ERROR(RunCommand({"/usr/bin/mount", "-t", "dcfsprobe", "-o",
                              std::string(probe.line), std::string(kSource),
                              std::string(kTarget)}));
  ASSIGN_OR_RETURN(std::string got, ReadFileToString(kLog));
  std::string want =
      absl::StrCat(kSource, " ", kTarget, " -o ", probe.want, "\n");
  if (got != want) {
    return absl::FailedPreconditionError(
        absl::StrCat("the helper got '", got, "', not '", want, "'"));
  }
  return absl::OkStatus();
}

absl::Status Setup() {
  for (std::string_view dir : {kSource, kTarget}) {
    RETURN_IF_ERROR(syscalls::mkdir(dir, kDirMode));
  }
  return syscalls::symlink(kSelf, kHelper);
}

int Main() {
  Report report;
  report.Check("probe-helper-installed", Setup());
  for (const Case &probe : kCases) {
    report.Check(absl::StrCat("libmount-flags-", probe.line), Probe(probe));
  }
  return report.failed() ? 1 : 0;
}

// Run as mount.dcfsprobe: records the arguments after argv[0].
int AsHelper(const std::vector<std::string> &args) {
  std::vector<std::string> given(args.begin() + 1, args.end());
  absl::Status written =
      WriteStringToFile(kLog, absl::StrCat(absl::StrJoin(given, " "), "\n"));
  return written.ok() ? 0 : 1;
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin(), argv_span.end());
  std::string_view name = args[0];
  if (name.substr(name.rfind('/') + 1) == dcfs::kHelperName) {
    return dcfs::AsHelper(args);
  }
  return dcfs::Main();
}
