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
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_backend.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr char kModel[] = "opencode-go/claude-haiku-5-5";
constexpr char kLane[] = "/lanes/lane-9";
// The exit status of the CLI in the test of a failed one.
constexpr int kExitCode = 3;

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
                  Env(command.environment, "OPENCODE_CONFIG_CONTENT"), &config),
              IsOk());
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
  for (const std::string &tool : std::vector<std::string>{
           "task", "execute", "question", "skill", "todowrite"}) {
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

// A research job could not fetch a source. The web tools are allowed in
// both modes (tools/agents/README.md, "OpenCode backend"; the claude backend
// allows WebFetch and WebSearch, russ 2026-10-24).
TEST(OpencodeCommandTest, TheWebToolsAreAllowedToWriteAndReadOnlyRuns) {
  OpencodeBackend backend("/opt/bin/opencode");
  for (bool read_only : {false, true}) {
    TurnRequest request = Request();
    request.read_only = read_only;
    ASSERT_OK_AND_ASSIGN(TurnCommand command, backend.Command(request));
    google::protobuf::Struct config = Config(command);
    EXPECT_EQ(Permission(config, "webfetch"), "allow") << read_only;
    EXPECT_EQ(Permission(config, "websearch"), "allow") << read_only;
  }
}

// A prompt line did not stop four workers from copying a log out of
// bazel-testlogs. The patterns match the command text; opencode takes the
// last matching rule (https://opencode.ai/docs/permissions/), so the
// catch-all comes first.
TEST(OpencodeCommandTest, ABashCommandNamingTheBazelCacheIsDenied) {
  OpencodeBackend backend("/opt/bin/opencode");
  ASSERT_OK_AND_ASSIGN(TurnCommand command, backend.Command(Request()));
  google::protobuf::Struct config = Config(command);
  const auto &bash = config.fields()
                         .at("permission")
                         .struct_value()
                         .fields()
                         .at("bash")
                         .struct_value()
                         .fields();
  auto rule = [&bash](const std::string &pattern) {
    auto found = bash.find(pattern);
    return found == bash.end() ? std::string("none")
                               : found->second.string_value();
  };
  EXPECT_EQ(rule("*"), "allow");
  EXPECT_EQ(rule("*.cache/bazel*"), "deny");
  EXPECT_EQ(rule("*bazel-testlogs*"), "deny");
  std::string raw = Env(command.environment, "OPENCODE_CONFIG_CONTENT");
  EXPECT_LT(raw.find("\"*\":\"allow\",\"*.cache/bazel*\""),
            raw.find("\"*bazel-testlogs*\""));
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
  EXPECT_THAT(disabled, ElementsAre("anthropic", "cloudflare-ai-gateway",
                                    "cloudflare-workers-ai", "google"));
  // The variant stays on the command line.
  EXPECT_THAT(command.argv,
              testing::Contains("OpenCode-Go/claude-haiku-5-5#high"));
}

TEST(OpencodeCommandTest, ASurroundingSpaceIsNotPartOfTheModel) {
  OpencodeBackend backend("/opt/bin/opencode");
  TurnRequest request = Request();
  request.model = "  opencode-go/x  ";
  ASSERT_OK_AND_ASSIGN(TurnCommand command, backend.Command(request));
  EXPECT_THAT(command.argv, testing::Contains("opencode-go/x"));
}

// Each name is refused, and nothing is started. A loop and not a
// parametrized test: the guest's style checks do not accept TEST_P.
void ExpectRefused(const std::vector<std::string> &models) {
  OpencodeBackend backend("/opt/bin/opencode");
  for (const std::string &model : models) {
    TurnRequest request = Request();
    request.model = model;
    EXPECT_THAT(backend.Command(request),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << model;
  }
}

TEST(OpencodeCommandTest, ANameThatIsNotProviderSlashModelIsRefused) {
  ExpectRefused({"", "claude-haiku-5-5", "opencode-go/", "/claude",
                 "opencode-go/a b", "opencode-go/a\tb", "opencode-go/x#",
                 "opencode-go/x#a b", "opencode-go/x#a#b", "open code/x",
                 "opencode-go/caf\xc3\xa9", "opencode-go/a\001b",
                 "opencode-go/a\x7f"});
}

TEST(OpencodeCommandTest, AForbiddenProviderIsRefused) {
  ExpectRefused({"anthropic/claude-opus-5-5", "google/gemini-3",
                 "cloudflare-ai-gateway/x", "cloudflare-workers-ai/x",
                 "Anthropic/claude", "GOOGLE/gemini", "  google/gemini  "});
}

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
  EXPECT_THAT(
      backend.Command(request),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("absolute")));
}

