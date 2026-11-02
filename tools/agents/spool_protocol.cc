// SPDX-License-Identifier: MIT
#include "tools/agents/spool_protocol.h"

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/status.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "tools/agents/spool.pb.h"

namespace dcfs::spool {
namespace {

// The size limit of the answer's text, in bytes (design note section 8a: at
// most 64 KiB). It bounds what ParseAnswer accepts; the client has read the
// whole file by then.
constexpr size_t kMaxAnswerBytes = 65536;
// The length limits of the branch and the name, in characters (section 8a).
constexpr size_t kMaxBranchChars = 100;
constexpr size_t kMaxNameChars = 60;
// The most digits a lane may have (section 8a: 1 to 3 digits).
constexpr size_t kMaxLaneDigits = 3;
// The longest id: it is the stem of a file name (255 bytes at most), and the
// client's <unix ns>-<pid>-<counter> is about 40.
constexpr size_t kMaxIdBytes = 64;

// The parse options of the spool's JSON: the legacy nonconformant behaviors
// are off, as json.h of the pinned protobuf recommends for new code (json.h
// 26-30). The legacy parser accepts what the JSON spec refuses — duplicate
// keys with the last one winning, unquoted keys, single-quoted strings,
// trailing commas and raw control characters inside strings — and the
// request's text is well-formed JSON and nothing else.
google::protobuf::json::ParseOptions JsonParseOptions() {
  google::protobuf::json::ParseOptions options;
  options.allow_legacy_nonconformant_behavior = false;
  return options;
}

// A byte of the branch's alphabet [A-Za-z0-9._/-] (section 8a).
bool IsBranchChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '/' || c == '-';
}

// A byte of the name's alphabet [A-Za-z0-9._-] (section 8a).
bool IsNameChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
}

// The first byte of `text` that is not JSON whitespace (space, tab, newline,
// carriage return), or the end when there is none.
size_t FirstNonSpace(std::string_view text) {
  size_t i = 0;
  while (i < text.size() && (text[i] == ' ' || text[i] == '\t' ||
                             text[i] == '\n' || text[i] == '\r')) {
    i++;
  }
  return i;
}

// Whether `lane` is 1 to 3 digits with no leading zero unless it is exactly
// "0" (section 8a: the lane directory is lanes/lane-N, so the request's
// spelling is the lane's own).
bool IsLaneNumber(std::string_view lane) {
  if (lane.empty() || lane.size() > kMaxLaneDigits) return false;
  if (!absl::c_all_of(lane, [](char c) { return c >= '0' && c <= '9'; })) {
    return false;
  }
  return lane == "0" || lane[0] != '0';
}

// The known field of `object` whose value is not a JSON string, in the
// request's field order, or the empty view when there is none: a null
// counts, since a null is not a string.
std::string_view WrongTypedField(const google::protobuf::Struct &object) {
  for (std::string_view field : {"id", "kind", "lane", "branch", "name"}) {
    auto it = object.fields().find(std::string(field));
    if (it != object.fields().end() &&
        it->second.kind_case() != google::protobuf::Value::kStringValue) {
      return field;
    }
  }
  return {};
}

// The known field of `object` whose value is not a JSON string, in the
// answer's field order, or the empty view when there is none: a null
// counts, since a null is not a string.
std::string_view WrongTypedAnswerField(const google::protobuf::Struct &object) {
  for (std::string_view field : {"id", "verdict", "reason", "output_tail"}) {
    auto it = object.fields().find(std::string(field));
    if (it != object.fields().end() &&
        it->second.kind_case() != google::protobuf::Value::kStringValue) {
      return field;
    }
  }
  return {};
}

// The branch's rules (section 8a): [A-Za-z0-9._/-]{1,100}, no leading '-',
// no "..", not "main".
absl::Status CheckBranch(std::string_view branch) {
  if (branch.empty() || branch.size() > kMaxBranchChars ||
      !absl::c_all_of(branch, IsBranchChar)) {
    return InvalidArgumentErrorBuilder() << absl::StrCat(
               "branch must match [A-Za-z0-9._/-]{1,", kMaxBranchChars, "}");
  }
  if (branch.starts_with('-')) {
    return InvalidArgumentErrorBuilder() << "branch must not start with '-'";
  }
  if (absl::StrContains(branch, "..")) {
    return InvalidArgumentErrorBuilder() << "branch must not contain \"..\"";
  }
  if (branch == "main") {
    return InvalidArgumentErrorBuilder() << "branch must not be \"main\"";
  }
  return absl::OkStatus();
}

