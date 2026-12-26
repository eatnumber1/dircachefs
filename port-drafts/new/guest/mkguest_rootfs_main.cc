// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Makes the root file system of a guest (guest_rootfs.h), an ext4 image:
//
//   mkguest_rootfs --image xfstests IMAGE --busybox FILE --debian TREE
//       --xfstests FILE... --helpers FILE... --list FILE...
//       --wrapper NAME=FILE...
//   mkguest_rootfs --image sqlite IMAGE --busybox FILE --testfixture FILE
//       --tcl-library FILE... --tests FILE...
//
// where IMAGE is
//
//   --out FILE --margin SIZE --mke2fs PROGRAM --mke2fs-conf FILE
//       --debugfs PROGRAM
//
// The image has room for SIZE bytes more than it holds. SIZE may have the unit
// K, M or G after it.
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "test/qemu/guest_rootfs.h"
#include "third_party/debian/mkrootfs.h"
#include "third_party/debian/rootfs_tree.h"

namespace {

using dcfs::InvalidArgumentErrorBuilder;

// The clock of the images, so that the same files make the same image.
constexpr int64_t kEpoch = 1791275242;

// The values after each option.
class Options {
 public:
  static absl::StatusOr<Options> Parse(std::span<const std::string> args) {
    Options options;
    std::string name;
    for (const std::string &arg : args) {
      if (arg.starts_with("--")) {
        name = arg;
        options.values_.try_emplace(name);
      } else if (name.empty()) {
        return InvalidArgumentErrorBuilder() << arg << " is after no option";
      } else {
        options.values_[name].push_back(arg);
      }
    }
    return options;
  }

  // Takes the values of `name`, of which there is at least one.
  absl::StatusOr<std::vector<std::string>> Take(std::string_view name) {
    auto node = values_.extract(name);
    if (node.empty() || node.mapped().empty()) {
      return InvalidArgumentErrorBuilder() << name << " is needed";
    }
    return node.mapped();
  }

  absl::StatusOr<std::string> TakeOne(std::string_view name) {
    ASSIGN_OR_RETURN(std::vector<std::string> values, Take(name));
    if (values.size() != 1) {
      return InvalidArgumentErrorBuilder() << name << " has one value";
    }
    return values.front();
  }

  // An error if an option was not taken.
  absl::Status Finish() const {
    if (values_.empty()) return absl::OkStatus();
    return InvalidArgumentErrorBuilder()
           << values_.begin()->first << " is no option of this image";
  }

 private:
  absl::btree_map<std::string, std::vector<std::string>> values_;
};

absl::StatusOr<dcfs::RootfsTree> TakeXfstests(Options &options) {
  dcfs::XfstestsInputs inputs;
  ASSIGN_OR_RETURN(inputs.busybox, options.TakeOne("--busybox"));
  ASSIGN_OR_RETURN(inputs.debian, options.TakeOne("--debian"));
  ASSIGN_OR_RETURN(inputs.xfstests, options.Take("--xfstests"));
  ASSIGN_OR_RETURN(inputs.helpers, options.Take("--helpers"));
  ASSIGN_OR_RETURN(inputs.lists, options.Take("--list"));
  ASSIGN_OR_RETURN(std::vector<std::string> wrappers,
                   options.Take("--wrapper"));
  for (const std::string &wrapper : wrappers) {
    size_t equals = wrapper.find('=');
    if (equals == std::string::npos) {
      return InvalidArgumentErrorBuilder()
             << "--wrapper needs NAME=FILE: " << wrapper;
    }
    inputs.wrappers[wrapper.substr(0, equals)] = wrapper.substr(equals + 1);
  }
  RETURN_IF_ERROR(options.Finish());
  return dcfs::XfstestsTree(inputs, kEpoch);
}

absl::StatusOr<dcfs::RootfsTree> TakeSqlite(Options &options) {
  dcfs::SqliteInputs inputs;
  ASSIGN_OR_RETURN(inputs.busybox, options.TakeOne("--busybox"));
  ASSIGN_OR_RETURN(inputs.testfixture, options.TakeOne("--testfixture"));
  ASSIGN_OR_RETURN(inputs.tcl_library, options.Take("--tcl-library"));
  ASSIGN_OR_RETURN(inputs.tests, options.Take("--tests"));
  RETURN_IF_ERROR(options.Finish());
  return dcfs::SqliteTree(inputs, kEpoch);
}

absl::Status Run(std::span<const std::string> args) {
  ASSIGN_OR_RETURN(Options options, Options::Parse(args));
  ASSIGN_OR_RETURN(std::string kind, options.TakeOne("--image"));
  dcfs::NewImage image;
  image.journal = false;
  ASSIGN_OR_RETURN(image.out, options.TakeOne("--out"));
  ASSIGN_OR_RETURN(image.mke2fs, options.TakeOne("--mke2fs"));
  ASSIGN_OR_RETURN(image.mke2fs_conf, options.TakeOne("--mke2fs-conf"));
  ASSIGN_OR_RETURN(image.debugfs, options.TakeOne("--debugfs"));
  ASSIGN_OR_RETURN(std::string margin_text, options.TakeOne("--margin"));
  ASSIGN_OR_RETURN(off_t margin, dcfs::ParseSize(margin_text));
  dcfs::RootfsTree tree(kEpoch);
  if (kind == "xfstests") {
    image.label = "dcfs-xfstests";
    image.uuid = "6dcf5000-0000-4000-8000-000000000003";
    image.hash_seed = "6dcf5000-0000-4000-8000-000000000004";
    ASSIGN_OR_RETURN(tree, TakeXfstests(options));
  } else if (kind == "sqlite") {
    image.label = "dcfs-sqlite";
    image.uuid = "6dcf5000-0000-4000-8000-000000000005";
    image.hash_seed = "6dcf5000-0000-4000-8000-000000000006";
    ASSIGN_OR_RETURN(tree, TakeSqlite(options));
  } else {
    return InvalidArgumentErrorBuilder() << "--image: no such image: " << kind;
  }
  image.size = dcfs::ImageBytes(tree, margin);
  return dcfs::WriteImage(tree, kEpoch, image);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin() + 1, argv_span.end());
  if (absl::Status status = Run(args); !status.ok()) {
    absl::FPrintF(stderr, "mkguest_rootfs: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
