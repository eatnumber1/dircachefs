// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/spool_protocol.h"

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/spool.pb.h"

namespace dcfs::spool {
namespace {

// The longest id (spool_protocol.cc kMaxIdBytes), 64 bytes.
constexpr size_t kIdLimit = 64;

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;

// The id of the request and answer the tests use, in the client's
// <unix ns>-<pid>-<counter> shape (plan note
// docs/plan/notes/lane-containment-deploy-2026-10-31.md, section 8a).
constexpr std::string_view kId = "1730412345123456789-4242-3";

// The limits of section 8a, at the boundaries the tests turn on: the
// request's size in bytes, the branch's length, the name's length.
constexpr size_t kMaxRequestBytes = 4096;
constexpr size_t kMaxBranchChars = 100;
constexpr size_t kMaxNameChars = 60;
// The size limit of the answer's text, in bytes (design note section
// 8a: at most 64 KiB).
constexpr size_t kMaxAnswerBytes = 65536;

// The request as the sandbox writes it: the fields in the proto's order,
// compact, and the name only when it is set.
std::string RequestJsonText(std::string_view id, std::string_view kind,
                            std::string_view lane, std::string_view branch,
                            std::string_view name = "") {
  std::string json =
      absl::StrCat(R"({"id":")", id, R"(","kind":")", kind, R"(","lane":")",
                   lane, R"(","branch":")", branch, "\"");
  if (!name.empty()) {
    json += absl::StrCat(R"(,"name":")", name, "\"");
  }
  return json + "}";
}

// A request that passes the field rules and whose JSON is exactly `size`
// bytes: JSON allows trailing white space, which carries the padding (the limit
// is measured in bytes, section 8a: at most 4 KiB).
std::string RequestOfExactSize(size_t size) {
  std::string json = R"({"id":"1-1-1","kind":"check","lane":"1","branch":"b"})";
  json.append(size - json.size(), ' ');
  return json;
}

SpoolRequest MakeRequest(std::string_view id, std::string_view kind,
                         std::string_view lane, std::string_view branch,
                         std::string_view name = "") {
  SpoolRequest request;
  request.set_id(id);
  request.set_kind(kind);
  request.set_lane(lane);
  request.set_branch(branch);
  request.set_name(name);
  return request;
}

// The parsed request must carry exactly the fields the sandbox wrote. A proto
// message has no ==, so the round-trip is a per-field equality.
void ExpectRequest(const absl::StatusOr<SpoolRequest> &parsed,
                   std::string_view id, std::string_view kind,
                   std::string_view lane, std::string_view branch,
                   std::string_view name) {
  ASSERT_THAT(parsed, IsOk());
  const SpoolRequest &request = *parsed;
  EXPECT_EQ(request.id(), std::string(id));
  EXPECT_EQ(request.kind(), std::string(kind));
  EXPECT_EQ(request.lane(), std::string(lane));
  EXPECT_EQ(request.branch(), std::string(branch));
  EXPECT_EQ(request.name(), std::string(name));
}

// One refusal of ParseRequest: the minimal bad input and the message the
// refusal must give, naming the field and the rule.
struct ParseRefusal {
  std::string json;
  std::string message;
};

