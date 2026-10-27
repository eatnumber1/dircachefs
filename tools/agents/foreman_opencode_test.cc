// SPDX-License-Identifier: MIT
// The opencode backend against the recorded outputs in testdata/opencode_*
// and the behaviour of tools/agents/foreman.py it replaces.
#include "tools/agents/foreman_opencode.h"

#include <algorithm>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_backend.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;

constexpr char kModel[] = "opencode-go/claude-haiku-5-5";
constexpr char kLane[] = "/lanes/lane-9";

TurnRequest Request() {
  return {.model = kModel,
          .prompt = "do the step",
          .directory = kLane,
          .environment = {"PATH=/usr/bin", "HOME=/home/russ"}};
}

// The value of NAME in a NAME=value list, "" when absent.
std::string Env(const std::vector<std::string> &environment,
                const std::string &name) {
  std::string found;
  for (const std::string &entry : environment) {
    if (entry.starts_with(name + "=")) found = entry.substr(name.size() + 1);
  }
  return found;
}

google::protobuf::Struct Config(const TurnCommand &command) {
  google::protobuf::Struct config;
  EXPECT_THAT(google::protobuf::json::JsonStringToMessage(
                  Env(command.environment, "OPENCODE_CONFIG_CONTENT"),
                  &config),
              absl_testing::IsOk());
  return config;
}

std::string Permission(const google::protobuf::Struct &config,
                       const std::string &tool) {
  return config.fields()
      .at("permission")
      .struct_value()
      .fields()
      .at(tool)
      .string_value();
}

TEST(OpencodeCommandTest, StartsOneRunWithThePromptOnStandardInput) {
  OpencodeBackend backend("/opt/bin/opencode");
  ASSERT_OK_AND_ASSIGN(TurnCommand command, backend.Command(Request()));
  EXPECT_EQ(command.program, "/opt/bin/opencode");
  EXPECT_THAT(command.argv,
              ElementsAre("/opt/bin/opencode", "run", "--standalone",
                          "--format", "json", "--model", kModel));
  EXPECT_EQ(command.stdin_text, "do the step");
  EXPECT_EQ(command.directory, kLane);
}

TEST(OpencodeCommandTest, ContinuesASession) {
  OpencodeBackend backend("/opt/bin/opencode");
  TurnRequest request = Request();
  request.session = "ses_abc";
  ASSERT_OK_AND_ASSIGN(TurnCommand command, backend.Command(request));
  EXPECT_THAT(command.argv,
              ElementsAre("/opt/bin/opencode", "run", "--standalone",
                          "--format", "json", "--model", kModel, "--session",
                          "ses_abc"));
}

TEST(OpencodeCommandTest, TheEnvironmentLoadsNoConfigButTheInlineOne) {
  OpencodeBackend backend("/opt/bin/opencode");
  TurnRequest request = Request();
  request.environment = {"PATH=/usr/bin", "OPENCODE_CONFIG=/x/c.json",
                         "OPENCODE_CONFIG_DIR=/x", "PWD=/elsewhere",
                         "OPENCODE_CONFIG_CONTENT={}"};
  ASSERT_OK_AND_ASSIGN(TurnCommand command, backend.Command(request));
  EXPECT_EQ(Env(command.environment, "PATH"), "/usr/bin");
  EXPECT_EQ(Env(command.environment, "PWD"), kLane);
  EXPECT_EQ(Env(command.environment, "OPENCODE_DISABLE_PROJECT_CONFIG"), "1");
  for (const std::string &entry : command.environment) {
    EXPECT_FALSE(entry.starts_with("OPENCODE_CONFIG=")) << entry;
    EXPECT_FALSE(entry.starts_with("OPENCODE_CONFIG_DIR=")) << entry;
  }
  // Each name once: the inherited PWD and config are replaced, not repeated.
  EXPECT_EQ(std::ranges::count_if(command.environment,
                                  [](const std::string &entry) {
                                    return entry.starts_with("PWD=");
                                  }),
            1);
  EXPECT_NE(Env(command.environment, "OPENCODE_CONFIG_CONTENT"), "{}");
}

TEST(OpencodeCommandTest, AWriteRunMayEditAndRunShellCommandsInItsLane) {
  OpencodeBackend backend("/opt/bin/opencode");
  ASSERT_OK_AND_ASSIGN(TurnCommand command, backend.Command(Request()));
  google::protobuf::Struct config = Config(command);
  EXPECT_EQ(Permission(config, "*"), "ask");
  EXPECT_EQ(Permission(config, "read"), "allow");
  EXPECT_EQ(Permission(config, "bash"), "allow");
  for (const char *tool : {"webfetch", "websearch", "task", "execute",
                           "question", "skill", "todowrite"}) {
    EXPECT_EQ(Permission(config, tool), "deny") << tool;
  }
  const auto &edit = config.fields()
                         .at("permission")
                         .struct_value()
                         .fields()
                         .at("edit")
                         .struct_value()
                         .fields();
  EXPECT_EQ(edit.at("*").string_value(), "allow");
  EXPECT_EQ(edit.at("~/Sources/qemu/**").string_value(), "deny");
  const auto &external = config.fields()
                             .at("permission")
                             .struct_value()
                             .fields()
                             .at("external_directory")
                             .struct_value()
                             .fields();
  EXPECT_EQ(external.at("*").string_value(), "deny");
  EXPECT_EQ(external.at("~/.cache/bazel/**").string_value(), "allow");
}

