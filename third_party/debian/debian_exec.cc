// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program a debian_tool is (debian.bzl): runs one program of a Debian tree
// through the tree's own glibc loader, so a host with another glibc runs it:
//   LOADER --library-path TREE/usr/lib/x86_64-linux-gnu:TREE/usr/lib \
//       --argv0 NAME TREE/PATH ARGS... "$@"
// It is the wrapper under the tool's name; NAME.cfg beside it has one
// `key=value` per line: `tree` (the tree's directory, relative to the
// wrapper's), `path` (in the tree), `argv0`, `arg` (before the caller's) and
// `env` (`NAME=VALUE`); `{root}` is the tree's absolute path and `{bin}` the
// wrapper's directory. LD_PRELOAD and LD_LIBRARY_PATH are removed and LC_ALL=C.
// With no tree it exits 127: an empty root would start the host's programs.
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "test/qemu/null_terminated_span.h"

namespace {

namespace fs = std::filesystem;

// Where a command not found exits (the shells' convention).
constexpr int kNotFound = 127;
constexpr char kLoader[] = "usr/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2";
constexpr char kLibraries[] = "usr/lib/x86_64-linux-gnu";
constexpr char kLibraries2[] = "usr/lib";

struct Config {
  std::string tree;
  std::string path;
  std::string argv0;
  std::vector<std::string> args;
  std::vector<std::string> env;
};

bool ReadConfig(const std::string &file, Config &config) {
  std::ifstream in(file);
  if (!in) {
    return false;
  }
  std::string line;
  while (std::getline(in, line)) {
    size_t equals = line.find('=');
    if (equals == std::string::npos) {
      continue;
    }
    std::string key = line.substr(0, equals);
    std::string value = line.substr(equals + 1);
    if (key == "tree") {
      config.tree = value;
    } else if (key == "path") {
      config.path = value;
    } else if (key == "argv0") {
      config.argv0 = value;
    } else if (key == "arg") {
      config.args.push_back(value);
    } else if (key == "env") {
      config.env.push_back(value);
    }
  }
  return !config.tree.empty() && !config.path.empty();
}

// Where the wrapper run as `argv0` is: argv0 itself if it has a directory,
// else the first executable of that name on PATH, as execvp finds it (kbuild
// runs perl, bison, flex and awk by name).
std::string WrapperPath(const std::string &argv0) {
  if (absl::StrContains(argv0, '/')) {
    return argv0;
  }
  std::string path;
  for (std::string_view text : dcfs::NullTerminatedSpan(environ)) {
    if (absl::ConsumePrefix(&text, "PATH=")) {
      path = text;
    }
  }
  for (std::string_view directory : absl::StrSplit(path, ':')) {
    fs::path candidate =
        directory.empty() ? fs::path(".") : fs::path(directory);
    candidate /= argv0;
    std::error_code error;
    if (fs::is_regular_file(candidate, error) &&
        access(candidate.c_str(), X_OK) == 0) {
      return candidate.string();
    }
  }
  return argv0;
}

int Fail(const std::string &wrapper, const std::string &what) {
  absl::FPrintF(stderr, "%s: %s\n", wrapper, what);
  return kNotFound;
}

// The variables that would send the loader or glibc to the host's files:
// libraries, audit modules, gconv modules, locales and message catalogues.
bool IsDropped(const std::string &entry) {
  static constexpr std::array<std::string_view, 7> kDropped = {
      "LD_PRELOAD=", "LD_LIBRARY_PATH=", "LD_AUDIT=", "GCONV_PATH=",
      "LOCPATH=",    "NLSPATH=",         "LC_ALL="};
  return std::any_of(
      kDropped.begin(), kDropped.end(),
      [&](std::string_view name) { return absl::StartsWith(entry, name); });
}

// The caller's environment without what would reach the loader, then ours.
std::vector<std::string> Environment(const Config &config,
                                     const std::string &root,
                                     const std::string &bin) {
  std::vector<std::string> environment;
  for (std::string_view entry : dcfs::NullTerminatedSpan(environ)) {
    std::string text(entry);
    if (!IsDropped(text)) {
      environment.push_back(text);
    }
  }
  environment.reserve(environment.size() + config.env.size() + 1);
  environment.emplace_back("LC_ALL=C");
  for (const std::string &entry : config.env) {
    environment.push_back(
        absl::StrReplaceAll(entry, {{"{root}", root}, {"{bin}", bin}}));
  }
  return environment;
}

// A null-terminated argv for execve over `strings`.
std::vector<char *> Pointers(std::vector<std::string> &strings) {
  std::vector<char *> pointers;
  pointers.reserve(strings.size() + 1);
  for (std::string &text : strings) {
    pointers.push_back(text.data());
  }
  pointers.push_back(nullptr);
  return pointers;
}

}  // namespace

int main(int argc, char **argv) {
  std::string wrapper = WrapperPath(argv[0]);
  Config config;
  if (!ReadConfig(wrapper + ".cfg", config)) {
    return Fail(wrapper, "cannot read " + wrapper + ".cfg");
  }
  fs::path directory = fs::path(wrapper).parent_path();
  std::error_code error;
  fs::path bin =
      fs::canonical(directory.empty() ? fs::path(".") : directory, error);
  fs::path root = fs::canonical(bin / config.tree, error);
  if (error || !fs::exists(root / kLoader)) {
    return Fail(wrapper, "cannot find the tree (" + config.tree +
                             ") next to this wrapper");
  }

  std::vector<std::string> command = {
      (root / kLoader).string(),
      "--library-path",
      absl::StrCat((root / kLibraries).string(), ":",
                   (root / kLibraries2).string()),
      "--argv0",
      config.argv0.empty() ? fs::path(wrapper).filename().string()
                           : config.argv0,
      (root / config.path).string()};
  command.reserve(command.size() + config.args.size() +
                  static_cast<size_t>(argc));
  for (const std::string &arg : config.args) {
    command.push_back(absl::StrReplaceAll(
        arg, {{"{root}", root.string()}, {"{bin}", bin.string()}}));
  }
  for (std::string_view arg :
       dcfs::SpanOf(argv, static_cast<size_t>(argc)).subspan(1)) {
    command.emplace_back(arg);
  }

  std::vector<std::string> environment =
      Environment(config, root.string(), bin.string());
  std::vector<char *> command_pointers = Pointers(command);
  std::vector<char *> environment_pointers = Pointers(environment);
  execve(command[0].c_str(), command_pointers.data(),
         environment_pointers.data());
  absl::FPrintF(stderr, "%s: %s\n", command[0],
                std::generic_category().message(errno));
  return kNotFound;
}
