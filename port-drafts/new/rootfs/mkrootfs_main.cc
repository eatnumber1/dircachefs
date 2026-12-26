// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes an image of a test guest (mkrootfs.h), or with --base one from another:
//
//   mkrootfs --flat TAR --out IMAGE --size SIZE --mke2fs PROGRAM
//       --mke2fs-conf FILE --debugfs PROGRAM --source-date-epoch SECONDS
//       [--tree DESTINATION=PREFIX PATH...]...
//   mkrootfs --flat TAR --out QCOW2 --base QCOW2 --qemu-img PROGRAM
//       --debugfs PROGRAM --source-date-epoch SECONDS
//       [--passwd-line LINE]... [--group-line LINE]...
//       [--tree DESTINATION=PREFIX PATH...]...
//
// SIZE is in bytes, or in the unit K, M or G after it. --tree lays each PATH at
// DESTINATION without PREFIX, or by its last component if PREFIX is empty.
#include <sys/types.h>

#include <cstddef>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "third_party/debian/mkrootfs.h"

namespace {

using dcfs::InvalidArgumentErrorBuilder;

struct Options {
  // The options that have one value, by name.
  absl::flat_hash_map<std::string, std::string> values;
  std::vector<std::string> passwd_lines;
  std::vector<std::string> group_lines;
  std::vector<dcfs::HostFiles> trees;
};

absl::StatusOr<dcfs::HostFiles> ParseTree(std::span<const std::string> words) {
  size_t equals =
      words.empty() ? std::string::npos : words.front().find('=');
  if (equals == std::string::npos || words.size() == 1) {
    return InvalidArgumentErrorBuilder()
           << "--tree needs DESTINATION=PREFIX and a PATH";
  }
  std::span<const std::string> paths = words.subspan(1);
  return dcfs::HostFiles{.destination = words.front().substr(0, equals),
                         .prefix = words.front().substr(equals + 1),
                         .paths = {paths.begin(), paths.end()}};
}

absl::StatusOr<Options> ParseOptions(std::span<const std::string> args) {
  const absl::flat_hash_set<std::string_view> single = {
      "--flat",        "--out",     "--size",
      "--mke2fs",      "--debugfs", "--mke2fs-conf",
      "--base",        "--qemu-img", "--source-date-epoch"};
  Options options;
  while (!args.empty()) {
    const std::string &name = args.front();
    args = args.subspan(1);
    if (name == "--tree") {
      size_t end = 0;
      while (end < args.size() && !args[end].starts_with("--")) ++end;
      ASSIGN_OR_RETURN(dcfs::HostFiles tree, ParseTree(args.first(end)));
      options.trees.push_back(std::move(tree));
      args = args.subspan(end);
      continue;
    }
    if (args.empty()) {
      return InvalidArgumentErrorBuilder() << name << " needs a value";
    }
    if (name == "--passwd-line") {
      options.passwd_lines.push_back(args.front());
    } else if (name == "--group-line") {
      options.group_lines.push_back(args.front());
    } else if (!single.contains(name)) {
      return InvalidArgumentErrorBuilder() << "no such option: " << name;
    } else if (!options.values.try_emplace(name, args.front()).second) {
      return InvalidArgumentErrorBuilder() << name << " is given twice";
    }
    args = args.subspan(1);
  }
  return options;
}

absl::StatusOr<std::string> Value(const Options &options,
                                  std::string_view name) {
  auto found = options.values.find(name);
  if (found == options.values.end()) {
    return InvalidArgumentErrorBuilder() << name << " is needed";
  }
  return found->second;
}

absl::Status Run(std::span<const std::string> args) {
  ASSIGN_OR_RETURN(Options options, ParseOptions(args));
  dcfs::ImageContents contents;
  contents.files = options.trees;
  ASSIGN_OR_RETURN(contents.tar, Value(options, "--flat"));
  ASSIGN_OR_RETURN(std::string out, Value(options, "--out"));
  ASSIGN_OR_RETURN(std::string debugfs, Value(options, "--debugfs"));
  ASSIGN_OR_RETURN(std::string epoch, Value(options, "--source-date-epoch"));
  if (!absl::SimpleAtoi(epoch, &contents.epoch)) {
    return InvalidArgumentErrorBuilder()
           << "--source-date-epoch: not a number: " << epoch;
  }
  if (options.values.contains("--base")) {
    dcfs::DerivedImage image = {.base = options.values["--base"],
                                .out = out,
                                .qemu_img = "",
                                .debugfs = debugfs,
                                .passwd_lines = options.passwd_lines,
                                .group_lines = options.group_lines};
    ASSIGN_OR_RETURN(image.qemu_img, Value(options, "--qemu-img"));
    return dcfs::DeriveImage(contents, image);
  }
  dcfs::NewImage image = {.out = out,
                          .size = 0,
                          .mke2fs = "",
                          .mke2fs_conf = "",
                          .debugfs = debugfs};
  ASSIGN_OR_RETURN(std::string size, Value(options, "--size"));
  ASSIGN_OR_RETURN(image.size, dcfs::ParseSize(size));
  ASSIGN_OR_RETURN(image.mke2fs, Value(options, "--mke2fs"));
  ASSIGN_OR_RETURN(image.mke2fs_conf, Value(options, "--mke2fs-conf"));
  return dcfs::MakeImage(contents, image);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (dcfs/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin() + 1, argv_span.end());
  if (absl::Status status = Run(args); !status.ok()) {
    absl::FPrintF(stderr, "mkrootfs: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