// The name's rules (section 8a): for the keep_ref kind only,
// [A-Za-z0-9._-]{1,60}, no leading '.' or '-'.
absl::Status CheckName(std::string_view name, bool keep_ref) {
  if (!keep_ref) {
    if (!name.empty()) {
      return InvalidArgumentErrorBuilder()
             << "name is only for the keep_ref kind";
    }
    return absl::OkStatus();
  }
  if (name.empty()) {
    return InvalidArgumentErrorBuilder()
           << "name is required for the keep_ref kind";
  }
  if (name.size() > kMaxNameChars || !absl::c_all_of(name, IsNameChar)) {
    return InvalidArgumentErrorBuilder() << absl::StrCat(
               "name must match [A-Za-z0-9._-]{1,", kMaxNameChars, "}");
  }
  if (name.starts_with('.') || name.starts_with('-')) {
    return InvalidArgumentErrorBuilder()
           << "name must not start with '.' or '-'";
  }
  return absl::OkStatus();
}

// The fields' rules of an answer (section 8a): the id is a client id
// (IsValidId) and the verdict is the closed set. There is no rule between the
// fields: a granted answer may carry a reason, and a refused one may not
// carry an output tail; the client prints whatever is there.
absl::Status CheckAnswerFields(const SpoolAnswer &answer) {
  if (!IsValidId(answer.id())) {
    return InvalidArgumentErrorBuilder()
           << absl::StrCat("id must match [0-9-]{1,", kMaxIdBytes, "}");
  }
  if (answer.verdict() != "granted" && answer.verdict() != "refused") {
    return InvalidArgumentErrorBuilder()
           << "verdict must be granted or refused";
  }
  return absl::OkStatus();
}

// The most bytes of a field an error message echoes (the s3b review's
// bound): a refusal of a field names the field and the rule, so the echo of
// the sandbox's input stays short whatever the field carries.
constexpr size_t kMaxEchoBytes = 40;

std::string_view ShortField(std::string_view field) {
  return field.substr(0, kMaxEchoBytes);
}

}  // namespace

absl::Status CheckFields(const SpoolRequest &request) {
  if (!IsValidId(request.id())) {
    return InvalidArgumentErrorBuilder()
           << absl::StrCat("id must match [0-9-]{1,", kMaxIdBytes, "}");
  }
  if (request.kind() != "check" && request.kind() != "merge" &&
      request.kind() != "keep_ref") {
    return InvalidArgumentErrorBuilder()
           << "kind must be check, merge or keep_ref";
  }
  if (!IsLaneNumber(request.lane())) {
    return InvalidArgumentErrorBuilder()
           << absl::StrCat("lane must be 1 to ", kMaxLaneDigits,
                           " digits with no leading zero");
  }
  RETURN_IF_ERROR(CheckBranch(request.branch()));
  RETURN_IF_ERROR(CheckName(request.name(), request.kind() == "keep_ref"));
  return absl::OkStatus();
}

bool IsValidId(std::string_view id) {
  if (id.empty() || id.size() > kMaxIdBytes) return false;
  return absl::c_all_of(
      id, [](char c) { return (c >= '0' && c <= '9') || c == '-'; });
}

absl::Status CheckIdMatchesStem(const SpoolRequest &request,
                                std::string_view stem) {
  if (request.id() != stem) {
    return InvalidArgumentErrorBuilder() << "id must be the file's stem";
  }
  return absl::OkStatus();
}

absl::StatusOr<SpoolRequest> ParseRequest(std::string_view json) {
  if (json.size() > kMaxRequestBytes) {
    return InvalidArgumentErrorBuilder() << absl::StrCat(
               "the request text must be at most ", kMaxRequestBytes, " bytes");
  }
  // A request is a JSON object: its first non-whitespace byte is '{'.
  size_t first = FirstNonSpace(json);
  if (first == json.size() || json[first] != '{') {
    return InvalidArgumentErrorBuilder() << "the request must be a JSON object";
  }
  // The keys' rules over the text, through a Struct, which takes any valid
  // object (section 8a: every field is a JSON string): every present known
  // key holds a string, a null included, and a key set twice with the later
  // value null is refused — the message's parse tolerates that one, since it
  // skips a null before its duplicate check (parser.cc 1243-1253) while the
  // Struct's map refuses every duplicate (parser.cc 767-776). A refusal of
  // the parse is a refusal of the text's JSON; the message names the rule,
  // never protobuf's error, which quotes the key.
  google::protobuf::Struct object;
  absl::Status keys = google::protobuf::json::JsonStringToMessage(
      json, &object, JsonParseOptions());
  if (!keys.ok()) {
    return InvalidArgumentErrorBuilder() << "the request is not valid JSON";
  }
  std::string_view field = WrongTypedField(object);
  if (!field.empty()) {
    return InvalidArgumentErrorBuilder() << field << " must be a JSON string";
  }
  SpoolRequest request;
  absl::Status parse = google::protobuf::json::JsonStringToMessage(
      json, &request, JsonParseOptions());
  if (!parse.ok()) {
    // The keys' pass above parses the same text into a Struct, which takes
    // any key and any value: it refused the malformed texts, the duplicates
    // and the known fields of the wrong kind, and left the unknown key as
    // the only refusal the parse can add.
    return InvalidArgumentErrorBuilder()
           << "the request has an unknown key; its fields are id, kind, "
              "lane, branch and name";
  }
  // The name is present only for the keep_ref kind (section 8a), "" and null
  // included: proto3 cannot tell an empty string from an absent field, so
  // the presence comes from the Struct pass, not from the message.
  if (request.kind() != "keep_ref" && object.fields().contains("name")) {
    return InvalidArgumentErrorBuilder()
           << "name is only for the keep_ref kind";
  }
  RETURN_IF_ERROR(CheckFields(request));
  return request;
}