// Every refusal of ParseRequest, table-driven: each case varies one field of
// a request that otherwise passes the rules, at the boundary where the rule
// turns.
TEST(SpoolProtocolTest, ParseRequestRefusals) {
  ParseRefusal refusals[] = {
      // The size limit, in bytes (section 8a: at most 4 KiB).
      {.json = RequestOfExactSize(kMaxRequestBytes + 1),
       .message = "the request text must be at most 4096 bytes"},
      // Not a JSON object.
      {.json = "[1, 2, 3]", .message = "the request must be a JSON object"},
      {.json = R"("a string")", .message = "the request must be a JSON object"},
      {.json = "42", .message = "the request must be a JSON object"},
      {.json = "", .message = "the request must be a JSON object"},
      {.json = "garbage", .message = "the request must be a JSON object"},
      // An unknown key, short and long: the refusal names the rule, not the
      // key (a refusal echoes none of the input).
      {.json =
           R"({"id":"1-1-1","kind":"check","lane":"1","branch":"b","extra":"x"})",
       .message =
           "the request has an unknown key; its fields are id, kind, lane, "
           "branch and name"},
      {.json =
           R"({"id":"1-1-1","kind":"check","lane":"1","branch":"b","a-key-that-is-much-longer-than-forty-bytes":"x"})",
       .message =
           "the request has an unknown key; its fields are id, kind, lane, "
           "branch and name"},
      // JSON that is an object but not a request.
      {.json = R"({"id":")", .message = "the request is not valid JSON"},
      // JSON the legacy parser accepts and the JSON spec refuses: a
      // duplicate key with the last one winning, an unquoted key, a
      // single-quoted string, a trailing comma and a raw control character
      // inside a string. The legacy mode is off, so each is refused as the
      // JSON it is not.
      {.json =
           R"({"id":"1-1-1","kind":"check","lane":"1","branch":"b","kind":"merge"})",
       .message = "the request is not valid JSON"},
      {.json = R"({id:"1-1-1","kind":"check","lane":"1","branch":"b"})",
       .message = "the request is not valid JSON"},
      {.json = R"({'id':'1-1-1','kind':'check','lane':'1','branch':'b'})",
       .message = "the request is not valid JSON"},
      {.json = R"({"id":"1-1-1","kind":"check","lane":"1","branch":"b",})",
       .message = "the request is not valid JSON"},
      {.json = "{\"id\":\"1-1-1\",\"kind\":\"check\",\"lane\":\"1\","
               "\"branch\":\"a\tb\"}",
       .message = "the request is not valid JSON"},
      // id: digits and '-'.
      {.json = RequestJsonText("", "check", "1", "b"),
       .message = "id must match [0-9-]{1,64}"},
      {.json = RequestJsonText("1-1-x", "check", "1", "b"),
       .message = "id must match [0-9-]{1,64}"},
      {.json = RequestJsonText("1 1", "check", "1", "b"),
       .message = "id must match [0-9-]{1,64}"},
      // id: at most 64 bytes, the stem of the request's file name.
      {.json =
           RequestJsonText(std::string(kIdLimit + 1, '7'), "check", "1", "b"),
       .message = "id must match [0-9-]{1,64}"},
      // kind: the closed set, exact.
      {.json = RequestJsonText(kId, "rebase", "1", "b"),
       .message = "kind must be check, merge or keep_ref"},
      {.json = RequestJsonText(kId, "", "1", "b"),
       .message = "kind must be check, merge or keep_ref"},
      {.json = RequestJsonText(kId, "CHECK", "1", "b"),
       .message = "kind must be check, merge or keep_ref"},
      // lane: 1 to 3 digits, no leading zero unless it is exactly "0".
      {.json = RequestJsonText(kId, "check", "1000", "b"),
       .message = "lane must be 1 to 3 digits with no leading zero"},
      {.json = RequestJsonText(kId, "check", "", "b"),
       .message = "lane must be 1 to 3 digits with no leading zero"},
      {.json = RequestJsonText(kId, "check", "1a", "b"),
       .message = "lane must be 1 to 3 digits with no leading zero"},
      {.json = RequestJsonText(kId, "check", "-1", "b"),
       .message = "lane must be 1 to 3 digits with no leading zero"},
      // lane: no leading zero unless it is exactly "0" (the lane directory
      // is lanes/lane-N: a request spelled 007 is checked as lane-7 while
      // the request still says 007).
      {.json = RequestJsonText(kId, "check", "007", "b"),
       .message = "lane must be 1 to 3 digits with no leading zero"},
      {.json = RequestJsonText(kId, "check", "07", "b"),
       .message = "lane must be 1 to 3 digits with no leading zero"},
      {.json = RequestJsonText(kId, "check", "00", "b"),
       .message = "lane must be 1 to 3 digits with no leading zero"},
      {.json = RequestJsonText(kId, "check", "000", "b"),
       .message = "lane must be 1 to 3 digits with no leading zero"},
      // lane: a JSON string, not a number; the text is valid JSON, so the
      // refusal names the field, not the text.
      {.json = R"({"id":"1-1-1","kind":"check","lane":4,"branch":"b"})",
       .message = "lane must be a JSON string"},
      // A present key that is not a JSON string, null included: protobuf
      // consumes a null without setting the field, so the message's parse
      // alone cannot see it. A key set twice with the later value null is
      // refused too, as the JSON it is not.
      {.json =
           R"({"id":"1-1-1","kind":"check","lane":"1","branch":"b","name":null})",
       .message = "name must be a JSON string"},
      {.json =
           R"({"id":"1-1-1","kind":"merge","lane":"1","branch":"b","name":null})",
       .message = "name must be a JSON string"},
      {.json =
           R"({"id":"1-1-1","kind":"keep_ref","lane":"1","branch":"b","name":null})",
       .message = "name must be a JSON string"},
      {.json = R"({"id":"1-1-1","kind":"check","lane":"1","branch":null})",
       .message = "branch must be a JSON string"},
      {.json = R"({"id":"1-1-1","kind":"check","lane":null,"branch":"b"})",
       .message = "lane must be a JSON string"},
      {.json =
           R"({"id":"1-1-1","kind":"check","lane":"1","branch":"b","branch":null})",
       .message = "the request is not valid JSON"},
      // The name is present only for the keep_ref kind, "" included: proto3
      // cannot tell an empty string from an absent field.
      {.json =
           R"({"id":"1-1-1","kind":"check","lane":"1","branch":"b","name":""})",
       .message = "name is only for the keep_ref kind"},
      {.json =
           R"({"id":"1-1-1","kind":"merge","lane":"1","branch":"b","name":""})",
       .message = "name is only for the keep_ref kind"},
      // branch: [A-Za-z0-9._/-]{1,100}, no leading '-', no "..", not "main".
      {.json = RequestJsonText(kId, "check", "1",
                               std::string(kMaxBranchChars + 1, 'a')),
       .message = "branch must match [A-Za-z0-9._/-]{1,100}"},
      {.json = RequestJsonText(kId, "check", "1", ""),
       .message = "branch must match [A-Za-z0-9._/-]{1,100}"},
      {.json = RequestJsonText(kId, "check", "1", "a b"),
       .message = "branch must match [A-Za-z0-9._/-]{1,100}"},
      {.json = RequestJsonText(kId, "check", "1", "-b"),
       .message = "branch must not start with '-'"},
      {.json = RequestJsonText(kId, "check", "1", "a..b"),
       .message = "branch must not contain \"..\""},
      {.json = RequestJsonText(kId, "check", "1", "main"),
       .message = "branch must not be \"main\""},
      // name: for keep_ref only, [A-Za-z0-9._-]{1,60}, no leading '.' or '-'.
      {.json = RequestJsonText(kId, "keep_ref", "1", "b",
                               std::string(kMaxNameChars + 1, 'a')),
       .message = "name must match [A-Za-z0-9._-]{1,60}"},
      {.json = RequestJsonText(kId, "keep_ref", "1", "b", "a/b"),
       .message = "name must match [A-Za-z0-9._-]{1,60}"},
      {.json = RequestJsonText(kId, "keep_ref", "1", "b", ".hidden"),
       .message = "name must not start with '.' or '-'"},
      {.json = RequestJsonText(kId, "keep_ref", "1", "b", "-dash"),
       .message = "name must not start with '.' or '-'"},
      {.json = RequestJsonText(kId, "keep_ref", "1", "b"),
       .message = "name is required for the keep_ref kind"},
      {.json = RequestJsonText(kId, "check", "1", "b", "x"),
       .message = "name is only for the keep_ref kind"},
  };
  for (const ParseRefusal &refusal : refusals) {
    EXPECT_THAT(ParseRequest(refusal.json),
                StatusIs(absl::StatusCode::kInvalidArgument, refusal.message))
        << refusal.json;
  }
}

