// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The BuildBuddy log tool: the key out of a bazelrc, the configuration that
// carries it to curl, and the responses of the API, with a fake curl and a fake
// key. Nothing here reaches the network.
#include "tools/buildbuddy_log.h"

#include <sys/resource.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

// A made-up key: it is nobody's.
constexpr std::string_view kKey = "FAKEKEY0123abcXYZ";

TEST(ParseApiKeyTest, ARemoteHeaderWithAnEquals) {
  EXPECT_THAT(ParseApiKey(absl::StrCat("build --jobs=4\ncommon:remote "
                                       "--remote_header=x-buildbuddy-api-key=",
                                       kKey, "\n")),
              IsOkAndHolds(std::string(kKey)));
}

TEST(ParseApiKeyTest, ABesHeaderAlone) {
  EXPECT_THAT(ParseApiKey(absl::StrCat("common:remote --bes_header=",
                                       "x-buildbuddy-api-key=", kKey, "\n")),
              IsOkAndHolds(std::string(kKey)));
}

TEST(ParseApiKeyTest, ASeparateValueWord) {
  EXPECT_THAT(
      ParseApiKey(absl::StrCat("--remote_header x-buildbuddy-api-key=", kKey)),
      IsOkAndHolds(std::string(kKey)));
}

TEST(ParseApiKeyTest, QuotedOptionsAndValues) {
  EXPECT_THAT(ParseApiKey(absl::StrCat("build \"--remote_header=",
                                       "x-buildbuddy-api-key=", kKey, "\"\n")),
              IsOkAndHolds(std::string(kKey)));
  EXPECT_THAT(ParseApiKey(absl::StrCat("build --bes_header='",
                                       "x-buildbuddy-api-key=", kKey, "'\n")),
              IsOkAndHolds(std::string(kKey)));
}

TEST(ParseApiKeyTest, ACommentIsNotAnOption) {
  EXPECT_THAT(
      ParseApiKey(absl::StrCat("# --remote_header=x-buildbuddy-api-key=", kKey,
                               "\nbuild --jobs=4 # --bes_header=",
                               "x-buildbuddy-api-key=", kKey, "\n")),
      StatusIs(absl::StatusCode::kNotFound));
}

class ParseApiKeyMissingTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(ParseApiKeyMissingTest, IsNotFound) {
  EXPECT_THAT(ParseApiKey(GetParam().input),
              StatusIs(absl::StatusCode::kNotFound));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, ParseApiKeyMissingTest,
    testing::Values(
        bedrock::NamedInput<std::string_view>{
            "OtherHeadersAreNotTheKey",
            "build --remote_header=x-other=1\n"
            "build --remote_cache=grpcs://x\n"},
        bedrock::NamedInput<std::string_view>{
            "AHeaderOptionWithNoWordAfterItSetsNothing",
            "build --remote_header\n"},
        bedrock::NamedInput<std::string_view>{
            "AnEmptyKeyIsNoKey",
            "build --remote_header=x-buildbuddy-api-key=\n"}),
    bedrock::CaseName());

TEST(ParseApiKeyTest, TheLastKeyWins) {
  EXPECT_THAT(ParseApiKey("--remote_header=x-buildbuddy-api-key=old\n"
                          "--bes_header=x-buildbuddy-api-key=new\n"),
              IsOkAndHolds("new"));
}

TEST(ParseApiKeyTest, ANoKeyErrorSaysNothingOfAnyValue) {
  EXPECT_THAT(
      ParseApiKey("build --remote_header=x-other=SECRETVALUE\n"),
      StatusIs(absl::StatusCode::kNotFound, Not(HasSubstr("SECRETVALUE"))));
}

