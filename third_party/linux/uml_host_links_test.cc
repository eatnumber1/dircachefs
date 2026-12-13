// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// uml_host_links (uml_host_links.cc) fails, naming the tool, when a tool of
// the list is not on $PATH, and links the tools it finds. The binary is
// UML_HOST_LINKS in the environment.
#include <sys/wait.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace {

namespace fs = std::filesystem;

using ::testing::HasSubstr;
using ::testing::Not;

struct Outcome {
  int exit_status;
  std::string output;
};

// Runs the binary with a PATH of the system's tool directories, stderr
// folded into stdout.
Outcome Links(const fs::path &directory, const std::string &tools) {
  const std::string command = std::string("PATH=/usr/bin:/bin ") +
                              std::getenv("UML_HOST_LINKS") + " " +
                              directory.string() + " " + tools + " 2>&1";
  std::FILE *pipe = ::popen(command.c_str(), "r");
  EXPECT_NE(pipe, nullptr);
  Outcome run{-1, ""};
  char buffer[256];
  while (std::fgets(buffer, sizeof buffer, pipe) != nullptr) {
    run.output += buffer;
  }
  const int wait_status = ::pclose(pipe);
  run.exit_status = WIFEXITED(wait_status) ? WEXITSTATUS(wait_status) : -1;
  return run;
}

fs::path Scratch(const std::string &name) {
  const fs::path directory = fs::path(std::getenv("TEST_TMPDIR")) / name;
  fs::create_directories(directory);
  return directory;
}

TEST(UmlHostLinks, AMissingToolFailsAndIsNamed) {
  const fs::path directory = Scratch("missing");
  const Outcome run = Links(directory, "sh no-such-uml-host-tool");
  EXPECT_NE(run.exit_status, 0);
  EXPECT_THAT(run.output, HasSubstr("host tool no-such-uml-host-tool is "));
  EXPECT_THAT(run.output, Not(HasSubstr("host tool sh ")));
}

TEST(UmlHostLinks, FoundToolsAreLinked) {
  const fs::path directory = Scratch("found");
  const Outcome run = Links(directory, "sh ls");
  EXPECT_EQ(run.exit_status, 0) << run.output;
  EXPECT_TRUE(fs::is_symlink(directory / "sh"));
  EXPECT_TRUE(fs::is_symlink(directory / "ls"));
}

}  // namespace