// The recordings are installed under /test/data in the guest
// (qemu_cc_test: relative paths preserved).
constexpr char kTestdata[] = "/test/data/testdata/";

std::string Recorded(const std::string &name) {
  absl::StatusOr<std::string> text =
      testonly::ReadFileToString(std::string(kTestdata) + name);
  EXPECT_THAT(text, IsOk()) << name;
  return text.ok() ? *text : "";
}

TurnResult Read(const std::string &events, int exit_code = 0) {
  OpencodeBackend backend("/opt/bin/opencode");
  absl::StatusOr<TurnResult> result = backend.Read(events, exit_code);
  EXPECT_THAT(result, IsOk());
  return result.ok() ? *result : TurnResult();
}

// One text event of a stream.
std::string TextEvent(const std::string &text) {
  return absl::StrCat(R"({"type":"text","sessionID":"ses_1","part":)",
                      R"({"type":"text","text":")", text, R"("}})", "\n");
}

// One tool_use event whose call failed with `error`.
std::string FailedCall(const std::string &error,
                       const std::string &input = R"({"path":"/x"})") {
  return absl::StrCat(
      R"({"type":"tool_use","sessionID":"ses_1","part":{"tool":"read",)",
      R"("state":{"status":"error","input":)", input, R"(,"error":")", error,
      R"("}}})", "\n");
}

TEST(OpencodeReadTest, ACleanTurnWithJobCompleteHasNoDenialsAndNoError) {
  TurnResult result = Read(Recorded("opencode_run_ok.jsonl"));
  EXPECT_EQ(result.session_id(), "ses_e9282b164ffehZqQrva5FbVYaU");
  EXPECT_TRUE(result.ended_cleanly());
  EXPECT_TRUE(result.job_complete());
  EXPECT_THAT(result.denials(), IsEmpty());
  EXPECT_FALSE(result.has_error());
}

TEST(OpencodeReadTest, ATurnWhoseLastStepFinishIsMissingIsStillRead) {
  TurnResult result = Read(Recorded("opencode_run_no_step_finish.jsonl"));
  EXPECT_EQ(result.session_id(), "ses_e92897113ffe1Fyg3ugBkpibHc");
  EXPECT_TRUE(result.ended_cleanly());
  EXPECT_TRUE(result.job_complete());
}

// foreman.py's usage_from_opencode sums the steps; output includes the
// reasoning; the count is unknown, not partial, when a step never finished
// (testdata/opencode_run_no_step_finish.jsonl).
TEST(OpencodeReadTest, TheUsageIsTheSumOfTheStepsFinished) {
  TurnResult::Usage usage = Read(Recorded("opencode_run_ok.jsonl")).usage();
  EXPECT_EQ(usage.input_tokens(), 4 + 2);
  EXPECT_EQ(usage.output_tokens(), 61 + 0 + 21 + 59);
  EXPECT_EQ(usage.thinking_tokens(), 59);
  EXPECT_EQ(usage.cache_read_tokens(), 7310 + 7425);
  EXPECT_EQ(usage.cache_creation_tokens(), 115 + 101);
  EXPECT_NEAR(usage.cost_usd(), 0.000118375 + 0.000127075, 1e-12);
  EXPECT_NEAR(usage.duration_s(), (1792838304709 - 1792838302385) / 1000.0,
              1e-9);
}

TEST(OpencodeReadTest, AStepThatNeverFinishedLeavesTheFiguresUnknown) {
  TurnResult::Usage usage =
      Read(Recorded("opencode_run_no_step_finish.jsonl")).usage();
  EXPECT_FALSE(usage.has_input_tokens());
  EXPECT_FALSE(usage.has_output_tokens());
  EXPECT_FALSE(usage.has_thinking_tokens());
  EXPECT_FALSE(usage.has_cache_read_tokens());
  EXPECT_FALSE(usage.has_cache_creation_tokens());
  EXPECT_FALSE(usage.has_cost_usd());
}