TEST(CurlConfigTest, CarriesTheUrlTheKeyAndTheBody) {
  ASSERT_OK_AND_ASSIGN(std::string config,
                       CurlConfig("https://app.buildbuddy.io/api/v1/GetFile",
                                  kKey, "{\"uri\":\"bytestream://x\"}"));
  EXPECT_THAT(config, HasSubstr("proto = \"=https\""));
  EXPECT_THAT(config, HasSubstr("fail\n"));
  EXPECT_THAT(config, Not(HasSubstr("location")));
  EXPECT_THAT(config,
              HasSubstr("url = \"https://app.buildbuddy.io/api/v1/GetFile\""));
  EXPECT_THAT(config, HasSubstr(absl::StrCat(
                          "header = \"x-buildbuddy-api-key: ", kKey, "\"")));
  EXPECT_THAT(config,
              HasSubstr("data-raw = \"{\\\"uri\\\":\\\"bytestream://x\\\"}\""));
}

TEST(CurlConfigTest, WithoutABodyItIsAGet) {
  ASSERT_OK_AND_ASSIGN(std::string config,
                       CurlConfig("https://x/", kKey, std::nullopt));
  EXPECT_THAT(config, HasSubstr(absl::StrCat(
                          "header = \"x-buildbuddy-api-key: ", kKey, "\"")));
  EXPECT_THAT(config, Not(HasSubstr("data-raw")));
  EXPECT_THAT(config, Not(HasSubstr("Content-Type")));
}

TEST(CurlConfigTest, AKeyThatNeedsQuotingIsRefusedWithoutBeingShown) {
  EXPECT_THAT(
      CurlConfig("https://x/", "bad\"key\nline", "{}"),
      StatusIs(absl::StatusCode::kInvalidArgument, Not(HasSubstr("bad"))));
}

// The fake curl's record, and what the test gives it to answer with.
class FakeCurlTest : public ::testing::Test {
 protected:
  void SetUp() override {
    directory_ = RequiredVariable("TEST_TMPDIR");
    syscalls::unlink(directory_ + "/curl.record").IgnoreError();
    service_.curl = RequiredVariable("FAKE_CURL");
    service_.key = std::string(kKey);
    service_.environment = {{"TEST_TMPDIR", directory_},
                            {"SSLKEYLOGFILE", "/nonexistent/keylog"}};
  }

  std::string Record() {
    absl::StatusOr<std::string> record =
        ReadFileToString(directory_ + "/curl.record");
    return record.ok() ? *record : "";
  }

  std::string directory_;
  BuildBuddy service_;
};

TEST_F(FakeCurlTest, TheKeyIsOnlyInCurlsStandardInput) {
  ASSERT_OK_AND_ASSIGN(std::string body,
                       CallApi(service_, "GetFile", "{\"uri\":\"u\"}"));
  std::string record = Record();
  size_t env = record.find("ENV\n");
  size_t input = record.find("STDIN\n");
  ASSERT_NE(env, std::string::npos);
  ASSERT_NE(input, std::string::npos);
  std::string argv_and_environment = record.substr(0, input);
  EXPECT_THAT(argv_and_environment, HasSubstr("--config\n-\n"));
  EXPECT_THAT(argv_and_environment, Not(HasSubstr(std::string(kKey))));
  EXPECT_THAT(record.substr(input), HasSubstr(std::string(kKey)));
  EXPECT_THAT(body, HasSubstr("{\\\"uri\\\":\\\"u\\\"}"));
}

TEST_F(FakeCurlTest, AFailedCallNamesTheCallAndTheStatusButNotTheKey) {
  service_.api = "https://app.buildbuddy.io/api/v1/";
  absl::StatusOr<std::string> result = CallApi(service_, "Fail", "{}");
  ASSERT_FALSE(result.ok());
  std::string message = result.status().ToString();
  EXPECT_THAT(message, HasSubstr("Fail"));
  EXPECT_THAT(message, HasSubstr("HTTP status 403"));
  EXPECT_THAT(message, Not(HasSubstr(std::string(kKey))));
  // The fake printed the key in its output; the error did not take it.
  EXPECT_THAT(Record(), HasSubstr(std::string(kKey)));
}

