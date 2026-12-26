// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the Kconfig fragment of a kernel that provides some needs
// (third_party/linux/need_fragment.h), or checks a built .config against it:
//
//   need_fragment --table=need_kernel_config.txt [--runner=runner.config]
//       [--provides=need,need...] [--provides_file=uml_provides.txt]
//       [--gone=gone.txt] [--check=.config]
//
// The fragment goes to standard output; with --check each option the config
// lacks is a line of standard error and the status 1. 2: bad usage or input.
#include <fcntl.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "third_party/linux/need_fragment.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units.
ABSL_FLAG(std::string, table, "", "need_kernel_config.txt (required).");
ABSL_FLAG(std::string, runner, "", "The runner's fragment (CONFIG_X=y lines).");
ABSL_FLAG(std::string, provides, "",
          "The needs the kernel provides, with ','.");
ABSL_FLAG(std::string, provides_file, "",
          "A file of `need | why` rows whose needs the kernel provides.");
ABSL_FLAG(std::string, gone, "",
          "A file of `CONFIG_X | why` rows: options the kernel's Kconfig no "
          "longer has, left out of the fragment and the check.");
ABSL_FLAG(std::string, check, "", "A .config to check, instead of writing.");
// NOLINTEND(misc-use-internal-linkage)

namespace {

// A flag's file, or "" when the flag is empty.
absl::StatusOr<std::string> ReadFlagFile(std::string_view path) {
  if (path.empty()) return std::string();
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  return dcfs::ReadAll(fd);
}

// A usage error, or an input that could not be read: no verdict.
constexpr int kNoVerdict = 2;

absl::StatusOr<int> Run() {
  if (absl::GetFlag(FLAGS_table).empty()) {
    return absl::InvalidArgumentError("--table is required");
  }
  ASSIGN_OR_RETURN(std::string table_text,
                   ReadFlagFile(absl::GetFlag(FLAGS_table)));
  ASSIGN_OR_RETURN(dcfs::NeedFragmentTable table,
                   dcfs::ParseNeedFragmentTable(table_text));
  ASSIGN_OR_RETURN(std::string runner_text,
                   ReadFlagFile(absl::GetFlag(FLAGS_runner)));
  ASSIGN_OR_RETURN(std::vector<dcfs::NeedFragmentSetting> runner,
                   dcfs::ParseNeedRunner(runner_text));
  ASSIGN_OR_RETURN(std::string list_text,
                   ReadFlagFile(absl::GetFlag(FLAGS_provides_file)));
  ASSIGN_OR_RETURN(std::vector<std::string> provides,
                   dcfs::ParseNeedList(list_text));
  for (std::string_view need :
       absl::StrSplit(absl::GetFlag(FLAGS_provides), ',', absl::SkipEmpty())) {
    provides.emplace_back(need);
  }
  ASSIGN_OR_RETURN(std::string gone_text,
                   ReadFlagFile(absl::GetFlag(FLAGS_gone)));
  ASSIGN_OR_RETURN(std::vector<std::string> gone,
                   dcfs::ParseNeedList(gone_text));
  ASSIGN_OR_RETURN(std::vector<dcfs::NeedFragmentSetting> settings,
                   dcfs::NeedFragmentExpected(table, provides, runner, gone));
  if (absl::GetFlag(FLAGS_check).empty()) {
    absl::FPrintF(stdout, "%s", dcfs::NeedFragment(settings));
    return 0;
  }
  ASSIGN_OR_RETURN(std::string config,
                   ReadFlagFile(absl::GetFlag(FLAGS_check)));
  std::vector<std::string> findings = dcfs::CheckNeedFragment(settings, config);
  for (const std::string &finding : findings) {
    absl::FPrintF(stderr, "%s\n", finding);
  }
  return findings.empty() ? 0 : 1;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  if (absl::ParseCommandLine(argc, argv).size() > 1) {
    absl::FPrintF(stderr, "need_fragment: no positional arguments\n");
    return kNoVerdict;
  }
  absl::StatusOr<int> status = Run();
  if (!status.ok()) {
    absl::FPrintF(stderr, "need_fragment: %s\n", status.status().ToString());
    return kNoVerdict;
  }
  return *status;
}
