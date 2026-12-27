// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints one section of the pinned Google style guides as Markdown:
//
//   bazel run //tools:google_section -- cpp#Header_Files
//
// The argument is the `source` of a stub in docs/rules/google
// (tools/pinned_guides.h). The BUILD file puts the pinned pandoc, which
// converts the C++ guide, and the guides' files before it. The exit code is 1
// if there is no such section, and 2 if the tool could not do its work.
#include <cstddef>
#include <cstdio>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "tools/pinned_guides.h"
#include "tools/rule_tree.h"

namespace {

constexpr int kNoSection = 1;
constexpr int kNoVerdict = 2;

absl::StatusOr<std::string> ToMarkdown(const std::string &pandoc,
                                       std::string_view html) {
  ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                   dcfs::RunProgram(pandoc,
                                    std::vector<std::string>{
                                        pandoc, "--from=html",
                                        "--to=gfm-raw_html", "--wrap=none"},
                                    dcfs::Capture::kStdout, {.input = html}));
  if (run.wait_status != 0) {
    return dcfs::InternalErrorBuilder()
           << pandoc << " ended with wait status " << run.wait_status;
  }
  return std::move(run.output);
}

absl::StatusOr<int> Run(const std::vector<std::string> &args) {
  constexpr size_t kFewestArguments = 3;
  if (args.size() < kFewestArguments) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: tools/bazel run //tools:google_section -- "
              "<guide>#<anchor>";
  }
  const std::string &source = args.back();
  std::pair<std::string_view, std::string_view> address =
      absl::StrSplit(source, absl::MaxSplits('#', 1));
  const dcfs::PinnedGuide *absl_nullable guide =
      dcfs::FindPinnedGuide(address.first);
  if (guide == nullptr || address.second.empty()) {
    absl::FPrintF(stderr,
                  "google_section: %s is not <guide>#<anchor>; the guides are "
                  "cpp, python and shell\n",
                  source);
    return kNoSection;
  }

  std::string text;
  for (const std::string &path : args) {
    if (!path.ends_with(guide->file)) continue;
    ASSIGN_OR_RETURN(text, dcfs::ReadTextFile(path));
  }
  std::optional<std::string> section =
      dcfs::GuideSectionText(*guide, text, address.second);
  if (!section.has_value()) {
    absl::FPrintF(
        stderr,
        "google_section: %s is not a section of the pinned copy; the sections "
        "of %s: %s\n",
        source, guide->key,
        absl::StrJoin(
            dcfs::GuideSections(*guide, text), ", ",
            [](std::string *absl_nonnull out, const dcfs::GuideSection &one) {
              out->append(one.anchor);
            }));
    return kNoSection;
  }
  if (guide->html) {
    ASSIGN_OR_RETURN(section, ToMarkdown(args.front(), *section));
  }
  absl::PrintF("%s", *section);
  return 0;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> arguments =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  absl::StatusOr<int> exit_code = Run({arguments.begin() + 1, arguments.end()});
  if (!exit_code.ok()) {
    absl::FPrintF(stderr, "google_section: %s\n",
                  exit_code.status().ToString());
    return kNoVerdict;
  }
  return *exit_code;
}
