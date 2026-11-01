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

// The size limit of the request's text, in bytes (section 8a: at most 4 KiB).
constexpr size_t kMaxRequestBytes = 4096;
// The length limits of the branch and the name, in characters (section 8a).
constexpr size_t kMaxBranchChars = 100;
constexpr size_t kMaxNameChars = 60;
// The most digits a lane may have (section 8a: 1 to 3 digits).
constexpr size_t kMaxLaneDigits = 3;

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

// Whether `lane` is 1 to 3 digits (section 8a).
bool IsLaneNumber(std::string_view lane) {
  if (lane.empty() || lane.size() > kMaxLaneDigits) return false;
  return absl::c_all_of(lane, [](char c) { return c >= '0' && c <= '9'; });
}

// The known field of `json` that is not a JSON string, in the request's
// field order, or the empty view when `json` is not a valid object or no
// known field is wrong: a parse into a Struct, which takes any object, tells
// a known field of the wrong kind from a syntax error (section 8a: every
// field is a string).
std::string_view WrongTypedField(std::string_view json) {
  google::protobuf::Struct object;
  if (google::protobuf::json::JsonStringToMessage(json, &object,
                                                  JsonParseOptions())
          .ok()) {
    for (std::string_view field : {"id", "kind", "lane", "branch", "name"}) {
      auto it = object.fields().find(std::string(field));
      if (it != object.fields().end() &&
          it->second.kind_case() != google::protobuf::Value::kStringValue) {
        return field;
      }
    }
  }
  return {};
}

// The branch's rules (section 8a): [A-Za-z0-9._/-]{1,100}, no leading '-',
// no "..", not "main".
absl::Status CheckBranch(std::string_view branch) {
  if (branch.empty() || branch.size() > kMaxBranchChars) {
    return InvalidArgumentErrorBuilder()
           << "branch must match [A-Za-z0-9._/-]{1,100}";
  }
  for (char c : branch) {
    if (!IsBranchChar(c)) {
      return InvalidArgumentErrorBuilder()
             << "branch must match [A-Za-z0-9._/-]{1,100}";
    }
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
  if (name.size() > kMaxNameChars) {
    return InvalidArgumentErrorBuilder()
           << "name must match [A-Za-z0-9._-]{1,60}";
  }
  for (char c : name) {
    if (!IsNameChar(c)) {
      return InvalidArgumentErrorBuilder()
             << "name must match [A-Za-z0-9._-]{1,60}";
    }
  }
  if (name.starts_with('.') || name.starts_with('-')) {
    return InvalidArgumentErrorBuilder()
           << "name must not start with '.' or '-'";
  }
  return absl::OkStatus();
}

}  // namespace

bool IsValidId(std::string_view id) {
  if (id.empty()) return false;
  return absl::c_all_of(
      id, [](char c) { return (c >= '0' && c <= '9') || c == '-'; });
}

absl::StatusOr<SpoolRequest> ParseRequest(std::string_view json) {
  if (json.size() > kMaxRequestBytes) {
    return InvalidArgumentErrorBuilder()
           << "the request text must be at most 4096 bytes";
  }
  // A request is a JSON object: its first non-whitespace byte is '{'.
  size_t first = FirstNonSpace(json);
  if (first == json.size() || json[first] != '{') {
    return InvalidArgumentErrorBuilder() << "the request must be a JSON object";
  }
  SpoolRequest request;
  absl::Status parse = google::protobuf::json::JsonStringToMessage(
      json, &request, JsonParseOptions());
  if (!parse.ok()) {
    // The strict parse refused it: re-parse, ignoring unknown fields, on a
    // fresh message. The lenient parse succeeds only when the refusal was an
    // unknown key (a wording-robust test, no matching of the error text).
    google::protobuf::json::ParseOptions lenient = JsonParseOptions();
    lenient.ignore_unknown_fields = true;
    SpoolRequest probe;
    if (google::protobuf::json::JsonStringToMessage(json, &probe, lenient)
            .ok()) {
      return InvalidArgumentErrorBuilder()
             << "the request has an unknown key; its fields are id, kind, "
                "lane, branch and name";
    }
    // The strict and the lenient parses both refused it: the text is a valid
    // object with a known field of the wrong kind, or it is not valid JSON.
    // WrongTypedField tells the two apart and names the field.
    std::string_view field = WrongTypedField(json);
    if (!field.empty()) {
      return InvalidArgumentErrorBuilder() << field << " must be a JSON string";
    }
    return InvalidArgumentErrorBuilder() << "the request is not valid JSON";
  }
  if (!IsValidId(request.id())) {
    return InvalidArgumentErrorBuilder() << "id must be digits and '-'";
  }
  if (request.kind() != "check" && request.kind() != "merge" &&
      request.kind() != "keep_ref") {
    return InvalidArgumentErrorBuilder()
           << "kind must be check, merge or keep_ref";
  }
  if (!IsLaneNumber(request.lane())) {
    return InvalidArgumentErrorBuilder() << "lane must be 1 to 3 digits";
  }
  RETURN_IF_ERROR(CheckBranch(request.branch()));
  RETURN_IF_ERROR(CheckName(request.name(), request.kind() == "keep_ref"));
  return request;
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

absl::Status CheckAgainstRepos(const SpoolRequest &request, RepoView &view) {
  // The request may not have passed ParseRequest (the function takes any
  // SpoolRequest): the lane is checked here, too. The SimpleAtoi converts
  // the lane to the int the RepoView takes, and a lane that is not digits
  // fails it; IsLaneNumber refuses the rest, so the order of the two does
  // not change what is refused.
  int lane = 0;
  if (!absl::SimpleAtoi(request.lane(), &lane) ||
      !IsLaneNumber(request.lane())) {
    return InvalidArgumentErrorBuilder() << "lane must be 1 to 3 digits";
  }
  if (!view.LaneIsClone(lane)) {
    return FailedPreconditionErrorBuilder()
           << "lane-" << request.lane() << " is not a clone";
  }
  if (!view.LaneHasBranch(lane, request.branch())) {
    return FailedPreconditionErrorBuilder()
           << "lane-" << request.lane() << " has no branch "
           << request.branch();
  }
  if (request.kind() == "keep_ref" &&
      view.MainHasBranch(absl::StrCat("keep-", request.name()))) {
    return FailedPreconditionErrorBuilder()
           << "main already has a branch keep-" << request.name();
  }
  return absl::OkStatus();
}

}  // namespace dcfs::spool