TEST_F(FakeCurlTest, AProgramThatCannotRunIsAnErrorWithoutTheKey) {
  service_.curl = "/no/such/curl";
  absl::StatusOr<std::string> result = CallApi(service_, "GetAction", "{}");
  ASSERT_FALSE(result.ok());
  EXPECT_THAT(result.status().ToString(), Not(HasSubstr(std::string(kKey))));
}

constexpr std::string_view kActions = R"({
  "action": [
    {"id": {"invocationId": "i", "actionId": "build"},
     "file": [{"name": "libx.a", "uri": "bytestream://b/0"}]},
    {"id": {"actionId": "dGVzdA"}, "run": "1", "attempt": "1",
     "file": [
       {"name": "test.log", "uri": "bytestream://b/blobs/old/10",
        "hash": "old", "sizeBytes": "10"},
       {"name": "test.outputs/serial.log", "uri": "bytestream://b/blobs/s1/5"}]},
    {"id": {"actionId": "dGVzdDI"}, "run": "1", "attempt": "2",
     "file": [
       {"name": "test.log", "uri": "bytestream://b/blobs/new/20"}]}
  ],
  "nextPageToken": ""
})";

// FindFileUri over the actions of one response.
absl::StatusOr<std::string> Find(std::string_view response,
                                 std::string_view name,
                                 std::optional<int64_t> shard = std::nullopt) {
  ASSIGN_OR_RETURN(ActionPage page, ParseActionPage(response));
  return FindFileUri(page.actions, name, shard);
}

TEST(FindFileUriTest, TheLatestAttemptsFile) {
  EXPECT_THAT(Find(kActions, "test.log"),
              IsOkAndHolds("bytestream://b/blobs/new/20"));
}

TEST(FindFileUriTest, AnUndeclaredOutputByItsPath) {
  EXPECT_THAT(Find(kActions, "test.outputs/serial.log"),
              IsOkAndHolds("bytestream://b/blobs/s1/5"));
}

TEST(FindFileUriTest, AMissingFileNamesTheOnesThereAre) {
  EXPECT_THAT(Find(kActions, "nothing.log"),
              StatusIs(absl::StatusCode::kNotFound,
                       HasSubstr("libx.a, test.log, test.outputs/serial.log")));
}

TEST(FindFileUriTest, AResponseWithNoActionsIsNotFound) {
  EXPECT_THAT(Find("{}", "test.log"), StatusIs(absl::StatusCode::kNotFound));
}

TEST(FindFileUriTest, TextThatIsNotJsonIsAnError) {
  EXPECT_THAT(Find("{\"action\": [", "test.log"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(Find("not json {", "test.log"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(FindFileUriTest, AMemberNameWithSlashesIsNotAPath) {
  // Names that would spell the path of a file if they were joined with "/".
  EXPECT_THAT(Find(R"({"action":{"action/file":{"file":{}}}})", "test.log"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(
      Find(R"({"action/action":{"file":{"file/file":{"name":"test.log"}}}})",
           "test.log"),
      StatusIs(absl::StatusCode::kNotFound));
}

constexpr std::string_view kShards = R"({"action": [
  {"shard": "1", "run": "1", "attempt": "1",
   "file": [{"name": "test.log", "uri": "u1"}]},
  {"shard": "2", "run": "1", "attempt": "1",
   "file": [{"name": "test.log", "uri": "u2"}]},
  {"shard": "2", "run": "1", "attempt": "2",
   "file": [{"name": "test.log", "uri": "u2b"}]}]})";

TEST(CurlConfigTest, EscapesWhatCurlsConfigQuotes) {
  ASSERT_OK_AND_ASSIGN(std::string config,
                       CurlConfig("https://x/", kKey, "a\\b\"c\nd\re\tf"));
  EXPECT_THAT(config, HasSubstr(R"(data-raw = "a\\b\"c\nd\re\tf")"));
}

TEST(CurlConfigTest, EveryCharacterOfAKeyThatAHeaderCarriesIsAccepted) {
  EXPECT_THAT(CurlConfig("https://x/", "aZ09-_.~+/=", "{}"),
              absl_testing::IsOk());
}

TEST(ParseActionPageTest, NumbersAndLiteralsNeedNoQuotes) {
  ASSERT_OK_AND_ASSIGN(
      ActionPage page,
      ParseActionPage(
          R"({"other": 1.5e3, "list": [1, 2], "action": [{"shard": 3, "run": 2,
          "attempt": 4, "x": true, "y": false, "z": null,
          "file": [{"name": "n", "uri": "u"}]}]})"));
  ASSERT_EQ(page.actions.size(), 1u);
  EXPECT_EQ(page.actions[0].shard, 3);
  EXPECT_EQ(page.actions[0].run, 2);
  EXPECT_EQ(page.actions[0].attempt, 4);
  EXPECT_EQ(page.actions[0].files[0].uri, "u");
}

TEST(ParseActionPageTest, AWordThatIsNoValueIsAnError) {
  EXPECT_THAT(
      ParseActionPage(R"({"a": nope})"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("no value")));
}

TEST(ParseActionPageTest, StringEscapesAreRead) {
  ASSERT_OK_AND_ASSIGN(ActionPage page,
                       ParseActionPage(R"({"action": [{"file": [{"name":
          "a\n\t\r\b\f\u0041\u00e9\\\"\/", "uri": "u"}]}]})"));
  EXPECT_EQ(page.actions[0].files[0].name, "a\n\t\r\b\fA?\\\"/");
}

