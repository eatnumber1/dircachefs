// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_SPOOL_PROTOCOL_H_
#define DCFS_TOOLS_AGENTS_SPOOL_PROTOCOL_H_

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/agents/spool.pb.h"

namespace dcfs::spool {

// The request/answer protocol of the merge spool (plan note
// docs/plan/notes/lane-containment-deploy-2026-10-31.md, section 8a): the
// sandbox writes incoming/ID.json and waits for answers/ID.json.

// The largest allowed request text, 4096 bytes (design note section 8a).
constexpr size_t kMaxRequestBytes = 4096;

// The largest allowed answer text, 65536 bytes (design note section 8a: at
// most 64 KiB). ParseAnswer refuses a longer text, and the client reads no
// more than one byte past it.
constexpr size_t kMaxAnswerBytes = 65536;

// The request of incoming/ID.json: the text must be a JSON object of at most
// 4096 bytes with no unknown key, and every field must pass its rule. A
// refusal is InvalidArgument and echoes none of the input; a refusal of a
// field names the field and the rule, and a refusal of the text (its size,
// its object shape, an unknown key, its JSON) names the rule alone.
absl::StatusOr<SpoolRequest> ParseRequest(std::string_view json);

// Validates that request's id, kind, lane, branch and name pass their rules
// (design note section 8a).
absl::Status CheckFields(const SpoolRequest &request);

// The JSON of the request incoming/ID.json for `request`: the fields in the
// proto's order, compact, the empty ones omitted (the name, for the kinds
// without it). The text is the wire format ParseRequest takes.
std::string RequestJson(const SpoolRequest &request);

// The JSON of the answer answers/ID.json for `answer`: the fields in the
// proto's order, compact, the empty ones omitted.
absl::StatusOr<std::string> AnswerJson(const SpoolAnswer &answer);

// The answer of answers/ID.json: the text must be a JSON object of at most
// 65536 bytes with no unknown key, and every field must pass its rule (the
// id is a client id, the verdict granted or refused). A refusal is
// InvalidArgument and echoes none of the input, as ParseRequest's is.
absl::StatusOr<SpoolAnswer> ParseAnswer(std::string_view json);

// Whether `id` is a client id, 1 to 64 digits and '-', as in
// 1730412345123456789-4242-3 (the client's <unix ns>-<pid>-<counter>).
bool IsValidId(std::string_view id);

// Whether the request's id is `stem`, the file name without its extension: a
// request cannot claim another client's answer file. The runner checks it when
// it takes a request (design note section 8a); ParseRequest cannot, since it
// sees the text and not the file.
absl::Status CheckIdMatchesStem(const SpoolRequest &request,
                                std::string_view stem);

// The facts of the repositories the spool's checks read (section 8a,
// "Validation"): the tests fake it.
class RepoView {
 public:
  RepoView() = default;
  RepoView(const RepoView &) = delete;
  RepoView &operator=(const RepoView &) = delete;
  RepoView(RepoView &&) = delete;
  RepoView &operator=(RepoView &&) = delete;
  virtual ~RepoView() = default;
  // Whether lanes/lane-N is a git clone.
  virtual absl::StatusOr<bool> LaneIsClone(int lane) = 0;
  // Whether refs/heads/branch exists in lanes/lane-N.
  virtual absl::StatusOr<bool> LaneHasBranch(int lane,
                                             std::string_view branch) = 0;
  // Whether refs/heads/branch exists in main.
  virtual absl::StatusOr<bool> MainHasBranch(std::string_view branch) = 0;
};

// The spool's checks of the repositories for a request (section 8a,
// "Validation"): the fields' rules run first — the function takes any
// SpoolRequest, and a request whose id, kind, lane, branch or name fails
// them is refused with InvalidArgument before any repository is read — then
// the lane is a clone, the branch exists in it, and for keep_ref, main has
// no keep-NAME yet. A refusal of a repository is FailedPrecondition, naming
// the missing fact; the request names no path, and neither does a refusal,
// which echoes at most 40 bytes of a field.
absl::Status CheckAgainstRepos(const SpoolRequest &request, RepoView &view);

}  // namespace dcfs::spool

#endif  // DCFS_TOOLS_AGENTS_SPOOL_PROTOCOL_H_