// The boundaries the refusals turn on, accepted: 4096 bytes, a 3-digit lane,
// the lane 0, a 100-character branch, a 60-character name.
TEST(SpoolProtocolTest, ParseRequestAcceptsTheBoundaries) {
  EXPECT_THAT(ParseRequest(RequestOfExactSize(kMaxRequestBytes)), IsOk());
  EXPECT_THAT(ParseRequest(RequestJsonText(kId, "check", "999", "b")), IsOk());
  EXPECT_THAT(ParseRequest(RequestJsonText(kId, "check", "0", "b")), IsOk());
  EXPECT_THAT(ParseRequest(RequestJsonText(kId, "check", "7", "b")), IsOk());
  EXPECT_THAT(ParseRequest(RequestJsonText(kId, "check", "1",
                                           std::string(kMaxBranchChars, 'a'))),
              IsOk());
  EXPECT_THAT(ParseRequest(RequestJsonText(kId, "keep_ref", "1", "b",
                                           std::string(kMaxNameChars, 'a'))),
              IsOk());
}

// Each kind parses to the exact field values the sandbox wrote.
TEST(SpoolProtocolTest, ParseRequestRoundTripsEachKind) {
  ExpectRequest(ParseRequest(RequestJsonText(kId, "check", "4", "feature/x")),
                kId, "check", "4", "feature/x", "");
  ExpectRequest(ParseRequest(RequestJsonText(kId, "merge", "4", "feature/x")),
                kId, "merge", "4", "feature/x", "");
  ExpectRequest(ParseRequest(RequestJsonText(kId, "keep_ref", "4", "feature/x",
                                             "refname")),
                kId, "keep_ref", "4", "feature/x", "refname");
}

