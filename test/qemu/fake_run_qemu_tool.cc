// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The stand-in for every program scripts/run-qemu.sh starts by a path it is
// given, chosen by the name it is linked under in <dir>/bin
// (run_qemu_calls.h). Each call is a line of <dir>/calls: the name and the
// arguments, tab-separated, and for mke2fs its MKE2FS_CONFIG before them.
//   qemu      keeps the initramfs it is given as <dir>/initrd.seen and prints
//             <dir>/console, the guest's serial output;
//   qemu-img  makes the file its last argument names;
//   mkfs-xfs  uses as much CPU as <dir>/mkfs-cpu-ms says, if it exists.
// The others do nothing and succeed.
#include <cstddef>
#include <cstdio>
#include <ctime>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs {
namespace {

constexpr int kMillisecondsPerSecond = 1000;

// The calls come one after another: run-qemu.sh waits for each.
absl::Status AppendLine(const std::string &path, std::string_view line) {
  ASSIGN_OR_RETURN(std::string before, ReadFileToString(path));
  return WriteStringToFile(path, absl::StrCat(before, line, "\n"));
}

absl::Status Boot(const std::string &dir, std::span<const std::string> args) {
  if (!args.empty() && args[0] == "--version") {
    absl::PrintF("fake qemu 0\n");
    return absl::OkStatus();
  }
  for (size_t i = 0; i + 1 < args.size(); ++i) {
    if (args[i] != "-initrd") continue;
    ASSIGN_OR_RETURN(std::string initrd, ReadFileToString(args[i + 1]));
    RETURN_IF_ERROR(
        WriteStringToFile(absl::StrCat(dir, "/initrd.seen"), initrd));
  }
  ASSIGN_OR_RETURN(std::string console,
                   ReadFileToString(absl::StrCat(dir, "/console")));
  absl::PrintF("%s", console);
  return absl::OkStatus();
}

absl::Status UseCpu(const std::string &dir) {
  std::string path = absl::StrCat(dir, "/mkfs-cpu-ms");
  if (!FileSize(path).ok()) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::string text, ReadFileToString(path));
  int milliseconds = 0;
  if (!absl::SimpleAtoi(text, &milliseconds)) {
    return InvalidArgumentErrorBuilder() << "no milliseconds: " << text;
  }
  std::clock_t end =
      std::clock_t{milliseconds} * CLOCKS_PER_SEC / kMillisecondsPerSecond;
  while (std::clock() < end) {
  }
  return WriteStringToFile(absl::StrCat(dir, "/mkfs-cpu-used"), text);
}

absl::Status Run(std::span<const std::string> argv) {
  std::string_view path = argv[0];
  std::string_view name = path.substr(path.rfind('/') + 1);
  std::string dir =
      absl::StrCat(path.substr(0, path.size() - name.size()), "..");
  std::span<const std::string> args = argv.subspan(1);
  std::vector<std::string> call = {std::string(name)};
  if (name == "mke2fs") {
    ASSIGN_OR_RETURN(std::string config,
                     EnvironmentValueOfThisProcess("MKE2FS_CONFIG"));
    call.push_back(absl::StrCat("MKE2FS_CONFIG=", config));
  }
  call.insert(call.end(), args.begin(), args.end());
  RETURN_IF_ERROR(
      AppendLine(absl::StrCat(dir, "/calls"), absl::StrJoin(call, "\t")));
  if (name == "qemu") return Boot(dir, args);
  if (name == "qemu-img") return WriteStringToFile(args.back(), "");
  if (name == "mkfs-xfs") return UseCpu(dir);
  return absl::OkStatus();
}

}  // namespace
}  // namespace dcfs

int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin(), argv_span.end());
  absl::Status status = dcfs::Run(args);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "fake %s: %s\n", args[0], status.ToString());
  return 1;
}