TEST(OpencodeCommandTest, AReadOnlyRunEditsAndRunsNothing) {
  OpencodeBackend backend("/opt/bin/opencode");
  TurnRequest request = Request();
  request.read_only = true;
  ASSERT_OK_AND_ASSIGN(TurnCommand command, backend.Command(request));
  google::protobuf::Struct config = Config(command);
  EXPECT_EQ(Permission(config, "edit"), "deny");
  EXPECT_EQ(Permission(config, "bash"), "deny");
  EXPECT_EQ(Permission(config, "external_directory"), "allow");
}

TEST(OpencodeCommandTest, ASmallModelCallCannotReachAnotherProvider) {
  OpencodeBackend backend("/opt/bin/opencode");
  TurnRequest request = Request();
  request.model = "OpenCode-Go/claude-haiku-5-5#high";
  ASSERT_OK_AND_ASSIGN(TurnCommand command, backend.Command(request));
  google::protobuf::Struct config = Config(command);
  // The run's own model without its variant, the provider in lower case.
  EXPECT_EQ(config.fields().at("small_model").string_value(),
            "OpenCode-Go/claude-haiku-5-5");
  const auto &enabled =
      config.fields().at("enabled_providers").list_value().values();
  ASSERT_EQ(enabled.size(), 1);
  EXPECT_EQ(enabled[0].string_value(), "opencode-go");
  std::vector<std::string> disabled;
  for (const auto &value :
       config.fields().at("disabled_providers").list_value().values()) {
    disabled.push_back(value.string_value());
  }
  EXPECT_THAT(disabled,
              ElementsAre("anthropic", "cloudflare-ai-gateway",
                          "cloudflare-workers-ai", "google"));
  // The variant stays on the command line.
  EXPECT_THAT(command.argv, testing::Contains("OpenCode-Go/claude-haiku-5-5#high"));
}

TEST(OpencodeCommandTest, ASurroundingSpaceIsNotPartOfTheModel) {
  OpencodeBackend backend("/opt/bin/opencode");
  TurnRequest request = Request();
  request.model = "  opencode-go/x  ";
  ASSERT_OK_AND_ASSIGN(TurnCommand command, backend.Command(request));
  EXPECT_THAT(command.argv, testing::Contains("opencode-go/x"));
}

class RefusedModelTest : public testing::TestWithParam<const char *> {};

TEST_P(RefusedModelTest, IsRefusedAndNothingIsStarted) {
  OpencodeBackend backend("/opt/bin/opencode");
  TurnRequest request = Request();
  request.model = GetParam();
  EXPECT_THAT(backend.Command(request),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

INSTANTIATE_TEST_SUITE_P(
    NotProviderSlashModel, RefusedModelTest,
    testing::Values("", "claude-haiku-5-5", "opencode-go/", "/claude",
                    "opencode-go/a b", "opencode-go/a\tb", "opencode-go/x#",
                    "opencode-go/x#a b", "opencode-go/x#a#b", "open code/x",
                    "opencode-go/caf\xc3\xa9"));

INSTANTIATE_TEST_SUITE_P(ForbiddenProvider, RefusedModelTest,
                         testing::Values("anthropic/claude-opus-5-5",
                                         "google/gemini-3",
                                         "cloudflare-ai-gateway/x",
                                         "cloudflare-workers-ai/x",
                                         "Anthropic/claude", "GOOGLE/gemini",
                                         "  google/gemini  "));

TEST(OpencodeCommandTest, TheRefusalNamesTheProviderAndWhy) {
  OpencodeBackend backend("/opt/bin/opencode");
  TurnRequest request = Request();
  request.model = "Cloudflare-Workers-AI/x";
  EXPECT_THAT(backend.Command(request),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       testing::AllOf(HasSubstr("cloudflare-workers-ai"),
                                      HasSubstr("neurons"))));
}

TEST(OpencodeCommandTest, ARelativeDirectoryIsRefused) {
  OpencodeBackend backend("/opt/bin/opencode");
  TurnRequest request = Request();
  request.directory = "lane-9";
  EXPECT_THAT(backend.Command(request),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("absolute")));
}

}  // namespace
}  // namespace dcfs::foreman