// The JSON of a request is the JSON of its object: the key order and the
// whitespace are the writer's, not the rule's.
TEST(SpoolProtocolTest, ParseRequestToleratesKeyOrderAndWhitespace) {
  ExpectRequest(ParseRequest(" { \"branch\" : \"b\" ,\n \"id\" : \"1-1-1\" , "
                             "\"lane\" : \"1\" , \"kind\" : \"check\" } "),
                "1-1-1", "check", "1", "b", "");
}

// The JSON of a request is the JSON of its object: the fields in the proto's
// order, compact, and the name only when it is set.
TEST(SpoolProtocolTest, RequestJsonOfARequest) {
  EXPECT_EQ(
      RequestJson(MakeRequest(kId, "check", "4", "feature/x", "")),
      R"({"id":"1730412345123456789-4242-3","kind":"check","lane":"4","branch":"feature/x"})");
  EXPECT_EQ(
      RequestJson(MakeRequest(kId, "keep_ref", "4", "feature/x", "refname")),
      R"({"id":"1730412345123456789-4242-3","kind":"keep_ref","lane":"4","branch":"feature/x","name":"refname"})");
}

// The request's wire format round-trips: the JSON of a request parses back to
// the fields the sandbox wrote, for every kind.
TEST(SpoolProtocolTest, RequestJsonRoundTripsThroughParseRequest) {
  ExpectRequest(ParseRequest(RequestJson(
                    MakeRequest(kId, "check", "4", "feature/x", ""))),
                kId, "check", "4", "feature/x", "");
  ExpectRequest(ParseRequest(RequestJson(
                    MakeRequest(kId, "merge", "4", "feature/x", ""))),
                kId, "merge", "4", "feature/x", "");
  ExpectRequest(ParseRequest(RequestJson(
                    MakeRequest(kId, "keep_ref", "4", "feature/x", "refname"))),
                kId, "keep_ref", "4", "feature/x", "refname");
}

// The answer is a wire format: its bytes are exact. The empty reason and
// output_tail are omitted, as proto3 JSON omits the default value of a field
// without presence.
TEST(SpoolProtocolTest, AnswerJsonOfAGrantedAnswer) {
  SpoolAnswer answer;
  answer.set_id(kId);
  answer.set_verdict("granted");
  absl::StatusOr<std::string> json = AnswerJson(answer);
  ASSERT_THAT(json, IsOk());
  EXPECT_EQ(*json,
            "{\"id\":\"1730412345123456789-4242-3\",\"verdict\":\"granted\"}");
}

TEST(SpoolProtocolTest, AnswerJsonOfARefusedAnswer) {
  SpoolAnswer answer;
  answer.set_id(kId);
  answer.set_verdict("refused");
  answer.set_reason("lane-3 is not a clone");
  answer.set_output_tail("fatal: not a git repository");
  absl::StatusOr<std::string> json = AnswerJson(answer);
  ASSERT_THAT(json, IsOk());
  EXPECT_EQ(*json,
            "{\"id\":\"1730412345123456789-4242-3\",\"verdict\":\"refused\","
            "\"reason\":\"lane-3 is not a clone\","
            "\"output_tail\":\"fatal: not a git repository\"}");
}

// The output_tail carries the command's output, which may hold a byte that is
// not valid UTF-8: the pinned protobuf turns each invalid sequence into a
// space, so the answer is still valid JSON (the test pins the bytes, not the
// original).
TEST(SpoolProtocolTest, AnswerJsonOfAnAnswerWithAnInvalidUtf8OutputTail) {
  SpoolAnswer answer;
  answer.set_id(kId);
  answer.set_verdict("refused");
  answer.set_reason("lane-3 is not a clone");
  answer.set_output_tail("a\377b");
  absl::StatusOr<std::string> json = AnswerJson(answer);
  ASSERT_THAT(json, IsOk());
  EXPECT_EQ(*json,
            "{\"id\":\"1730412345123456789-4242-3\",\"verdict\":\"refused\","
            "\"reason\":\"lane-3 is not a clone\",\"output_tail\":\"a b\"}");
}

// The answer as the runner writes it: the fields in the proto's order,
// compact, and the reason and output_tail only when they are set.
std::string AnswerJsonText(std::string_view id, std::string_view verdict,
                           std::string_view reason = "",
                           std::string_view output_tail = "") {
  std::string json =
      absl::StrCat(R"({"id":")", id, R"(","verdict":")", verdict, "\"");
  if (!reason.empty()) {
    json += absl::StrCat(R"(,"reason":")", reason, "\"");
  }
  if (!output_tail.empty()) {
    json += absl::StrCat(R"(,"output_tail":")", output_tail, "\"");
  }
  return json + "}";
}