// Two steps started, one finished: the sum would be partial, so it is unknown.
TEST(OpencodeReadTest,
     AStepUnfinishedAmongFinishedOnesLeavesTheFiguresUnknown) {
  std::string stream = absl::StrCat(
      R"({"type":"step_start","sessionID":"ses_1","timestamp":1000})", "\n",
      R"({"type":"step_finish","sessionID":"ses_1","timestamp":2000,)",
      R"("part":{"cost":0.5,"tokens":{"input":3,"output":4,"reasoning":0,)",
      R"("cache":{"read":5,"write":6}}}})", "\n",
      R"({"type":"step_start","sessionID":"ses_1","timestamp":3000})", "\n");
  TurnResult::Usage usage = Read(stream).usage();
  EXPECT_FALSE(usage.has_input_tokens());
  EXPECT_FALSE(usage.has_cost_usd());
  EXPECT_NEAR(usage.duration_s(), 2.0, 1e-9);
}

// A step_finish that does not fit the message (a count that is a string) has
// figures nobody read.
TEST(OpencodeReadTest, AStepFinishOfAnotherShapeLeavesTheFiguresUnknown) {
  std::string stream = absl::StrCat(
      R"({"type":"step_start","sessionID":"ses_1"})", "\n",
      R"({"type":"step_finish","sessionID":"ses_1","part":{"tokens":"many"}})",
      "\n");
  EXPECT_FALSE(Read(stream).usage().has_input_tokens());
}

TEST(OpencodeReadTest, ACostMissingFromAStepLeavesOnlyTheCostUnknown) {
  std::string stream = absl::StrCat(
      R"({"type":"step_start","sessionID":"ses_1","timestamp":1000})", "\n",
      R"({"type":"step_finish","sessionID":"ses_1","timestamp":2000,)",
      R"("part":{"tokens":{"input":3,"output":4,"reasoning":0,)",
      R"("cache":{"read":5,"write":6}}}})", "\n");
  TurnResult::Usage usage = Read(stream).usage();
  EXPECT_EQ(usage.input_tokens(), 3);
  EXPECT_FALSE(usage.has_cost_usd());
}

// Each of the five token counts of a finished step may be missing.
TEST(OpencodeReadTest, AStepFinishMissingAnyCountLeavesTheFiguresUnknown) {
  std::vector<std::string> tokens = {
      R"({"output":4,"reasoning":0,"cache":{"read":5,"write":6}})",
      R"({"input":3,"reasoning":0,"cache":{"read":5,"write":6}})",
      R"({"input":3,"output":4,"cache":{"read":5,"write":6}})",
      R"({"input":3,"output":4,"reasoning":0,"cache":{"write":6}})",
      R"({"input":3,"output":4,"reasoning":0,"cache":{"read":5}})"};
  for (const std::string &missing : tokens) {
    std::string stream = absl::StrCat(
        R"({"type":"step_start","sessionID":"ses_1"})", "\n",
        R"({"type":"step_finish","sessionID":"ses_1","part":{"cost":1,)",
        R"("tokens":)", missing, "}}", "\n");
    EXPECT_FALSE(Read(stream).usage().has_input_tokens()) << missing;
  }
}

// An event that does not fit OpencodeEvent and names no type, or a type that
// is not a string, says nothing about the turn.
TEST(OpencodeReadTest, AnEventOfAnotherShapeWithoutATypeIsSkipped) {
  TurnResult result = Read(absl::StrCat(R"({"sessionID":5})", "\n",
                                        R"({"type":5,"sessionID":5})", "\n"));
  EXPECT_TRUE(result.ended_cleanly());
  EXPECT_TRUE(result.session_id().empty());
}

// An error event whose `error` is a string does not fit the message; the
// first of them is the turn's error.
TEST(OpencodeReadTest, TheFirstOfTwoErrorsOfAnotherShapeIsTheOneReported) {
  TurnResult result =
      Read(absl::StrCat(R"({"type":"error","error":"first"})", "\n",
                        R"({"type":"error","error":"second"})", "\n"));
  EXPECT_FALSE(result.ended_cleanly());
  EXPECT_EQ(result.error().message(), "first");
}

