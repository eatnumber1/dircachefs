// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_opencode.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_backend.h"

namespace dcfs::foreman {
namespace {

// Providers a foreman run never spends through opencode, and why (the
// provider table of OPENCODE.local.md, russ's setup; foreman.py's
// FORBIDDEN_PROVIDERS): anthropic and google bill API accounts that are empty
// until 2026-11-07 (russ's brief of 2026-10-24); cloudflare-ai-gateway spends
// russ's prepaid money (russ, 2026-10-23: "we spent money. Switch to the
// other API"); cloudflare-workers-ai is a free pool of 10,000 neurons a day
// (russ, 2026-10-23: "Stay inside the free 10k/day") that only cf_daily.sh
// spends, and foreman has no neuron meter to stay inside it. Sorted by name:
// the config lists them in this order.
constexpr std::array<std::pair<std::string_view, std::string_view>, 4>
    kForbiddenProviders = {{
        {"anthropic", "a paid API account"},
        {"cloudflare-ai-gateway", "prepaid money"},
        {"cloudflare-workers-ai",
         "a free daily pool of neurons that only cf_daily.sh spends; foreman "
         "has no neuron meter"},
        {"google", "a paid API account"},
    }};

// Tools the run may not use, from live probes of opencode 2.1.2 on
// 2026-10-24 (tools/agents/README.md, "OpenCode backend"). `execute` (a
// JavaScript runtime that fetched a web page in a probe) and `task` are
// denied. `skill` and `todowrite` are denied too: left at `ask`, SkillTool
// wraps the rejection as `Unable to load skill ID`, and neither is a tool a
// foreman job needs.
constexpr std::array<std::string_view, 5> kDeniedTools = {
    "task", "execute", "question", "skill", "todowrite"};
constexpr std::array<std::string_view, 4> kReadTools = {"read", "grep", "glob",
                                                        "list"};
// The web tools are allowed to every run (a research job could not fetch a
// source; the claude backend allows WebFetch and WebSearch, russ 2026-10-24,
// tools/agents/README.md). Text fetched from the web is untrusted data.
constexpr std::array<std::string_view, 2> kWebTools = {"webfetch", "websearch"};

// Shell commands that name the Bazel cache are denied to a write run (four
// workers copied a log out of bazel-testlogs;
// docs/rules/process/no-bash-bazel-cache.md): the patterns are bash_guard's
// two subjects, `~/.cache/bazel` and a `bazel-testlogs` component, as the
// substring of a command (opencode's `*` matches any characters,
// https://opencode.ai/docs/permissions/, so `~/.cache/bazel`, `$HOME/...` and
// an absolute path all match). They are the mechanical half of the rule; a
// command that reaches the cache without naming it (`cd ~/.cache && cat
// bazel/x`) is bash_guard's to refuse on the claude backend.
constexpr std::array<std::string_view, 2> kBashCachePatterns = {
    "*.cache/bazel*", "*bazel-testlogs*"};

// Read-only trees a write run may read: Bazel's cache and these source
// trees, including QEMU (russ approved them on 2026-10-25).
constexpr std::array<std::string_view, 8> kExternalTrees = {
    "~/.cache/bazel/**",     "~/Sources/linux/**",    "~/Sources/libfuse/**",
    "~/Sources/mergerfs/**", "~/Sources/liburing/**", "~/Sources/systemd/**",
    "~/Sources/zfs/**",      "~/Sources/qemu/**"};

// The variables that name more config for opencode to load, or that this
// backend sets itself: the inherited ones are dropped. OPENCODE_CONFIG and
// OPENCODE_CONFIG_DIR are the files and directory opencode loads; a run gets
// none of them, and OPENCODE_DISABLE_PROJECT_CONFIG=1 ("Disable project
// configuration and project instruction files", https://opencode.ai/docs/cli/,
// environment variables). The inline OPENCODE_CONFIG_CONTENT is the only
// config left (https://opencode.ai/docs/config/ puts it after the global,
// custom and project files, so its keys win).
constexpr std::array<std::string_view, 5> kOwnedVariables = {
    "OPENCODE_CONFIG", "OPENCODE_CONFIG_DIR", "OPENCODE_CONFIG_CONTENT",
    "OPENCODE_DISABLE_PROJECT_CONFIG", "PWD"};

bool IsModelWordByte(char c, bool allow_dot) {
  return absl::ascii_isalnum(static_cast<unsigned char>(c)) || c == '_' ||
         c == '-' || (allow_dot && c == '.');
}

// provider/model[#variant], as model_chain.py's MODEL_SPEC
// (^[A-Za-z0-9_.-]+/[^\s#]+(#[A-Za-z0-9_-]+)?$) has it, except that the model
// is ASCII and printable: Python's \s also matches Unicode space, which this
// does not try to list, so a byte above 0x7f is refused, and so is a control
// byte, which Quote would copy into the inline JSON.
bool IsModelSpec(std::string_view name) {
  size_t slash = name.find('/');
  if (slash == std::string_view::npos || slash == 0) return false;
  if (!absl::c_all_of(name.substr(0, slash), [](char c) {
        return IsModelWordByte(c, /*allow_dot=*/true);
      })) {
    return false;
  }
  std::string_view rest = name.substr(slash + 1);
  size_t hash = rest.find('#');
  std::string_view model = rest.substr(0, hash);
  if (model.empty() || !absl::c_all_of(model, [](char c) {
        return absl::ascii_isgraph(static_cast<unsigned char>(c));
      })) {
    return false;
  }
  if (hash == std::string_view::npos) return true;
  std::string_view variant = rest.substr(hash + 1);
  return !variant.empty() && absl::c_all_of(variant, [](char c) {
    return IsModelWordByte(c, /*allow_dot=*/false);
  });
}

std::string_view ProviderOf(std::string_view model) {
  return model.substr(0, model.find('/'));
}

// The model the request names, stripped, or why it must not run (foreman.py's
// paid_api_refusal). The provider is compared in lower case, so that a
// spelling that differs only in case does not get past.
absl::StatusOr<std::string> CheckedModel(std::string_view asked) {
  std::string_view name = absl::StripAsciiWhitespace(asked);
  if (!IsModelSpec(name)) {
    return absl::InvalidArgumentError(absl::StrCat(
        "model \"", asked,
        "\" is not provider/model, which the opencode backend needs (for "
        "example opencode-go/claude-haiku-5-5)"));
  }
  std::string provider = absl::AsciiStrToLower(ProviderOf(name));
  for (const auto &[forbidden, why] : kForbiddenProviders) {
    if (provider == forbidden) {
      return absl::InvalidArgumentError(
          absl::StrCat("model ", name, " is on the ", provider, " provider (",
                       why, "), which foreman never spends through opencode"));
    }
  }
  return std::string(name);
}

// `text` as a JSON string. It escapes `"` and `\` only: the caller
// guarantees no control byte, which holds for the fixed names above and for a
// checked model (IsModelSpec accepts only printable ASCII).
std::string Quote(std::string_view text) {
  std::string quoted = "\"";
  for (char c : text) {
    if (c == '"' || c == '\\') quoted.push_back('\\');
    quoted.push_back(c);
  }
  quoted.push_back('"');
  return quoted;
}

std::string Rule(std::string_view tool, std::string_view action) {
  return absl::StrCat(Quote(tool), ":", Quote(action));
}

// An object of `catch_all` for "*" and then `action` for each tree: opencode
// takes the last matching rule (https://opencode.ai/docs/permissions/), so
// the catch-all comes first. The order is why the JSON is written here and
// not printed from a google.protobuf.Struct, whose map has none.
std::string TreeRules(std::string_view catch_all, std::string_view action) {
  std::vector<std::string> rules = {Rule("*", catch_all)};
  for (std::string_view tree : kExternalTrees) {
    rules.push_back(Rule(tree, action));
  }
  return absl::StrCat("{", absl::StrJoin(rules, ","), "}");
}

// Shell commands are allowed except those that name the Bazel cache.
std::string BashRules() {
  std::vector<std::string> rules = {Rule("*", "allow")};
  for (std::string_view pattern : kBashCachePatterns) {
    rules.push_back(Rule(pattern, "deny"));
  }
  return absl::StrCat("{", absl::StrJoin(rules, ","), "}");
}

// OPENCODE_CONFIG_CONTENT: the fixed permissions of a run. A write run may
// edit and run shell commands, and read inside its directory and the approved
// external trees; a read-only run may read anywhere and edit and run nothing.
// `edit` does not constrain bash: this is not a read-only sandbox. A call
// opencode makes by itself, as titling a session, must not reach a refused
// provider (https://opencode.ai/docs/config/): small_model ("a separate model
// for lightweight tasks like title generation") is the run's own without its
// variant, enabled_providers ("an allowlist of providers") is its provider,
// and disabled_providers the refused ones. The schema marks all three
// deprecated with no replacement; CheckExport checks the answer again.
std::string Config(std::string_view model, bool read_only) {
  std::vector<std::string> permission = {Rule("*", "ask")};
  for (std::string_view tool : kReadTools) {
    permission.push_back(Rule(tool, "allow"));
  }
  for (std::string_view tool : kWebTools) {
    permission.push_back(Rule(tool, "allow"));
  }
  for (std::string_view tool : kDeniedTools) {
    permission.push_back(Rule(tool, "deny"));
  }
  if (read_only) {
    permission.push_back(Rule("external_directory", "allow"));
    permission.push_back(Rule("edit", "deny"));
    permission.push_back(Rule("bash", "deny"));
  } else {
    permission.push_back(absl::StrCat(Quote("external_directory"), ":",
                                      TreeRules("deny", "allow")));
    permission.push_back(
        absl::StrCat(Quote("edit"), ":", TreeRules("allow", "deny")));
    permission.push_back(absl::StrCat(Quote("bash"), ":", BashRules()));
  }
  std::vector<std::string> disabled;
  disabled.reserve(kForbiddenProviders.size());
  for (const auto &entry : kForbiddenProviders) {
    disabled.push_back(Quote(entry.first));
  }
  return absl::StrCat(
      "{\"permission\":{", absl::StrJoin(permission, ","),
      "},\"small_model\":", Quote(model.substr(0, model.find('#'))),
      ",\"enabled_providers\":[",
      Quote(absl::AsciiStrToLower(ProviderOf(model))),
      "],\"disabled_providers\":[", absl::StrJoin(disabled, ","), "]}");
}

// The stream's events are objects, one per line. A line is first read into a
// google.protobuf.Struct (JsonStringToMessage, google/protobuf/json/json.h),
// which accepts any object, so that its type and session are known whatever
// shape the rest has; the types the backend reads are then read into their
// messages, with ignore_unknown_fields: only the fields foreman.proto names
// are kept. A line that is not an object is skipped, as foreman.py skips an
// undecodable one.
constexpr google::protobuf::json::ParseOptions kIgnoreUnknown = {
    .ignore_unknown_fields = true};

// Python's json.dumps(value, sort_keys=True): ", " and ": " separators and
// the keys in order. Scalars are printed by protobuf's JSON printer. The
// recursion is as deep as the document, which JsonStringToMessage bounds
// (ParseOptions::kDefaultDepth is 100, json/internal/lexer.h).
// NOLINTNEXTLINE(misc-no-recursion): bounded by the parser's depth limit.
void AppendJson(const google::protobuf::Value &value, std::string &out) {
  switch (value.kind_case()) {
    case google::protobuf::Value::kStructValue: {
      std::map<std::string, const google::protobuf::Value *> sorted;
      for (const auto &[key, member] : value.struct_value().fields()) {
        sorted.emplace(key, &member);
      }
      out.push_back('{');
      bool first = true;
      for (const auto &[key, member] : sorted) {
        if (!first) out.append(", ");
        first = false;
        google::protobuf::Value name;
        name.set_string_value(key);
        AppendJson(name, out);
        out.append(": ");
        AppendJson(*member, out);
      }
      out.push_back('}');
      return;
    }
    case google::protobuf::Value::kListValue: {
      out.push_back('[');
      bool first = true;
      for (const google::protobuf::Value &member :
           value.list_value().values()) {
        if (!first) out.append(", ");
        first = false;
        AppendJson(member, out);
      }
      out.push_back(']');
      return;
    }
    default: {
      std::string json;
      if (google::protobuf::json::MessageToJsonString(value, &json).ok()) {
        out.append(json);
      }
      return;
    }
  }
}

// A tool call that opencode refused. One a "deny" rule stops has the error
// `Permission denied: KEY`, and one that would have asked has `This
// non-interactive run cannot ask the user for permission` (both in
// testdata/opencode_run_refused.jsonl and the probe of 2026-10-24); either is
// a tool_use event with status error. SkillTool's rejection is `Unable to
// load skill ID` (the 2.1.2 binary); skill is denied, so any failed load is a
// refused call.
bool IsDenial(const OpencodeToolState &state) {
  return state.status() == "error" &&
         (state.error().starts_with("Permission denied") ||
          state.error().starts_with("Unable to load skill") ||
          absl::StrContains(state.error(),
                            "cannot ask the user for permission"));
}

std::string DescribeDenial(const OpencodePart &part) {
  google::protobuf::Value input;
  *input.mutable_struct_value() = part.state().input();
  std::string json;
  AppendJson(input, json);
  return absl::StrCat(part.tool().empty() ? "unknown tool" : part.tool(), " ",
                      json);
}

// A text line that is exactly JOB-COMPLETE, padding apart.
bool HasJobCompleteLine(std::string_view text) {
  return absl::c_any_of(absl::StrSplit(text, '\n'), IsJobCompleteLine);
}

}  // namespace

// `opencode run --help` (opencode 2.1.2): --standalone runs a private server
// instead of the background service, so the run reads the
// OPENCODE_CONFIG_CONTENT it is given and the CLI exits when the session is
// idle; --format json prints the events.
absl::StatusOr<TurnCommand> OpencodeBackend::Command(
    const TurnRequest &request) const {
  ASSIGN_OR_RETURN(std::string model, CheckedModel(request.model));
  if (!request.directory.starts_with('/')) {
    return absl::InvalidArgumentError(
        absl::StrCat("the directory of an opencode turn must be absolute: \"",
                     request.directory, "\""));
  }
  TurnCommand command;
  command.program = binary_;
  command.argv = {binary_, "run",     "--standalone", "--format",
                  "json",  "--model", model};
  for (const std::string &entry : request.environment) {
    std::string_view name = std::string_view(entry).substr(0, entry.find('='));
    bool owned = false;
    for (std::string_view own : kOwnedVariables) owned = owned || name == own;
    if (!owned) command.environment.push_back(entry);
  }
  command.environment.emplace_back(absl::StrCat("PWD=", request.directory));
  command.environment.emplace_back(absl::StrCat(
      "OPENCODE_CONFIG_CONTENT=", Config(model, request.read_only)));
  command.environment.emplace_back("OPENCODE_DISABLE_PROJECT_CONFIG=1");
  command.directory = request.directory;
  command.stdin_text = request.prompt;
  return command;
}

namespace {

// The first error event of a turn, as the result says it.
void SetError(const OpencodeEventError &error, TurnResult &result) {
  std::string message =
      error.message().empty() ? "no message" : error.message();
  TurnResult::Error *first = result.mutable_error();
  first->set_description(absl::StrCat(
      "opencode error ", error.type().empty() ? "unknown" : error.type(), ": ",
      message));
  first->set_message(message);
  if (error.has_retry_after_ms()) {
    first->set_retry_after_ms(error.retry_after_ms());
  }
}

// The steps of a turn, summed for its usage. foreman.py reads the counts from
// `opencode session export`, which would be a second child of the role
// (design note, section 8); the stream's step_finish events carry the same
// figures (testdata/opencode_run_ok.jsonl). The recorded streams sometimes end
// without the last step_finish (testdata/opencode_run_no_step_finish.jsonl), so
// the counts are known only when every step that started finished.
constexpr double kMillisecondsPerSecond = 1000;

struct Steps {
  int started = 0;
  int finished = 0;
  // Every finished step named all of its token counts, and its cost.
  bool counted = true;
  bool priced = true;
  int64_t input = 0;
  int64_t output = 0;
  int64_t thinking = 0;
  int64_t cache_read = 0;
  int64_t cache_creation = 0;
  double cost = 0;
  std::optional<int64_t> first_ms;
  std::optional<int64_t> last_ms;
};

void FoldStep(const OpencodeEvent &event, Steps &steps) {
  if (event.has_timestamp()) {
    steps.first_ms =
        std::min(steps.first_ms.value_or(event.timestamp()), event.timestamp());
    steps.last_ms =
        std::max(steps.last_ms.value_or(event.timestamp()), event.timestamp());
  }
  if (event.type() == "step_start") {
    ++steps.started;
    return;
  }
  if (event.type() != "step_finish") return;
  ++steps.finished;
  const OpencodePart &part = event.part();
  const OpencodeTokens &tokens = part.tokens();
  if (tokens.has_input() && tokens.has_output() && tokens.has_reasoning() &&
      tokens.cache().has_read() && tokens.cache().has_write()) {
    steps.input += tokens.input();
    // Reasoning is output: it is part of output_tokens everywhere else.
    steps.output += tokens.output() + tokens.reasoning();
    steps.thinking += tokens.reasoning();
    steps.cache_read += tokens.cache().read();
    steps.cache_creation += tokens.cache().write();
  } else {
    steps.counted = false;
  }
  if (part.has_cost()) {
    steps.cost += part.cost();
  } else {
    steps.priced = false;
  }
}

void SetUsage(const Steps &steps, TurnResult &result) {
  TurnResult::Usage *usage = result.mutable_usage();
  // The timestamps are milliseconds, as foreman.py divides them; a stream with
  // none has the 0 seconds a missing duration is.
  usage->set_duration_s(static_cast<double>(steps.last_ms.value_or(0) -
                                            steps.first_ms.value_or(0)) /
                        kMillisecondsPerSecond);
  if (steps.finished == 0 || steps.finished != steps.started ||
      !steps.counted) {
    return;
  }
  usage->set_input_tokens(steps.input);
  usage->set_output_tokens(steps.output);
  usage->set_thinking_tokens(steps.thinking);
  usage->set_cache_read_tokens(steps.cache_read);
  usage->set_cache_creation_tokens(steps.cache_creation);
  if (steps.priced) usage->set_cost_usd(steps.cost);
}

// Takes one event into the result and the text so far.
void Fold(const OpencodeEvent &event, TurnResult &result, std::string &text) {
  if (event.type() == "text" && !event.part().text().empty()) {
    text.append(event.part().text());
    if (!event.part().text().ends_with('\n')) text.push_back('\n');
  } else if (event.type() == "tool_use" && IsDenial(event.part().state())) {
    result.add_denials(DescribeDenial(event.part()));
  } else if (event.type() == "error" && !result.has_error()) {
    SetError(event.error(), result);
  }
}

// A line of the stream that does not fit OpencodeEvent still says its type. An
// error event whose `error` is a string, or a number, is an error all the
// same, and is not to be taken for a clean turn.
void FoldUntyped(
    const google::protobuf::Map<std::string, google::protobuf::Value> &fields,
    TurnResult &result, Steps &steps) {
  auto type = fields.find("type");
  if (type == fields.end() ||
      type->second.kind_case() != google::protobuf::Value::kStringValue) {
    return;
  }
  // A step_finish that does not fit the message has figures nobody read.
  if (type->second.string_value() == "step_finish") steps.counted = false;
  if (type->second.string_value() != "error" || result.has_error()) return;
  std::string message = "no message";
  auto error = fields.find("error");
  if (error != fields.end() &&
      error->second.kind_case() == google::protobuf::Value::kStringValue &&
      !error->second.string_value().empty()) {
    message = error->second.string_value();
  }
  result.mutable_error()->set_description(
      absl::StrCat("opencode error unknown: ", message));
  result.mutable_error()->set_message(message);
}

}  // namespace

// An error event is {"type": "error", "error": {"type", "message", ...}}
// (testdata/opencode_run_error.jsonl); a provider error also carries status
// and retryAfterMs, which the survey in
// docs/plan/notes/25.90-survey-2026-10-22.md read in the binary.
absl::StatusOr<TurnResult> OpencodeBackend::Read(std::string_view events,
                                                 int exit_code) const {
  TurnResult result;
  std::string text;
  Steps steps;
  for (std::string_view line : absl::StrSplit(events, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    google::protobuf::Struct object;
    if (line.empty() ||
        !google::protobuf::json::JsonStringToMessage(line, &object).ok()) {
      continue;
    }
    const auto &fields = object.fields();
    if (result.session_id().empty() && fields.contains("sessionID") &&
        fields.at("sessionID").kind_case() ==
            google::protobuf::Value::kStringValue) {
      result.set_session_id(fields.at("sessionID").string_value());
    }
    OpencodeEvent event;
    if (google::protobuf::json::JsonStringToMessage(line, &event,
                                                    kIgnoreUnknown)
            .ok()) {
      Fold(event, result, text);
      FoldStep(event, steps);
    } else {
      FoldUntyped(fields, result, steps);
    }
  }
  if (!result.has_error() && exit_code != 0) {
    result.mutable_error()->set_description(
        absl::StrCat("opencode exited with code ", exit_code));
  }
  result.set_ended_cleanly(!result.has_error());
  result.set_job_complete(HasJobCompleteLine(text));
  SetUsage(steps, result);
  result.set_text(std::move(text));
  return result;
}

}  // namespace dcfs::foreman
