// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// make_scripts_archive --script=NAME --list=FILE [--image=NAME]...
// [--ram-disks] [--systemd] FILE...: the guest scripts a test needs, from all
// of them (FILE..., guest/init among them). Writes the archive of what the
// guest gets after the image to standard output, for qemu_test.bzl's genrule
// to compress, and the names of everything the test's scripts need to FILE.
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "test/qemu/guest_closure.h"

namespace {

int Fail(const std::string &what) {
  std::fprintf(stderr, "make_scripts_archive: %s\n", what.c_str());
  return 1;
}

}  // namespace

int main(int argc, char **argv) {
  std::string script, list;
  std::vector<std::string> image, paths;
  bool ram_disks = false, systemd = false;
  for (int i = 1; i < argc; ++i) {
    std::string_view argument = argv[i];
    if (absl::ConsumePrefix(&argument, "--script=")) {
      script = argument;
    } else if (absl::ConsumePrefix(&argument, "--list=")) {
      list = argument;
    } else if (absl::ConsumePrefix(&argument, "--image=")) {
      image.emplace_back(argument);
    } else if (argument == "--ram-disks") {
      ram_disks = true;
    } else if (argument == "--systemd") {
      systemd = true;
    } else {
      paths.emplace_back(argument);
    }
  }
  if (script.empty() || list.empty()) return Fail("want --script and --list");
  dcfs::guest_closure::Texts texts;
  for (const std::string &path : paths) {
    const size_t slash = path.rfind('/');
    const std::string name =
        slash == std::string::npos ? path : path.substr(slash + 1);
    std::ifstream in(path, std::ios::binary);
    if (!in) return Fail(absl::StrCat("cannot read ", path));
    if (texts.contains(name)) {
      return Fail(absl::StrCat("two files named ", name));
    }
    texts[name].assign(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
  }
  const absl::StatusOr<dcfs::guest_closure::Scripts> scripts =
      dcfs::guest_closure::ScriptsFor(texts, script, ram_disks, systemd, image);
  if (!scripts.ok()) return Fail(scripts.status().ToString());
  std::ofstream out_list(list);
  out_list << absl::StrJoin(scripts->list, "\n") << "\n";
  if (!out_list) return Fail(absl::StrCat("cannot write ", list));
  if (std::fwrite(scripts->archive.data(), 1, scripts->archive.size(),
                  stdout) != scripts->archive.size() ||
      std::fflush(stdout) != 0) {
    return Fail("cannot write the archive");
  }
  return 0;
}