TEST(OpencodeReadTest, TheTextOfTheTurnIsKeptForTheReport) {
  EXPECT_EQ(Read(Recorded("opencode_run_ok.jsonl")).text(),
            "The file contains: alpha\n\nJOB-COMPLETE\n");
}

TEST(OpencodeReadTest, ARefusedToolCallIsADenialButNotAnError) {
  TurnResult result = Read(Recorded("opencode_run_refused.jsonl"));
  EXPECT_THAT(result.denials(),
              ElementsAre(R"(read {"path": "/etc/hostname"})"));
  EXPECT_TRUE(result.ended_cleanly());
  EXPECT_TRUE(result.job_complete());
  EXPECT_FALSE(result.has_error());
}

TEST(OpencodeReadTest, AnErrorEventEndsTheTurnUncleanlyWithItsMessage) {
  TurnResult result = Read(Recorded("opencode_run_error.jsonl"));
  EXPECT_EQ(result.session_id(), "ses_e92815ac3ffePD4UdlKnVn6zpB");
  EXPECT_FALSE(result.ended_cleanly());
  EXPECT_FALSE(result.job_complete());
  ASSERT_TRUE(result.has_error());
  EXPECT_EQ(result.error().description(),
            "opencode error provider.no-route: Model unavailable: nonprov/x");
  EXPECT_EQ(result.error().message(), "Model unavailable: nonprov/x");
  EXPECT_FALSE(result.error().has_retry_after_ms());
}

TEST(OpencodeReadTest, AFreeLimitErrorCarriesWhenToRetry) {
  TurnResult result = Read(Recorded("opencode_run_free_limit.jsonl"));
  ASSERT_TRUE(result.has_error());
  EXPECT_THAT(result.error().description(),
              HasSubstr("provider.free-limit: Free usage limit reached"));
  EXPECT_THAT(result.error().message(), HasSubstr("Free usage limit reached"));
  ASSERT_TRUE(result.error().has_retry_after_ms());
  EXPECT_EQ(result.error().retry_after_ms(), 120000);
}

TEST(OpencodeReadTest, TheFirstErrorOfTheTurnIsTheOneReported) {
  TurnResult result =
      Read(R"({"type":"error","error":{"type":"a","message":"first"}})"
           "\n"
           R"({"type":"error","error":{"type":"b","message":"second"}})"
           "\n");
  EXPECT_EQ(result.error().message(), "first");
}

TEST(OpencodeReadTest, AnErrorWithoutAMessageSaysSo) {
  TurnResult result = Read(R"({"type":"error","error":{}})"
                           "\n");
  EXPECT_EQ(result.error().description(), "opencode error unknown: no message");
}

TEST(OpencodeReadTest, AnErrorEventOfAnotherShapeStillEndsTheTurn) {
  TurnResult result = Read(R"({"type":"error","error":"boom"})"
                           "\n");
  EXPECT_FALSE(result.ended_cleanly());
  ASSERT_TRUE(result.has_error());
  EXPECT_EQ(result.error().description(), "opencode error unknown: boom");
  EXPECT_EQ(result.error().message(), "boom");
}

TEST(OpencodeReadTest, ANonzeroExitWithoutAnErrorEventIsAnError) {
  TurnResult result = Read(TextEvent("hello"), kExitCode);
  EXPECT_FALSE(result.ended_cleanly());
  ASSERT_TRUE(result.has_error());
  EXPECT_EQ(result.error().description(),
            absl::StrCat("opencode exited with code ", kExitCode));
}

TEST(OpencodeReadTest, ATurnWithoutJobCompleteEndsCleanlyAndSaysSo) {
  TurnResult result = Read(TextEvent("I am done"));
  EXPECT_TRUE(result.ended_cleanly());
  EXPECT_FALSE(result.job_complete());
  EXPECT_FALSE(result.has_error());
}