std::string RequestJson(const SpoolRequest &request) {
  std::string json;
  // The default PrintOptions are compact and omit the empty fields, as the
  // request's wire format wants; the pinned protobuf writes the bytes and
  // turns an invalid UTF-8 sequence into a space, so a non-UTF-8 field still
  // yields valid JSON. The message holds only strings, so the call cannot
  // fail.
  google::protobuf::json::MessageToJsonString(request, &json).IgnoreError();
  return json;
}

absl::StatusOr<std::string> AnswerJson(const SpoolAnswer &answer) {
  std::string json;
  // The default PrintOptions are compact and omit the empty fields, as the
  // answer's wire format wants; the pinned protobuf writes the bytes and turns
  // an invalid UTF-8 sequence into a space, so a non-UTF-8 output_tail still
  // yields valid JSON (the test pins the bytes).
  RETURN_IF_ERROR(google::protobuf::json::MessageToJsonString(answer, &json));
  return json;
}

absl::StatusOr<SpoolAnswer> ParseAnswer(std::string_view json) {
  if (json.size() > kMaxAnswerBytes) {
    return InvalidArgumentErrorBuilder() << absl::StrCat(
               "the answer text must be at most ", kMaxAnswerBytes, " bytes");
  }
  // An answer is a JSON object: its first non-whitespace byte is '{'.
  size_t first = FirstNonSpace(json);
  if (first == json.size() || json[first] != '{') {
    return InvalidArgumentErrorBuilder() << "the answer must be a JSON object";
  }
  // The keys' rules over the text, through a Struct, which takes any valid
  // object (section 8a: every field is a JSON string): the same pass as
  // ParseRequest's, and the same refusals.
  google::protobuf::Struct object;
  absl::Status keys = google::protobuf::json::JsonStringToMessage(
      json, &object, JsonParseOptions());
  if (!keys.ok()) {
    return InvalidArgumentErrorBuilder() << "the answer is not valid JSON";
  }
  std::string_view field = WrongTypedAnswerField(object);
  if (!field.empty()) {
    return InvalidArgumentErrorBuilder() << field << " must be a JSON string";
  }
  SpoolAnswer answer;
  absl::Status parse = google::protobuf::json::JsonStringToMessage(
      json, &answer, JsonParseOptions());
  if (!parse.ok()) {
    // The keys' pass above parses the same text into a Struct, which takes
    // any key and any value: it refused the malformed texts, the duplicates
    // and the known fields of the wrong kind, and left the unknown key as
    // the only refusal the parse can add.
    return InvalidArgumentErrorBuilder()
           << "the answer has an unknown key; its fields are id, verdict, "
              "reason and output_tail";
  }
  RETURN_IF_ERROR(CheckAnswerFields(answer));
  return answer;
}

absl::Status CheckAgainstRepos(const SpoolRequest &request, RepoView &view) {
  // The function takes any SpoolRequest: the fields' rules run first, so no
  // unchecked branch or name reaches a RepoView or an error message.
  RETURN_IF_ERROR(CheckFields(request));
  // The fields' rules leave the lane 1 to 3 digits with no leading zero, so
  // the conversion cannot fail; the int is what the RepoView takes.
  int lane = 0;
  static_cast<void>(absl::SimpleAtoi(request.lane(), &lane));
  if (!view.LaneIsClone(lane)) {
    return FailedPreconditionErrorBuilder()
           << "lane-" << request.lane() << " is not a clone";
  }
  if (!view.LaneHasBranch(lane, request.branch())) {
    return FailedPreconditionErrorBuilder()
           << "lane-" << request.lane() << " has no branch "
           << ShortField(request.branch());
  }
  if (request.kind() == "keep_ref" &&
      view.MainHasBranch(absl::StrCat("keep-", request.name()))) {
    return FailedPreconditionErrorBuilder()
           << "main already has a branch keep-" << ShortField(request.name());
  }
  return absl::OkStatus();
}

}  // namespace dcfs::spool