TEST(ParseActionPageTest, BadStringsAreErrors) {
  for (std::string_view text :
       {R"({"a": "\u12"})", R"({"a": "\u12zz"})", R"("\u12)", R"({"a": "abc\)",
        R"({"a": "abc)"}) {
    EXPECT_THAT(ParseActionPage(text),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << text;
  }
}

TEST(ParseActionPageTest, AValueAtTheEndOfTheTextIsRead) {
  EXPECT_THAT(ParseActionPage(R"("x")"), absl_testing::IsOk());
  EXPECT_THAT(ParseActionPage("5"), absl_testing::IsOk());
  EXPECT_THAT(ParseActionPage("{} true"), absl_testing::IsOk());
}

TEST(ParseActionPageTest, TextThatEndsEarlyOrClosesTooMuchIsAnError) {
  EXPECT_THAT(ParseActionPage(R"({"a":)"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ParseActionPage("]"), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("closing bracket")));
}

TEST(ParseActionPageTest, AnotherTopLevelMemberIsNotTheToken) {
  ASSERT_OK_AND_ASSIGN(ActionPage page,
                       ParseActionPage(R"({"other": "x", "action": []})"));
  EXPECT_EQ(page.next_page_token, "");
}

TEST(FindFileUriTest, ALaterAttemptListedFirstStillWins) {
  EXPECT_THAT(Find(R"({"action": [
      {"attempt": "2", "file": [{"name": "test.log", "uri": "new"}]},
      {"attempt": "1", "file": [{"name": "test.log", "uri": "old"}]}]})",
                   "test.log"),
              IsOkAndHolds("new"));
}

TEST(FindFileUriTest, AShardedTestNeedsAShardAndNamesThem) {
  EXPECT_THAT(Find(kShards, "test.log"),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("shards (1, 2)")));
}

TEST(FindFileUriTest, AShardGivenPicksItsLatestAttempt) {
  EXPECT_THAT(Find(kShards, "test.log", 1), IsOkAndHolds("u1"));
  EXPECT_THAT(Find(kShards, "test.log", 2), IsOkAndHolds("u2b"));
  EXPECT_THAT(Find(kShards, "test.log", 3),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("shard 3")));
}

TEST(ParseActionPageTest, TheNextPageToken) {
  ASSERT_OK_AND_ASSIGN(
      ActionPage page,
      ParseActionPage(R"({"action": [], "nextPageToken": "t2"})"));
  EXPECT_EQ(page.next_page_token, "t2");
  ASSERT_OK_AND_ASSIGN(
      page, ParseActionPage(R"({"action": [{"nextPageToken": "x"}]})"));
  EXPECT_EQ(page.next_page_token, "");
}

