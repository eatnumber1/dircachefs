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
#include "dcfs/syscalls.h"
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
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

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

TEST(OpencodeCommandTest, ContinuesASession) {
  OpencodeBackend backend("/opt/bin/opencode");
  TurnRequest request = Request();
  request.session = "ses_abc";
  ASSERT_OK_AND_ASSIGN(TurnCommand command, backend.Command(request));
  EXPECT_THAT(
      command.argv,
      ElementsAre("/opt/bin/opencode", "run", "--standalone", "--format",
                  "json", "--model", kModel, "--session", "ses_abc"));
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

class RefusedModelTest : public testing::TestWithParam<const char *> {};

TEST_P(RefusedModelTest, IsRefusedAndNothingIsStarted) {
  OpencodeBackend backend("/opt/bin/opencode");
  TurnRequest request = Request();
  request.model = GetParam();
  EXPECT_THAT(backend.Command(request),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

INSTANTIATE_TEST_SUITE_P(NotProviderSlashModel, RefusedModelTest,
                         testing::Values("", "claude-haiku-5-5", "opencode-go/",
                                         "/claude", "opencode-go/a b",
                                         "opencode-go/a\tb", "opencode-go/x#",
                                         "opencode-go/x#a b",
                                         "opencode-go/x#a#b", "open code/x",
                                         "opencode-go/caf\xc3\xa9"));

INSTANTIATE_TEST_SUITE_P(
    ForbiddenProvider, RefusedModelTest,
    testing::Values("anthropic/claude-opus-5-5", "google/gemini-3",
                    "cloudflare-ai-gateway/x", "cloudflare-workers-ai/x",
                    "Anthropic/claude", "GOOGLE/gemini", "  google/gemini  "));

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

constexpr char kTestdata[] = "tools/agents/testdata/";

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

TEST(OpencodeReadTest, ANonzeroExitWithoutAnErrorEventIsAnError) {
  TurnResult result = Read(TextEvent("hello"), 3);
  EXPECT_FALSE(result.ended_cleanly());
  ASSERT_TRUE(result.has_error());
  EXPECT_EQ(result.error().description(), "opencode exited with code 3");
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

// An export of a session that ran in `directory`, answered by `provider`.
std::string Export(const std::string &directory, const std::string &provider,
                   const std::string &message_provider = "opencode-go") {
  return absl::StrCat(
      R"({"info":{"model":{"id":"m","providerID":")", provider,
      R"(","variant":"default"},"location":{"directory":")", directory,
      R"("}},"messages":[{"type":"user"},{"type":"assistant","model":)"
      R"({"id":"m","providerID":")",
      message_provider, R"("}}]})");
}

TEST(OpencodeExportTest, TheModelThatAnsweredIsTheExportsNotTheOneAskedFor) {
  EXPECT_THAT(
      OpencodeBackend::ExportModel(Recorded("opencode_session_ok.json")),
      IsOkAndHolds("opencode-go/claude-haiku-5-5"));
  EXPECT_THAT(
      OpencodeBackend::ExportModel(Recorded("opencode_session_refused.json")),
      IsOkAndHolds("opencode-go/claude-haiku-5-5"));
}

TEST(OpencodeExportTest, ASessionsVariantIsPartOfItsModelName) {
  EXPECT_THAT(OpencodeBackend::ExportModel(
                  R"({"info":{"model":{"id":"m","providerID":"p",)"
                  R"("variant":"high"}}})"),
              IsOkAndHolds("p/m#high"));
  EXPECT_THAT(OpencodeBackend::ExportModel(
                  R"({"info":{"model":{"id":"m","providerID":"p"}}})"),
              IsOkAndHolds("p/m"));
}

