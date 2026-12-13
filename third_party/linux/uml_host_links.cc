// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// uml_host_links DIRECTORY TOOL...: links each TOOL, found on $PATH, into
// DIRECTORY, so that a PATH of DIRECTORY alone reaches exactly those host
// tools (uml.bzl, "_HOST_TOOLS"). A TOOL not on $PATH is an error that names
// it: the build must not run without a tool it is declared to need.
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <system_error>

#include "absl/strings/str_split.h"

namespace {

namespace fs = std::filesystem;

// The first executable regular file called `tool` in a directory of `path`.
fs::path Find(const std::string &path, const std::string &tool) {
  for (const std::string_view directory : absl::StrSplit(path, ':')) {
    const fs::path candidate =
        fs::path(directory.empty() ? "." : directory) / tool;
    std::error_code error;
    if (fs::is_regular_file(candidate, error) &&
        ::access(candidate.c_str(), X_OK) == 0) {
      return candidate;
    }
  }
  return {};
}

}  // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "usage: uml_host_links DIRECTORY TOOL...\n";
    return 2;
  }
  const char *path_env = std::getenv("PATH");
  const std::string path = path_env == nullptr ? "" : path_env;
  const fs::path directory = argv[1];
  int status = 0;
  for (int i = 2; i < argc; ++i) {
    const fs::path found = Find(path, argv[i]);
    if (found.empty()) {
      std::cerr << "uml_kernel: host tool " << argv[i] << " is missing\n";
      status = 1;
      continue;
    }
    std::error_code error;
    fs::create_symlink(fs::absolute(found), directory / argv[i], error);
    if (error) {
      std::cerr << "uml_kernel: linking " << argv[i] << ": " << error.message()
                << "\n";
      status = 1;
    }
  }
  return status;
}