// An answer that passes the field rules and whose JSON is exactly `size`
// bytes: JSON allows trailing white space, which carries the padding (the
// limit is measured in bytes, design note section 8a: at most 64 KiB).
std::string AnswerOfExactSize(size_t size) {
  std::string json = R"({"id":"1-1-1","verdict":"granted"})";
  json.append(size - json.size(), ' ');
  return json;
}

SpoolAnswer MakeAnswer(std::string_view id, std::string_view verdict,
                       std::string_view reason = "",
                       std::string_view output_tail = "") {
  SpoolAnswer answer;
  answer.set_id(id);
  answer.set_verdict(verdict);
  answer.set_reason(reason);
  answer.set_output_tail(output_tail);
  return answer;
}

// The parsed answer must carry exactly the fields the runner wrote. A proto
// message has no ==, so the round-trip is a per-field equality.
void ExpectAnswer(const absl::StatusOr<SpoolAnswer> &parsed,
                  std::string_view id, std::string_view verdict,
                  std::string_view reason, std::string_view output_tail) {
  ASSERT_THAT(parsed, IsOk());
  const SpoolAnswer &answer = *parsed;
  EXPECT_EQ(answer.id(), std::string(id));
  EXPECT_EQ(answer.verdict(), std::string(verdict));
  EXPECT_EQ(answer.reason(), std::string(reason));
  EXPECT_EQ(answer.output_tail(), std::string(output_tail));
}

// One refusal of ParseAnswer: the minimal bad input and the message the
// refusal must give, naming the field and the rule.
struct AnswerRefusal {
  std::string json;
  std::string message;
};

// Every refusal of ParseAnswer, table-driven: each case varies one field of
// an answer that otherwise passes the rules, at the boundary where the rule
// turns. The checks run in the request's order (the size, the object shape,
// the keys, the fields), so a refusal of a later rule needs the earlier ones
// to pass.
TEST(SpoolProtocolTest, ParseAnswerRefusals) {
  AnswerRefusal refusals[] = {
      // The size limit, in bytes (design note section 8a: at most 64 KiB).
      {.json = AnswerOfExactSize(kMaxAnswerBytes + 1),
       .message = "the answer text must be at most 65536 bytes"},
      // Not a JSON object.
      {.json = "[1, 2, 3]", .message = "the answer must be a JSON object"},
      {.json = R"("a string")", .message = "the answer must be a JSON object"},
      {.json = "42", .message = "the answer must be a JSON object"},
      {.json = "", .message = "the answer must be a JSON object"},
      {.json = "garbage", .message = "the answer must be a JSON object"},
      // An unknown key, short and long: the refusal names the rule, not the
      // key (a refusal echoes none of the input).
      {.json = R"({"id":"1-1-1","verdict":"granted","extra":"x"})",
       .message =
           "the answer has an unknown key; its fields are id, verdict, reason "
           "and output_tail"},
      {.json =
           R"({"id":"1-1-1","verdict":"granted","a-key-that-is-much-longer-than-forty-bytes":"x"})",
       .message =
           "the answer has an unknown key; its fields are id, verdict, reason "
           "and output_tail"},
      // JSON that is an object but not an answer.
      {.json = R"({"id":)", .message = "the answer is not valid JSON"},
      // JSON the legacy parser accepts and the JSON spec refuses: a
      // duplicate key with the last one winning, an unquoted key, a
      // single-quoted string, a trailing comma and a raw control character
      // inside a string. The legacy mode is off, so each is refused as the
      // JSON it is not.
      {.json = R"({"id":"1-1-1","verdict":"granted","id":"2-2-2"})",
       .message = "the answer is not valid JSON"},
      {.json = R"({id:"1-1-1","verdict":"granted"})",
       .message = "the answer is not valid JSON"},
      {.json = R"({'id':'1-1-1','verdict':'granted'})",
       .message = "the answer is not valid JSON"},
      {.json = R"({"id":"1-1-1","verdict":"granted",})",
       .message = "the answer is not valid JSON"},
      {.json = "{\"id\":\"1-1-1\",\"verdict\":\"gra\tnted\"}",
       .message = "the answer is not valid JSON"},
      // A present key that is not a JSON string, null included: protobuf
      // consumes a null without setting the field, so the message's parse
      // alone cannot see it.
      {.json = R"({"id":4,"verdict":"granted"})",
       .message = "id must be a JSON string"},
      {.json = R"({"id":"1-1-1","verdict":4})",
       .message = "verdict must be a JSON string"},
      {.json = R"({"id":"1-1-1","verdict":"granted","reason":null})",
       .message = "reason must be a JSON string"},
      {.json = R"({"id":"1-1-1","verdict":"granted","output_tail":null})",
       .message = "output_tail must be a JSON string"},
      // id: digits and '-', at most 64 bytes.
      {.json = AnswerJsonText("", "granted"),
       .message = "id must match [0-9-]{1,64}"},
      {.json = AnswerJsonText("1-1-x", "granted"),
       .message = "id must match [0-9-]{1,64}"},
      {.json = AnswerJsonText(std::string(kIdLimit + 1, '7'), "granted"),
       .message = "id must match [0-9-]{1,64}"},
      // verdict: the closed set, exact.
      {.json = AnswerJsonText(kId, ""),
       .message = "verdict must be granted or refused"},
      {.json = AnswerJsonText(kId, "GRANTED"),
       .message = "verdict must be granted or refused"},
      {.json = AnswerJsonText(kId, "maybe"),
       .message = "verdict must be granted or refused"},
  };
  for (const AnswerRefusal &refusal : refusals) {
    EXPECT_THAT(ParseAnswer(refusal.json),
                StatusIs(absl::StatusCode::kInvalidArgument, refusal.message))
        << refusal.json;
  }
}

