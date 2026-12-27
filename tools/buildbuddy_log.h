// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints a file of a remote test (its test.log, or a file of its undeclared
// outputs) from a BuildBuddy invocation, or the organization's usage as the CSV
// of BuildBuddy's Usage page. The API key is the one in the
// `--remote_header` or `--bes_header` option of ~/.bazelrc, read at each run.
// It is sent only to BuildBuddy, in curl's configuration on curl's standard
// input: never in an argument, an environment variable or a file, and never in
// a message (docs/rules/process/keys-stay-on-this-machine.md).
#ifndef DCFS_TOOLS_BUILDBUDDY_LOG_H_
#define DCFS_TOOLS_BUILDBUDDY_LOG_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The value of the x-buildbuddy-api-key header that the text of a bazelrc
// sets with `--remote_header` or `--bes_header`, as `--option=name=value` or
// `--option name=value`, either token possibly quoted. A NotFound error
// (without any value) if none does; the last one wins, as in Bazel.
absl::StatusOr<std::string> ParseApiKey(std::string_view bazelrc);

// curl's configuration (curl -q --config -) for one POST of `body` to `url`, or
// one GET of `url` without a body:
// https only, no redirect, a failing status is an error and the status code
// is written after the body, on a line of its own. An error for a key that
// could not be written into it without quoting.
absl::StatusOr<std::string> CurlConfig(std::string_view url,
                                       std::string_view key,
                                       std::optional<std::string_view> body);

// Where to send the calls and how.
struct BuildBuddy {
  std::string curl;  // the path of the curl program
  std::string key;
  std::string api = "https://app.buildbuddy.io/api/v1/";
  // What the Usage page's download button gets.
  std::string usage = "https://app.buildbuddy.io/usage/download";
  // The environment curl runs in, less SSLKEYLOGFILE (CallApi drops it, so
  // that curl cannot write the session's TLS secrets to a file).
  absl::flat_hash_map<std::string, std::string> environment = {};
};

// One call of the API (a POST of `request`, a JSON text, to api + `call`),
// once: the response body. An error names the call and curl's exit code and
// the HTTP status; it never holds the key.
absl::StatusOr<std::string> CallApi(const BuildBuddy &service,
                                    std::string_view call,
                                    std::string_view request);

// A file of an action of a GetAction response.
struct FileEntry {
  std::string name;
  std::string uri;
};

// What a GetAction response says of one action; `shard`, `run` and `attempt`
// are only set for a test action (proto/api/v1/action.proto, `Action`).
struct ActionEntry {
  int64_t shard = 0;
  int64_t run = 0;
  int64_t attempt = 0;
  std::vector<FileEntry> files;
};

// One page of a GetAction response (https://www.buildbuddy.io/docs/
// enterprise-api, "GetAction"): the `action` list and `nextPageToken`, which
// is empty at the last page (GetActionResponse.next_page_token).
struct ActionPage {
  std::vector<ActionEntry> actions;
  std::string next_page_token;
};

// The page that a GetAction response says; InvalidArgument if it is not JSON.
absl::StatusOr<ActionPage> ParseActionPage(std::string_view response);

// The uri of the file `name` of the latest run and attempt of the test. A
// sharded test has a file per shard: with `shard` the one of that shard;
// without it, an error naming the shards if more than one has the file.
// NotFound, naming the files there are, if none does.
absl::StatusOr<std::string> FindFileUri(const std::vector<ActionEntry> &actions,
                                        std::string_view name,
                                        std::optional<int64_t> shard);

// The contents of `file` of the test `label` of `invocation`: GetAction, page
// after page to the last, then GetFile.
absl::StatusOr<std::string> FetchTestFile(const BuildBuddy &service,
                                          std::string_view invocation,
                                          std::string_view label,
                                          std::string_view file,
                                          std::optional<int64_t> shard);

// The CSV of the usage from the day `start` to the day `end`, each a
// YYYY-MM-DD. InvalidArgument, before any call, for another text or for an
// `end` before `start`.
absl::StatusOr<std::string> FetchUsage(const BuildBuddy &service,
                                       std::string_view start,
                                       std::string_view end);

}  // namespace dcfs

#endif  // DCFS_TOOLS_BUILDBUDDY_LOG_H_
