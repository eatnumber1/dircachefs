// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Assembles the files a dcfs release publishes into one directory (the rule
// //tools/release:bundle runs it): the stripped binary, the notices, the two
// SBOMs, the link graph and SHA256SUMS over exactly those, nothing else.
#include <sys/types.h>

#include <string>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/flags/flag.h"
#include "absl/flags/parse.h"
#include "absl/flags/usage.h"
#include "absl/log/initialize.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "dcfs/version.h"
#include "tools/release/notices.h"
#include "weakens/process_runner.h"

// NOLINTBEGIN(misc-use-internal-linkage): the flag objects ABSL_FLAG defines
// are looked up by name from other translation units
// (absl::FindCommandLineFlag).
ABSL_FLAG(std::string, out_dir, "", "The directory to make.");
ABSL_FLAG(std::string, binary, "", "The stripped dcfs binary.");
ABSL_FLAG(std::string, linked_deps, "", "//dcfs:linked_deps.");
ABSL_FLAG(std::string, sbom_dir, "",
          "The directory of shipped, shipped-debs and testonly .cdx.json.");
ABSL_FLAG(std::string, man, "", "man/dcfs.8.");
ABSL_FLAG(std::string, components, "", "tools/release/components.txt.");
ABSL_FLAG(std::string, head, "", "tools/release/notices_head.md.");
ABSL_FLAG(std::string, licenses, "", "tools/licenses.json.");
ABSL_FLAG(std::vector<std::string>, texts, {},
          "NAME=PATH of each licence text file.");
// NOLINTEND(misc-use-internal-linkage)

namespace dcfs {
namespace {

absl::Status Run() {
  std::string out = absl::GetFlag(FLAGS_out_dir);
  std::string sbom_dir = absl::GetFlag(FLAGS_sbom_dir);
  ASSIGN_OR_RETURN(std::string components_text,
                   ReadFileToString(absl::GetFlag(FLAGS_components)));
  ASSIGN_OR_RETURN(std::vector<Component> components,
                   ParseComponents(components_text));
  ASSIGN_OR_RETURN(std::string linked_deps,
                   ReadFileToString(absl::GetFlag(FLAGS_linked_deps)));
  ASSIGN_OR_RETURN(std::string shipped, ReadFileToString(absl::StrCat(
                                            sbom_dir, "/shipped.cdx.json")));
  ASSIGN_OR_RETURN(
      std::string shipped_debs,
      ReadFileToString(absl::StrCat(sbom_dir, "/shipped-debs.cdx.json")));
  ASSIGN_OR_RETURN(std::string testonly, ReadFileToString(absl::StrCat(
                                             sbom_dir, "/testonly.cdx.json")));
  ASSIGN_OR_RETURN(std::string licenses_text,
                   ReadFileToString(absl::GetFlag(FLAGS_licenses)));
  ASSIGN_OR_RETURN(std::string head,
                   ReadFileToString(absl::GetFlag(FLAGS_head)));

  ASSIGN_OR_RETURN(Sboms sboms, ReadSboms(shipped, testonly));
  std::vector<std::string> problems =
      CheckInputs(components, linked_deps, licenses_text, sboms);
  if (!problems.empty()) {
    return absl::FailedPreconditionError(
        absl::StrCat("the notices do not match the link graph:\n",
                     absl::StrJoin(problems, "\n")));
  }
  NoticesInput input{.components = components,
                     .versions = std::move(sboms.versions),
                     .head = head,
                     .dcfs_version = kVersion};
  ASSIGN_OR_RETURN(input.repo_licences, RepoLicences(licenses_text));
  for (const std::string &text : absl::GetFlag(FLAGS_texts)) {
    std::pair<std::string, std::string> split = absl::StrSplit(text, '=');
    ASSIGN_OR_RETURN(std::string content, ReadFileToString(split.second));
    input.texts.emplace(split.first, std::move(content));
  }
  ASSIGN_OR_RETURN(std::string notices, MakeNotices(input));

  // The published files and their bytes, in the order SHA256SUMS lists them.
  absl::btree_map<std::string, std::string> files;
  ASSIGN_OR_RETURN(files["dcfs"],
                   ReadFileToString(absl::GetFlag(FLAGS_binary)));
  files["THIRD_PARTY_NOTICES.md"] = std::move(notices);
  files[absl::StrCat("dcfs-", kVersion, ".shipped.cdx.json")] = shipped;
  files[absl::StrCat("dcfs-", kVersion, ".shipped-debs.cdx.json")] =
      shipped_debs;
  files["linked_deps.txt"] = linked_deps;
  ASSIGN_OR_RETURN(files["dcfs.8"], ReadFileToString(absl::GetFlag(FLAGS_man)));
  std::vector<std::string> sha256sum = {"sha256sum", "--"};
  for (const auto &[name, bytes] : files) {
    RETURN_IF_ERROR(WriteStringToFile(absl::StrCat(out, "/", name), bytes));
    sha256sum.push_back(name);
  }
  ASSIGN_OR_RETURN(std::string program,
                   ResolveProgram(sha256sum.front(), "/usr/bin:/bin"));
  ASSIGN_OR_RETURN(
      ProgramRun sums,
      RunProgram(program, sha256sum, Capture::kStdout, {.directory = out}));
  if (sums.wait_status != 0) {
    return InternalErrorBuilder() << "sha256sum failed";
  }
  RETURN_IF_ERROR(
      WriteStringToFile(absl::StrCat(out, "/SHA256SUMS"), sums.output));
  // chosen: rwxr-xr-x for the binary, as a release's file.
  constexpr mode_t kExecutable = 0755;
  RETURN_IF_ERROR(syscalls::chmod(absl::StrCat(out, "/dcfs"), kExecutable));
  return absl::OkStatus();
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  absl::SetProgramUsageMessage("bundle_main: assemble the release bundle");
  absl::ParseCommandLine(argc, argv);
  absl::InitializeLog();
  absl::Status status = dcfs::Run();
  if (!status.ok()) {
    LOG(ERROR) << status;
    return 1;
  }
  return 0;
}
