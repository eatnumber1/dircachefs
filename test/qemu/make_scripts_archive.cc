// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// make_scripts_archive [--script=NAME] --list=FILE [--image=NAME]...
// [--ram-disks] [--systemd] [--rare=NAME]... [--helper=NAME]... FILE...:
// the guest scripts a test needs, from all of them (FILE..., guest/init among
// them). Writes the archive of what the guest gets after the image to
// standard output, for qemu_test.bzl's genrule to compress, and the names of
// everything the test's scripts need to FILE. The archive holds the --helper
// programs too (the rare helpers of row F2007: --rare names every one), which
// have to be exactly the rare ones the scripts name; each is a FILE of that
// name, and is not read as a script.
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <ios>
#include <iostream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "test/qemu/guest_closure.h"

namespace {

int Fail(const std::string &what) {
  absl::FPrintF(stderr, "make_scripts_archive: %s\n", what);
  return 1;
}

struct Options {
  std::string script;
  std::string list;
  std::vector<std::string> image;
  std::vector<std::string> paths;
  absl::btree_set<std::string> rare;
  std::vector<std::string> helpers;
  bool ram_disks = false;
  bool systemd = false;
};

Options ParseArguments(const std::vector<std::string> &args) {
  Options options;
  for (const std::string &arg : args) {
    std::string_view argument = arg;
    if (absl::ConsumePrefix(&argument, "--script=")) {
      options.script = argument;
    } else if (absl::ConsumePrefix(&argument, "--list=")) {
      options.list = argument;
    } else if (absl::ConsumePrefix(&argument, "--image=")) {
      options.image.emplace_back(argument);
    } else if (absl::ConsumePrefix(&argument, "--rare=")) {
      options.rare.emplace(argument);
    } else if (absl::ConsumePrefix(&argument, "--helper=")) {
      options.helpers.emplace_back(argument);
    } else if (argument == "--ram-disks") {
      options.ram_disks = true;
    } else if (argument == "--systemd") {
      options.systemd = true;
    } else {
      options.paths.emplace_back(argument);
    }
  }
  return options;
}

// The texts of the files at `paths`, by file name; an error names what could
// not be read.
absl::StatusOr<dcfs::GuestClosureTexts> ReadTexts(
    const std::vector<std::string> &paths) {
  dcfs::GuestClosureTexts texts;
  for (const std::string &path : paths) {
    size_t slash = path.rfind('/');
    std::string name =
        slash == std::string::npos ? path : path.substr(slash + 1);
    std::ifstream in(path, std::ios::binary);
    if (!in) return absl::NotFoundError(absl::StrCat("cannot read ", path));
    if (texts.contains(name)) {
      return absl::AlreadyExistsError(absl::StrCat("two files named ", name));
    }
    texts[name].assign(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
  }
  return texts;
}

}  // namespace

int main(int argc, char **argv) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::span<char *> rest = argv_span.subspan(1);
  Options options =
      ParseArguments(std::vector<std::string>(rest.begin(), rest.end()));
  if (options.list.empty()) {
    return Fail("want --list");
  }
  absl::StatusOr<dcfs::GuestClosureTexts> texts = ReadTexts(options.paths);
  if (!texts.ok()) return Fail(texts.status().ToString());
  // A helper's path is among the files, named for it: what was read of it is
  // its bytes, not a script.
  absl::btree_map<std::string, std::string> helper_bytes;
  absl::btree_set<std::string> provided;
  for (const std::string &name : options.helpers) {
    auto read = texts->extract(name);
    if (read.empty()) return Fail(absl::StrCat("no file named ", name));
    helper_bytes[name] = std::move(read.mapped());
    provided.insert(name);
  }
  absl::StatusOr<dcfs::GuestClosureScripts> scripts =
      dcfs::GuestClosureScriptsFor(*texts, options.script, options.ram_disks,
                                   options.systemd, options.image,
                                   helper_bytes);
  if (!scripts.ok()) return Fail(scripts.status().ToString());
  absl::Status helpers =
      dcfs::CheckGuestHelpers(*texts, scripts->list, options.rare, provided);
  if (!helpers.ok()) return Fail(helpers.ToString());
  std::ofstream out_list(options.list);
  out_list << absl::StrJoin(scripts->list, "\n") << "\n";
  if (!out_list) return Fail(absl::StrCat("cannot write ", options.list));
  std::cout.write(scripts->archive.data(),
                  static_cast<std::streamsize>(scripts->archive.size()));
  if (!std::cout.flush()) {
    return Fail("cannot write the archive");
  }
  return 0;
}