TEST_F(FakeCurlTest, FetchesTheFileOfTheLatestAttempt) {
  ASSERT_THAT(WriteStringToFile(directory_ + "/actions.json", kActions),
              absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(std::string contents,
                       FetchTestFile(service_, "inv-1", "//test/qemu:t",
                                     "test.log", std::nullopt));
  // The fake answers GetFile with the request it got.
  EXPECT_THAT(contents, HasSubstr("bytestream://b/blobs/new/20"));
  std::string record = Record();
  EXPECT_THAT(record, HasSubstr("api/v1/GetAction"));
  EXPECT_THAT(record, HasSubstr("api/v1/GetFile"));
  EXPECT_THAT(record, HasSubstr("inv-1"));
  EXPECT_THAT(record, HasSubstr("//test/qemu:t"));
}

TEST_F(FakeCurlTest, AKeyThatNeedsQuotingFailsTheCallBeforeCurlRuns) {
  service_.key = "bad key";
  EXPECT_THAT(CallApi(service_, "GetFile", "{}"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_EQ(Record(), "");  // curl never started
}

TEST_F(FakeCurlTest, ACurlThatCannotBeStartedIsReportedByCall) {
  // No descriptor is left for the sockets that RunProgram makes.
  ASSERT_OK_AND_ASSIGN(struct rlimit before,
                       syscalls::getrlimit(RLIMIT_NOFILE));
  struct rlimit none = {.rlim_cur = 0, .rlim_max = before.rlim_max};
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, none), absl_testing::IsOk());
  absl::StatusOr<std::string> result = CallApi(service_, "GetAction", "{}");
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE, before), absl_testing::IsOk());
  EXPECT_THAT(result, StatusIs(absl::StatusCode::kResourceExhausted,
                               HasSubstr("GetAction: curl could not be run")));
}

TEST_F(FakeCurlTest, ACurlKilledBySignalIsReported) {
  EXPECT_THAT(
      CallApi(service_, "Kill", "{}"),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("curl was killed")));
}

TEST_F(FakeCurlTest, CurlNeverSeesSslKeyLogFile) {
  ASSERT_THAT(CallApi(service_, "GetFile", "{\"uri\":\"u\"}"),
              absl_testing::IsOk());
  std::string record = Record();
  EXPECT_THAT(record, HasSubstr("TEST_TMPDIR="));
  EXPECT_THAT(record, Not(HasSubstr("SSLKEYLOGFILE")));
}

TEST_F(FakeCurlTest, QuotesAndBackslashesOfTheArgumentsAreEscapedInTheRequest) {
  ASSERT_THAT(WriteStringToFile(
                  directory_ + "/actions.json",
                  R"({"action": [{"file": [{"name": "t", "uri": "u"}]}]})"),
              absl_testing::IsOk());
  ASSERT_THAT(
      FetchTestFile(service_, R"(i"d\)", R"(//t:"x)", "t", std::nullopt),
      absl_testing::IsOk());
  EXPECT_THAT(Record(), HasSubstr(R"(\"i\\\"d\\\\\")"));
}

TEST_F(FakeCurlTest, AFailedGetActionIsReported) {
  EXPECT_THAT(
      FetchTestFile(service_, "inv", "//t:Fail", "t", std::nullopt),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("GetAction failed")));
}