// The boundaries the refusals turn on, accepted: 65536 bytes, a 64-byte id,
// and a refused answer that carries its reason and its output tail.
TEST(SpoolProtocolTest, ParseAnswerAcceptsTheBoundaries) {
  EXPECT_THAT(ParseAnswer(AnswerOfExactSize(kMaxAnswerBytes)), IsOk());
  EXPECT_THAT(
      ParseAnswer(AnswerJsonText(std::string(kIdLimit, '7'), "granted")),
      IsOk());
  EXPECT_THAT(
      ParseAnswer(AnswerJsonText(kId, "refused", "lane-3 is not a clone",
                                 "fatal: not a git repository")),
      IsOk());
}

// The answer's wire format round-trips: the JSON of an answer parses back to
// the fields the runner wrote, for a granted and a refused answer.
TEST(SpoolProtocolTest, ParseAnswerRoundTripsThroughAnswerJson) {
  absl::StatusOr<std::string> granted =
      AnswerJson(MakeAnswer(kId, "granted", "", ""));
  ASSERT_THAT(granted, IsOk());
  ExpectAnswer(ParseAnswer(*granted), kId, "granted", "", "");
  absl::StatusOr<std::string> refused = AnswerJson(MakeAnswer(
      kId, "refused", "lane-3 is not a clone", "fatal: not a git repository"));
  ASSERT_THAT(refused, IsOk());
  ExpectAnswer(ParseAnswer(*refused), kId, "refused", "lane-3 is not a clone",
               "fatal: not a git repository");
}

// The JSON of an answer is the JSON of its object: the key order and the
// whitespace are the writer's, not the rule's.
TEST(SpoolProtocolTest, ParseAnswerToleratesKeyOrderAndWhitespace) {
  ExpectAnswer(
      ParseAnswer(" { \"verdict\" : \"granted\" ,\n \"id\" : \"1-1-1\" } "),
      "1-1-1", "granted", "", "");
}

// The client's id: digits and '-', as in 1730412345123456789-4242-3.
TEST(SpoolProtocolTest, IsValidId) {
  std::string_view valid_ids[] = {kId, "1", "1-2-3", "-", "1-2--3", "1-2-3-"};
  for (std::string_view id : valid_ids) {
    EXPECT_TRUE(IsValidId(id)) << id;
  }
  std::string_view invalid_ids[] = {"", "1a", "1 1", "1/2", "1.2"};
  for (std::string_view id : invalid_ids) {
    EXPECT_FALSE(IsValidId(id)) << id;
  }
  // The id is the stem of the request's file name, so it is bounded: 64
  // bytes are accepted, 65 refused.
  std::string id_of_64(kIdLimit, '7');
  EXPECT_TRUE(IsValidId(id_of_64));
  EXPECT_FALSE(IsValidId(id_of_64 + "7"));
}

// The id of a request must be the stem of the file it came from, so a
// request cannot claim another client's answer file: the runner's check
// when it takes a request (the s3b review's follow-up for step 3d).
TEST(SpoolProtocolTest, CheckIdMatchesStem) {
  SpoolRequest request = MakeRequest(kId, "check", "1", "b", "");
  EXPECT_THAT(CheckIdMatchesStem(request, kId), IsOk());
  EXPECT_THAT(CheckIdMatchesStem(request, "1730412345123456789-4242-4"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       ::testing::StrEq("id must be the file's stem")));
  EXPECT_THAT(CheckIdMatchesStem(request, ""),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       ::testing::StrEq("id must be the file's stem")));
}