TEST(OpencodeExportTest, AnExportThatNamesNoModelHasNone) {
  EXPECT_THAT(OpencodeBackend::ExportModel(R"({"info":{}})"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(OpencodeBackend::ExportModel(
                  R"({"info":{"model":{"id":"","providerID":"p"}}})"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(OpencodeBackend::ExportModel(
                  R"({"info":{"model":{"id":"m","providerID":""}}})"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(OpencodeExportTest, ADocumentThatIsNotAnExportIsInvalid) {
  EXPECT_THAT(OpencodeBackend::ExportModel("not json"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(OpencodeExportTest, TheRecordedSessionsRanInTheirLane) {
  for (const char *name :
       {"opencode_session_ok.json", "opencode_session_refused.json"}) {
    EXPECT_THAT(OpencodeBackend::CheckExport(Recorded(name), kModel,
                                             "/tmp/f49probe/ok"),
                IsOk())
        << name;
  }
}

TEST(OpencodeExportTest, ASessionThatRanInAnotherDirectoryIsRefused) {
  EXPECT_THAT(
      OpencodeBackend::CheckExport(Recorded("opencode_session_ok.json"), kModel,
                                   kLane),
      StatusIs(absl::StatusCode::kFailedPrecondition,
               AllOf(HasSubstr("/tmp/f49probe/ok"),
                     HasSubstr("differs from lane"), HasSubstr(kLane))));
}

TEST(OpencodeExportTest, ADirectoryThatCannotBeToldIsRefused) {
  for (const std::string &document :
       {std::string(R"({"info":{"model":{"id":"m","providerID":"p"}}})"),
        Export("relative/dir", "opencode-go"), Export("", "opencode-go")}) {
    EXPECT_THAT(OpencodeBackend::CheckExport(document, kModel, kLane),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("cannot verify opencode session directory")))
        << document;
  }
}

TEST(OpencodeExportTest, AnAliasOfTheLaneIsTheLane) {
  ASSERT_OK_AND_ASSIGN(std::string dir,
                       syscalls::mkdtemp("/tmp/opencode_export.XXXXXX"));
  ASSERT_THAT(syscalls::symlink(dir, dir + ".alias"), IsOk());
  EXPECT_THAT(OpencodeBackend::CheckExport(
                  Export(dir + ".alias", "opencode-go"), kModel, dir),
              IsOk());
  EXPECT_THAT(OpencodeBackend::CheckExport(Export(dir, "opencode-go"), kModel,
                                           dir + ".alias"),
              IsOk());
  ASSERT_THAT(syscalls::unlink(dir + ".alias"), IsOk());
  testonly::RemoveAll(dir);
}

TEST(OpencodeExportTest, AnExportThatCannotBeReadCannotBeVerified) {
  EXPECT_THAT(OpencodeBackend::CheckExport("not json", kModel, kLane),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("export unreadable")));
  EXPECT_THAT(OpencodeBackend::CheckExport("", kModel, kLane),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("export unreadable")));
  // A model that is not an object is not one a provider can be read from.
  EXPECT_THAT(OpencodeBackend::CheckExport(
                  R"({"info":{"model":"x","location":{"directory":"/l"}}})",
                  kModel, "/l"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("export unreadable")));
}

TEST(OpencodeExportTest, AForbiddenProviderThatAnsweredIsRefused) {
  for (const char *provider :
       {"anthropic", "Anthropic", "google", " GOOGLE ", "cloudflare-ai-gateway",
        "cloudflare-workers-ai"}) {
    EXPECT_THAT(
        OpencodeBackend::CheckExport(Export(kLane, provider), kModel, kLane),
        StatusIs(absl::StatusCode::kFailedPrecondition,
                 AllOf(HasSubstr("answered by"), HasSubstr(provider),
                       HasSubstr(kModel))))
        << provider;
    EXPECT_THAT(OpencodeBackend::CheckExport(
                    Export(kLane, "opencode-go", provider), kModel, kLane),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("answered by")))
        << provider;
  }
}

TEST(OpencodeExportTest, AnotherAllowedProviderAnsweringIsNotRefused) {
  EXPECT_THAT(OpencodeBackend::CheckExport(
                  Export(kLane, "deepseek", "deepseek"), kModel, kLane),
              IsOk());
}

}  // namespace
}  // namespace dcfs::foreman
