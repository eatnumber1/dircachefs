// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// make_scripts_archive --script=NAME --list=FILE [--image=NAME]...
// [--ram-disks] [--systemd] FILE...: the guest scripts a test needs, from all
// of them (FILE..., guest/init among them). Writes the archive of what the
// guest gets after the image to standard output, for qemu_test.bzl's genrule
// to compress, and the names of everything the test's scripts need to FILE.
#include <cstdio>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "test/qemu/guest_closure.h"

namespace {

int Fail(const std::string &what) {
  (void)std::fprintf(stderr, "make_scripts_archive: %s\n", what.c_str());
  return 1;
}

struct Options {
  std::string script;
  std::string list;
  std::vector<std::string> image;
  std::vector<std::string> paths;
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
absl::StatusOr<dcfs::guest_closure::Texts> ReadTexts(
    const std::vector<std::string> &paths) {
  dcfs::guest_closure::Texts texts;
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
  Options options =
      ParseArguments(std::vector<std::string>(argv + 1, argv + argc));
  if (options.script.empty() || options.list.empty()) {
    return Fail("want --script and --list");
  }
  absl::StatusOr<dcfs::guest_closure::Texts> texts = ReadTexts(options.paths);
  if (!texts.ok()) return Fail(texts.status().ToString());
  absl::StatusOr<dcfs::guest_closure::Scripts> scripts =
      dcfs::guest_closure::ScriptsFor(*texts, options.script, options.ram_disks,
                                      options.systemd, options.image);
  if (!scripts.ok()) return Fail(scripts.status().ToString());
  std::ofstream out_list(options.list);
  out_list << absl::StrJoin(scripts->list, "\n") << "\n";
  if (!out_list) return Fail(absl::StrCat("cannot write ", options.list));
  if (std::fwrite(scripts->archive.data(), 1, scripts->archive.size(),
                  stdout) != scripts->archive.size() ||
      std::fflush(stdout) != 0) {
    return Fail("cannot write the archive");
  }
  return 0;
}