TEST(OpencodeReadTest, JobCompleteIsALineOfItsOwnPossiblyPaddedAcrossEvents) {
  EXPECT_TRUE(Read(TextEvent("done\\n  JOB-COMPLETE  ")).job_complete());
  EXPECT_TRUE(Read(TextEvent("JOB-COMPLETE")).job_complete());
  EXPECT_TRUE(
      Read(TextEvent("first") + TextEvent("JOB-COMPLETE")).job_complete());
  EXPECT_FALSE(Read(TextEvent("not JOB-COMPLETE yet")).job_complete());
  EXPECT_FALSE(Read(TextEvent("JOB-COMPLETE-ish")).job_complete());
  // The text of two events is two lines, not one.
  EXPECT_FALSE(Read(TextEvent("JOB-") + TextEvent("COMPLETE")).job_complete());
}

// foreman.py is_job_complete_line: the marker may have the same markdown
// emphasis on both sides (gpt-oss-120b-medium ended a review with
// "**JOB-COMPLETE**").
TEST(OpencodeReadTest, JobCompleteMayHaveMatchedEmphasisAroundIt) {
  EXPECT_TRUE(Read(TextEvent("**JOB-COMPLETE**")).job_complete());
  EXPECT_TRUE(Read(TextEvent("*JOB-COMPLETE*")).job_complete());
  EXPECT_TRUE(Read(TextEvent("_JOB-COMPLETE_")).job_complete());
  EXPECT_TRUE(Read(TextEvent("`JOB-COMPLETE`")).job_complete());
  EXPECT_TRUE(Read(TextEvent("done\\n  **JOB-COMPLETE**  ")).job_complete());
  // The two sides are the same characters in the same order.
  EXPECT_TRUE(Read(TextEvent("*_JOB-COMPLETE*_")).job_complete());
  EXPECT_FALSE(Read(TextEvent("*_JOB-COMPLETE_*")).job_complete());
  EXPECT_FALSE(Read(TextEvent("**JOB-COMPLETE*")).job_complete());
  EXPECT_FALSE(Read(TextEvent("**JOB-COMPLETE")).job_complete());
  EXPECT_FALSE(Read(TextEvent("JOB-COMPLETE`")).job_complete());
  EXPECT_FALSE(Read(TextEvent("*JOB-COMPLETE_")).job_complete());
  EXPECT_FALSE(Read(TextEvent("**JOB COMPLETE**")).job_complete());
}

TEST(OpencodeReadTest, ALineThatIsNotAnObjectOrNotJsonIsSkipped) {
  TurnResult result = Read("not json\n\n[1,2]\n" + TextEvent("JOB-COMPLETE"));
  EXPECT_TRUE(result.ended_cleanly());
  EXPECT_TRUE(result.job_complete());
  EXPECT_EQ(result.session_id(), "ses_1");
}

TEST(OpencodeReadTest, AnEventOfAnotherShapeStillNamesTheSession) {
  // The export has an object where the stream has a string; a stream event
  // like that cannot be read as a tool call but its session is still known.
  TurnResult result = Read(
      R"({"type":"tool_use","sessionID":"ses_7","part":{"state":)"
      R"({"status":"error","error":{"type":"x","message":"Permission denied"}}}})"
      "\n");
  EXPECT_EQ(result.session_id(), "ses_7");
  EXPECT_THAT(result.denials(), IsEmpty());
  EXPECT_TRUE(result.ended_cleanly());
}

TEST(OpencodeReadTest, EveryWayOpencodeRefusesACallIsADenial) {
  TurnResult result =
      Read(FailedCall("Permission denied: bash", R"({"command":"ls","a":1})") +
           FailedCall(
               "This non-interactive run cannot ask the user for permission") +
           FailedCall("Unable to load skill ID foo"));
  // Keys sorted, as json.dumps(sort_keys=True) of the Python.
  EXPECT_THAT(result.denials(),
              ElementsAre(R"(read {"a": 1, "command": "ls"})",
                          R"(read {"path": "/x"})", R"(read {"path": "/x"})"));
}

TEST(OpencodeReadTest, ACallThatFailedForAnotherReasonIsNotADenial) {
  std::string completed =
      R"({"type":"tool_use","part":{"tool":"read","state":)"
      R"({"status":"completed","error":"Permission denied: x"}}})"
      "\n";
  TurnResult result = Read(FailedCall("ENOENT: no such file") + completed);
  EXPECT_THAT(result.denials(), IsEmpty());
}

}  // namespace
}  // namespace dcfs::foreman