// The repositories as CheckAgainstRepos sees them: the tests set the three
// answers (a fake, not a mock: plain data, no gmock). The calls are counted,
// so a test can tell whether the repositories were read at all.
struct FakeRepoView : RepoView {
  bool clone = true;
  bool lane_branch = true;
  bool main_branch = false;
  int calls = 0;
  absl::StatusOr<bool> LaneIsClone(int) override {
    calls++;
    return clone;
  }
  absl::StatusOr<bool> LaneHasBranch(int, std::string_view) override {
    calls++;
    return lane_branch;
  }
  absl::StatusOr<bool> MainHasBranch(std::string_view) override {
    calls++;
    return main_branch;
  }
};

// One outcome of CheckAgainstRepos: the kind, the three answers of the
// repositories, and the expected refusal ("" when the check passes).
struct RepoCase {
  std::string_view kind;
  bool clone;
  bool lane_branch;
  bool main_branch;
  std::string message;
};

// Every outcome of the spool's repository checks, in their order: the lane
// is a clone, the branch exists in it, and for keep_ref only, main has no
// keep-NAME yet.
TEST(SpoolProtocolTest, CheckAgainstRepos) {
  RepoCase cases[] = {
      {.kind = "check",
       .clone = true,
       .lane_branch = true,
       .main_branch = false,
       .message = ""},
      // main may have keep-NAME when the kind is not keep_ref.
      {.kind = "check",
       .clone = true,
       .lane_branch = true,
       .main_branch = true,
       .message = ""},
      {.kind = "merge",
       .clone = true,
       .lane_branch = true,
       .main_branch = false,
       .message = ""},
      {.kind = "keep_ref",
       .clone = true,
       .lane_branch = true,
       .main_branch = false,
       .message = ""},
      {.kind = "keep_ref",
       .clone = true,
       .lane_branch = true,
       .main_branch = true,
       .message = "main already has a branch keep-refname"},
      {.kind = "check",
       .clone = false,
       .lane_branch = true,
       .main_branch = false,
       .message = "lane-4 is not a clone"},
      {.kind = "check",
       .clone = true,
       .lane_branch = false,
       .main_branch = false,
       .message = "lane-4 has no branch feature/x"},
  };
  for (const RepoCase &c : cases) {
    FakeRepoView view;
    view.clone = c.clone;
    view.lane_branch = c.lane_branch;
    view.main_branch = c.main_branch;
    SpoolRequest request = MakeRequest(kId, c.kind, "4", "feature/x",
                                       c.kind == "keep_ref" ? "refname" : "");
    if (c.message.empty()) {
      EXPECT_THAT(CheckAgainstRepos(request, view), IsOk()) << c.kind;
    } else {
      EXPECT_THAT(CheckAgainstRepos(request, view),
                  StatusIs(absl::StatusCode::kFailedPrecondition,
                           ::testing::StrEq(c.message)))
          << c.kind;
    }
  }
}

// The lane is checked in CheckAgainstRepos, too (the function takes any
// SpoolRequest, not only one that passed ParseRequest): a lane that is not 1
// to 3 digits is refused, naming the field, before the repositories are read.
TEST(SpoolProtocolTest, CheckAgainstReposRefusesABadLane) {
  FakeRepoView view;
  std::string_view bad_lanes[] = {"",    "x",  "1a", "-1", "1000",
                                  "007", "07", "00", "000"};
  for (std::string_view lane : bad_lanes) {
    SpoolRequest request = MakeRequest(kId, "check", lane, "feature/x", "");
    EXPECT_THAT(
        CheckAgainstRepos(request, view),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 ::testing::StrEq("lane must be 1 to 3 digits with no leading "
                                  "zero")))
        << lane;
  }
}

// CheckAgainstRepos runs the fields' rules at its top (the function takes
// any SpoolRequest, not only one that passed ParseRequest): a branch or a
// name that fails them is refused before the repositories are asked
// anything, which the fake's call count tells.
TEST(SpoolProtocolTest, CheckAgainstReposChecksTheFieldsFirst) {
  FakeRepoView view;
  SpoolRequest leading_dash = MakeRequest(kId, "check", "4", "-x", "");
  EXPECT_THAT(CheckAgainstRepos(leading_dash, view),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       ::testing::StrEq("branch must not start with '-'")));
  EXPECT_EQ(view.calls, 0);
  SpoolRequest control_in_name = MakeRequest(kId, "keep_ref", "4", "b", "a\tb");
  EXPECT_THAT(
      CheckAgainstRepos(control_in_name, view),
      StatusIs(absl::StatusCode::kInvalidArgument,
               ::testing::StrEq("name must match [A-Za-z0-9._-]{1,60}")));
  EXPECT_EQ(view.calls, 0);
  SpoolRequest long_branch =
      MakeRequest(kId, "check", "4", std::string(2 * kMaxBranchChars, 'a'), "");
  EXPECT_THAT(
      CheckAgainstRepos(long_branch, view),
      StatusIs(absl::StatusCode::kInvalidArgument,
               ::testing::StrEq("branch must match [A-Za-z0-9._/-]{1,100}")));
  EXPECT_EQ(view.calls, 0);
}

