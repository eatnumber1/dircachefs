// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Writes the SBOMs of the tree's pins. `sbom generate` writes them for a
// release; `sbom osv`, the first step of the CI job `osv`, also checks the
// pinned tags over the network and writes what the scanner reads. Run without
// flags, each names the ones it takes.
#include <bits/time.h>

#include <cstddef>
#include <ctime>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/civil_time.h"
#include "absl/time/time.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "tools/sbom/osv_inputs.h"
#include "tools/sbom/pins.h"
#include "tools/sbom/sbom.h"
#include "weakens/process_runner.h"

namespace {

using Flags = absl::flat_hash_map<std::string, std::string>;

// `args` as --NAME=VALUE, each of `names` once and nothing else.
absl::StatusOr<Flags> ParseFlags(std::span<const std::string_view> args,
                                 std::span<const std::string_view> names) {
  Flags flags;
  for (std::string_view arg : args) {
    std::pair<std::string_view, std::string_view> split =
        absl::StrSplit(arg, absl::MaxSplits('=', 1));
    std::string_view name = split.first;
    if (!absl::ConsumePrefix(&name, "--") || split.second.empty() ||
        !flags.try_emplace(name, split.second).second) {
      return dcfs::InvalidArgumentErrorBuilder() << "not understood: " << arg;
    }
  }
  for (std::string_view name : names) {
    if (!flags.contains(name)) {
      return dcfs::InvalidArgumentErrorBuilder()
             << "--" << name << " is needed";
    }
  }
  if (flags.size() != names.size()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "the flags are --" << absl::StrJoin(names, ", --");
  }
  return flags;
}

absl::Status WriteSbom(const dcfs::Sbom &sbom, std::string_view path) {
  ASSIGN_OR_RETURN(std::string text, dcfs::FormatSbom(sbom));
  RETURN_IF_ERROR(dcfs::WriteStringToFile(path, text));
  absl::PrintF("SBOM %s: %d entries\n", path, sbom.components.size());
  return absl::OkStatus();
}

absl::Status WriteSboms(const dcfs::SbomPair &sboms, std::string_view out) {
  dcfs::Sbom debs{.name = "dcfs-shipped-debs", .components = {}};
  for (const dcfs::SbomComponent &component : sboms.shipped.components) {
    if (component.IsDebian()) debs.components.push_back(component);
  }
  RETURN_IF_ERROR(
      WriteSbom(sboms.shipped, absl::StrCat(out, "/shipped.cdx.json")));
  RETURN_IF_ERROR(
      WriteSbom(sboms.testonly, absl::StrCat(out, "/testonly.cdx.json")));
  return WriteSbom(debs, absl::StrCat(out, "/shipped-debs.cdx.json"));
}

absl::Status Generate(std::span<const std::string_view> args) {
  constexpr std::string_view kFlags[] = {
      "module",         "lock", "graph",   "debs-lock",      "debian-sources",
      "bazel-launcher", "pins", "out-dir", "toolchain-files"};
  ASSIGN_OR_RETURN(Flags flags, ParseFlags(args, kFlags));
  dcfs::PinFiles files;
  ASSIGN_OR_RETURN(files.module, dcfs::ReadFileToString(flags["module"]));
  ASSIGN_OR_RETURN(files.lock, dcfs::ReadFileToString(flags["lock"]));
  ASSIGN_OR_RETURN(files.debs, dcfs::ReadFileToString(flags["debs-lock"]));
  ASSIGN_OR_RETURN(files.sources,
                   dcfs::ReadFileToString(flags["debian-sources"]));
  ASSIGN_OR_RETURN(files.bazel_launcher,
                   dcfs::ReadFileToString(flags["bazel-launcher"]));
  ASSIGN_OR_RETURN(files.toolchain,
                   dcfs::ReadFileToString(flags["toolchain-files"]));
  ASSIGN_OR_RETURN(std::string graph, dcfs::ReadFileToString(flags["graph"]));
  ASSIGN_OR_RETURN(std::string json, dcfs::ReadFileToString(flags["pins"]));
  ASSIGN_OR_RETURN(dcfs::Pins pins, dcfs::ParsePins(json));
  ASSIGN_OR_RETURN(dcfs::SbomPair sboms, dcfs::MakeSboms(files, pins, graph));
  return WriteSboms(sboms, flags["out-dir"]);
}

// Fails with `problems`, found in `file`, if there are any.
absl::Status NoProblems(std::string_view file,
                        const std::vector<std::string> &problems) {
  if (problems.empty()) return absl::OkStatus();
  return dcfs::FailedPreconditionErrorBuilder()
         << file << ":\n"
         << absl::StrJoin(problems, "\n");
}

absl::StatusOr<dcfs::PinFiles> ReadCheckout(std::string_view root) {
  dcfs::PinFiles files;
  auto read = [&](std::string_view path) {
    return dcfs::ReadFileToString(absl::StrCat(root, "/", path));
  };
  ASSIGN_OR_RETURN(files.module, read("MODULE.bazel"));
  ASSIGN_OR_RETURN(files.lock, read("MODULE.bazel.lock"));
  ASSIGN_OR_RETURN(files.sources, read("tools/sbom/debian_sources.tsv"));
  ASSIGN_OR_RETURN(files.bazel_launcher, read("tools/bazel"));
  ASSIGN_OR_RETURN(files.toolchain, read("tools/sbom/toolchain_files.txt"));
  // The sets that //third_party/debian:sbom_debs joins for sbom_test.
  std::vector<std::string> locks;
  for (std::string_view name :
       {"debs", "trixie_host", "trixie_guest", "trixie_python",
        "trixie_xfstests", "trixie_xfstests_build"}) {
    ASSIGN_OR_RETURN(std::string lock,
                     read(absl::StrCat("third_party/debian/", name, ".lock")));
    locks.push_back(std::move(lock));
  }
  files.debs = dcfs::JoinLocks(locks);
  return files;
}

absl::Status Osv(std::span<const std::string_view> args) {
  constexpr std::string_view kFlags[] = {"root", "out-dir"};
  ASSIGN_OR_RETURN(Flags flags, ParseFlags(args, kFlags));
  const std::string &root = flags["root"];
  const std::string &out = flags["out-dir"];
  ASSIGN_OR_RETURN(std::string config, dcfs::ReadFileToString(absl::StrCat(
                                           root, "/osv-scanner.toml")));
  ASSIGN_OR_RETURN(struct timespec now,
                   dcfs::syscalls::clock_gettime(CLOCK_REALTIME));
  absl::CivilDay today =
      absl::ToCivilDay(absl::TimeFromTimespec(now), absl::UTCTimeZone());
  ASSIGN_OR_RETURN(std::vector<std::string> ignores,
                   dcfs::IgnoreProblems(config, today));
  RETURN_IF_ERROR(NoProblems("osv-scanner.toml", ignores));

  ASSIGN_OR_RETURN(std::string json, dcfs::ReadFileToString(absl::StrCat(
                                         root, "/tools/sbom/pins.json")));
  ASSIGN_OR_RETURN(dcfs::Pins pins, dcfs::ParsePins(json));
  absl::flat_hash_map<std::string, std::string> environment;
  ASSIGN_OR_RETURN(environment, dcfs::ReadEnvironment());
  dcfs::ProcessRunner runner(environment["PATH"]);
  for (const auto *pinned : {&pins.shipped, &pins.toolchain_runtime}) {
    ASSIGN_OR_RETURN(std::vector<std::string> moved,
                     dcfs::TagProblems(runner, *pinned));
    RETURN_IF_ERROR(NoProblems("tools/sbom/pins.json", moved));
  }

  ASSIGN_OR_RETURN(dcfs::PinFiles files, ReadCheckout(root));
  ASSIGN_OR_RETURN(dcfs::SbomPair sboms,
                   dcfs::MakeSboms(files, pins, std::nullopt));
  ASSIGN_OR_RETURN(std::string seeded_json, dcfs::ReadFileToString(absl::StrCat(
                                                root,
                                                "/tools/sbom/testdata/"
                                                "seeded_vulnerable.cdx.json")));
  ASSIGN_OR_RETURN(dcfs::Sbom seeded, dcfs::ParseSbom(seeded_json));
  RETURN_IF_ERROR(dcfs::MakeDirectory(out));
  RETURN_IF_ERROR(WriteSboms(sboms, out));
  RETURN_IF_ERROR(
      dcfs::WriteGitRoots(sboms.shipped, absl::StrCat(out, "/shipped-git"))
          .status());
  return dcfs::WriteGitRoots(seeded, absl::StrCat(out, "/seeded-git")).status();
}

absl::Status Run(std::span<const std::string_view> args) {
  if (!args.empty()) {
    if (args.front() == "generate") return Generate(args.subspan(1));
    if (args.front() == "osv") return Osv(args.subspan(1));
  }
  return dcfs::InvalidArgumentErrorBuilder()
         << "usage: sbom generate|osv --NAME=VALUE...";
}

}  // namespace
// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin() + 1, argv_span.end());
  absl::Status status = Run(args);
  if (!status.ok()) {
    absl::FPrintF(stderr, "sbom: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