TEST_F(FakeCurlTest, AGetActionResponseThatIsNotJsonIsReported) {
  ASSERT_THAT(WriteStringToFile(directory_ + "/actions.json", "not json"),
              absl_testing::IsOk());
  EXPECT_THAT(FetchTestFile(service_, "inv", "//t:t", "t", std::nullopt),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST_F(FakeCurlTest, ALaterPagesNewerAttemptOfTheShardWins) {
  ASSERT_THAT(
      WriteStringToFile(
          directory_ + "/actions.json",
          R"({"action": [{"shard": "1", "attempt": "1", "file": [{"name": "test.log", "uri": "u1"}]}],
              "nextPageToken": "p2"})"),
      absl_testing::IsOk());
  ASSERT_THAT(
      WriteStringToFile(
          directory_ + "/actions2.json",
          R"({"action": [{"shard": "1", "attempt": "2", "file": [{"name": "test.log", "uri": "u1b"}]},
                         {"shard": "2", "file": [{"name": "test.log", "uri": "u2"}]}]})"),
      absl_testing::IsOk());
  // Without a shard the last page is read, and the shards named.
  EXPECT_THAT(FetchTestFile(service_, "inv", "//t:t", "test.log", std::nullopt),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("shards (1, 2)")));
  EXPECT_THAT(Record(), HasSubstr(R"(page_token\":\"p2\")"));
  ASSERT_OK_AND_ASSIGN(std::string one,
                       FetchTestFile(service_, "inv", "//t:t", "test.log", 1));
  EXPECT_THAT(one, HasSubstr(R"(\"u1b\")"));
  ASSERT_OK_AND_ASSIGN(std::string two,
                       FetchTestFile(service_, "inv", "//t:t", "test.log", 2));
  EXPECT_THAT(two, HasSubstr(R"(\"u2\")"));
}

TEST_F(FakeCurlTest, ARepeatedPageTokenIsAnError) {
  ASSERT_THAT(WriteStringToFile(directory_ + "/actions.json",
                                R"({"action": [], "nextPageToken": "p2"})"),
              absl_testing::IsOk());
  ASSERT_THAT(WriteStringToFile(directory_ + "/actions2.json",
                                R"({"action": [], "nextPageToken": "p2"})"),
              absl_testing::IsOk());
  EXPECT_THAT(FetchTestFile(service_, "inv", "//t:t", "test.log", std::nullopt),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("repeats")));
}

TEST_F(FakeCurlTest, PagesWithoutEndStopAtTheBound) {
  ASSERT_THAT(WriteStringToFile(directory_ + "/actions.json",
                                R"({"action": [], "nextPageToken": "t"})"),
              absl_testing::IsOk());
  ASSERT_THAT(WriteStringToFile(directory_ + "/actions2.json", "ENDLESS"),
              absl_testing::IsOk());
  EXPECT_THAT(
      FetchTestFile(service_, "inv", "//t:t", "test.log", std::nullopt),
      StatusIs(absl::StatusCode::kResourceExhausted, HasSubstr("100 pages")));
}

TEST_F(FakeCurlTest, TheUsageOfTheDaysIsTheDownloadsCsv) {
  ASSERT_THAT(WriteStringToFile(directory_ + "/usage.csv", "Period,Bytes\n"),
              absl_testing::IsOk());
  EXPECT_THAT(FetchUsage(service_, "2026-12-01", "2026-12-31"),
              IsOkAndHolds("Period,Bytes\n"));
  EXPECT_THAT(Record(), HasSubstr("url = \"https://app.buildbuddy.io/usage/"
                                  "download?start=2026-12-01&end=2026-12-31"));
  EXPECT_THAT(Record(), Not(HasSubstr("data-raw")));
}

TEST_F(FakeCurlTest, AFailedDownloadSaysTheStatusButNotTheKey) {
  service_.usage = "https://app.buildbuddy.io/Fail";
  EXPECT_THAT(FetchUsage(service_, "2026-12-01", "2026-12-31"),
              StatusIs(absl::StatusCode::kInternal,
                       AllOf(HasSubstr("usage"), HasSubstr("HTTP status 403"),
                             Not(HasSubstr(std::string(kKey))))));
}

TEST_F(FakeCurlTest, ADayThatIsNoDayOrAnEndBeforeTheStartCallsNothing) {
  using Days = std::pair<std::string_view, std::string_view>;
  for (auto [start, end] :
       {Days("2026-12-01&x=1", "2026-12-31"), Days("2026-12-01", "today"),
        Days("2026-12-31", "2026-12-01")}) {
    EXPECT_THAT(FetchUsage(service_, start, end),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << start << " " << end;
  }
  EXPECT_EQ(Record(), "");  // curl never started
}

}  // namespace
}  // namespace dcfs