// A refusal of a repository echoes at most 40 bytes of the field it names:
// the branch and the name passed the fields' rules and are still input from
// the sandbox.
TEST(SpoolProtocolTest, CheckAgainstReposEchoesAtMostFortyBytes) {
  FakeRepoView view;
  view.lane_branch = false;
  SpoolRequest request =
      MakeRequest(kId, "check", "4", std::string(kMaxBranchChars, 'a'), "");
  EXPECT_THAT(CheckAgainstRepos(request, view),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StrEq("lane-4 has no branch " +
                                        std::string(40, 'a'))));
  FakeRepoView keep_view;
  keep_view.main_branch = true;
  SpoolRequest keep =
      MakeRequest(kId, "keep_ref", "4", "b", std::string(kMaxNameChars, 'a'));
  EXPECT_THAT(CheckAgainstRepos(keep, keep_view),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       ::testing::StrEq("main already has a branch keep-" +
                                        std::string(40, 'a'))));
}

// Each class of the branch's alphabet [A-Za-z0-9._/-] is accepted at both of
// its ends, and the byte just outside each end is refused; the name's alphabet
// [A-Za-z0-9._-] is the same without '/'.
TEST(SpoolProtocolTest, TheAlphabetsOfABranchAndOfAName) {
  std::string_view branch_ok = "azAZ09._/-";
  for (char c : branch_ok) {
    std::string branch = absl::StrCat("b", std::string(1, c));
    EXPECT_THAT(ParseRequest(RequestJsonText(kId, "check", "1", branch)),
                IsOk())
        << branch;
  }
  std::string_view name_ok = "azAZ09._-";
  for (char c : name_ok) {
    std::string name = absl::StrCat("n", std::string(1, c));
    EXPECT_THAT(ParseRequest(RequestJsonText(kId, "keep_ref", "1", "b", name)),
                IsOk())
        << name;
  }
  // The bytes next to the ends of the ranges, and a space.
  std::string_view outside = "`{@[:  ";
  for (char c : outside) {
    std::string branch = absl::StrCat("b", std::string(1, c));
    EXPECT_THAT(ParseRequest(RequestJsonText(kId, "check", "1", branch)),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << branch;
    std::string name = absl::StrCat("n", std::string(1, c));
    EXPECT_THAT(ParseRequest(RequestJsonText(kId, "keep_ref", "1", "b", name)),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << name;
  }
  // '/' is a branch byte and not a name byte.
  EXPECT_THAT(ParseRequest(RequestJsonText(kId, "keep_ref", "1", "b", "n/")),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// JSON white space (RFC 8259: space, tab, line feed, carriage return) may
// come before the object.
TEST(SpoolProtocolTest, EachKindOfWhiteSpaceMayPrecedeTheObject) {
  for (std::string_view space : {" ", "\t", "\n", "\r"}) {
    EXPECT_THAT(ParseRequest(absl::StrCat(
                    space, RequestJsonText(kId, "check", "1", "b"))),
                IsOk());
  }
}

// CheckAgainstRepos takes any SpoolRequest: a name on a kind that has none is
// refused before the repositories are read.
TEST(SpoolProtocolTest, CheckAgainstReposRefusesANameOnAKindWithoutOne) {
  FakeRepoView view;
  SpoolRequest request = MakeRequest(kId, "check", "4", "b", "n");
  EXPECT_THAT(CheckAgainstRepos(request, view),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       ::testing::StrEq("name is only for the keep_ref kind")));
  EXPECT_EQ(view.calls, 0);
}

// A RepoView is used through its base (the runner holds one), so its
// destructor is virtual: destroying a FakeRepoView through the base is
// well defined.
TEST(SpoolProtocolTest, ARepoViewIsDestroyedThroughItsBase) {
  std::unique_ptr<RepoView> view = std::make_unique<FakeRepoView>();
  EXPECT_THAT(view->LaneIsClone(1), IsOkAndHolds(true));
}

}  // namespace
}  // namespace dcfs::spool
