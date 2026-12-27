// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/rule_fixes.h"

#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/str_cat.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

struct MatcherFix {
  std::string_view rule;
  std::string_view fix;
  std::string_view rule_file;  // in docs/rules/style
};

// Every matcher of tools/style_matchers, by name.
constexpr MatcherFix kMatcherFixes[] = {
    {.rule = "absent_value_default",
     .fix = "say that the value is absent: fail the test, or return an error "
            "or the optional itself; parse with absl::SimpleAtoi and ask its "
            "answer. A missing value is no 0",
     .rule_file = "failure-handled.md"},
    {.rule = "adl_hook_not_hidden",
     .fix = "define the hook inside its class as a hidden friend (`friend "
            "void swap(T &, T &) {...}`), in the class's namespace; not at "
            "namespace scope, not in another file",
     .rule_file = "adl-hooks-hidden-friends.md"},
    {.rule = "backing_access",
     .fix = "call the Backing* function; a BackingFd is unwrapped only "
            "through BackingAccess, in its holders (bedrock/backing_fd.h)",
     .rule_file = "ownership.md"},
    {.rule = "banned_libc",
     .fix = "parse with absl::SimpleAtoi, SimpleAtod or SimpleHexAtoi for "
            "ato*, strto* and sscanf, and ask the answer; join with "
            "absl::StrCat or StrAppend for strcpy and strcat; split with "
            "absl::StrSplit for strtok",
     .rule_file = "banned-libc-strings.md"},
    {.rule = "banned_std",
     .fix = "use absl::AnyInvocable or absl::FunctionRef for std::function; "
            "for std::unordered_*, std::map and std::set (multi forms too) "
            "absl::flat_hash_map or flat_hash_set unless the order is read, "
            "absl::btree_map or btree_set if it is (flat_hash_map<K, "
            "std::unique_ptr<V>> if values must keep their address, "
            "node_hash_* only if the keys must too; a btree moves its "
            "elements as well); absl::StrCat for std::to_string; "
            "absl::SimpleAtoi or SimpleAtod for std::sto*, which throw and "
            "we build with -fno-exceptions (they differ from the C parses in "
            "a sign, trailing text and overflow: check what the text looks "
            "like); a lambda or absl::bind_front for std::bind; absl::Time "
            "and absl::Duration for std::chrono (never to wait)",
     .rule_file = "banned-std-names.md"},
    {.rule = "capturing_mutating_lambda",
     .fix = "return the value or pass the state as a parameter, instead of "
            "changing a captured variable from a lambda",
     .rule_file = "structural-style-checks.md"},
    {.rule = "char_pointer_string",
     .fix = "use std::string for an owned string and std::string_view for an "
            "unowned one; convert from char * at once at an entry point and "
            "back only at an exit such as bedrock/syscalls.h",
     .rule_file = "no-char-pointer-strings.md"},
    {.rule = "check_in_production",
     .fix = "return a Status (RET_CHECK for an invariant, a static Create "
            "for fallible construction) instead of crashing; a crash needs "
            "russ's review",
     .rule_file = "no-intentional-crashes.md"},
    {.rule = "const_local_value",
     .fix = "drop the const from the local value (const stays on references "
            "and pointers to data owned elsewhere, and on constexpr)",
     .rule_file = "locals-non-const.md"},
    {.rule = "context_not_first",
     .fix = "make the `Context &ctx` the first parameter (the protocol-event "
            "scopes take the recorder first, which is the rule's one "
            "exception)",
     .rule_file = "context-first.md"},
    {.rule = "dcfs_qualified_inside_dcfs",
     .fix = "drop the dcfs:: qualifier inside namespace dcfs, and "
            "bedrock:: inside bedrock",
     .rule_file = "unqualified-dcfs-names.md"},
    {.rule = "door_twin_call",
     .fix = "keep the thin calls of the Backing* layer in step with "
            "tools/thin_syscall_twin_sites.txt",
     .rule_file = "backing-syscalls-only-in-backing.md"},
    {.rule = "exit_after_failed_restore",
     .fix = "let ExitAfterFailedCredentialRestore do nothing but log, flush "
            "the log sinks and _Exit",
     .rule_file = "no-intentional-crashes.md"},
    {.rule = "failure_dropped",
     .fix = "handle the failure: return it, log it with what is lost "
            "(`bedrock::LogIfFailed(call, \"what is lost\")`), or branch on "
            "ok() or its code (a variable that LogIfFailed was given may "
            "then take a default by `.value_or`)",
     .rule_file = "failure-handled.md"},
    {.rule = "flags_outside_main",
     .fix = "define and read flags only in the source file of a program's "
            "main, and pass the value down as a parameter",
     .rule_file = "flags-in-main-only.md"},
    {.rule = "friend_of_testonly",
     .fix = "expose what the test reads as a feature of the class instead of "
            "befriending a testonly name",
     .rule_file = "no-test-peers.md"},
    {.rule = "function_names",
     .fix = "name the function in CamelCase; only the thin syscall wrappers "
            "keep their lower-case libc names",
     .rule_file = "function-names.md"},
    {.rule = "function_pointer",
     .fix = "take an absl::FunctionRef for a callable that is only called "
            "within the call, store an absl::AnyInvocable, and bind a member "
            "with absl::bind_front",
     .rule_file = "no-function-pointers.md"},
    {.rule = "happy_path_nested",
     .fix = "return the error first, so the success path stays unindented",
     .rule_file = "function-shape.md"},
    {.rule = "iterator_pair_algorithm",
     .fix = "call the absl::c_ algorithm that takes the range, as "
            "absl::c_copy(in, out) for std::copy(in.begin(), in.end(), out)",
     .rule_file = "absl-container-algorithms.md"},
    {.rule = "kept_element_address",
     .fix = "a flat_hash_* or btree_* table moves its elements on an "
            "insertion, so keep no address of one. Use absl::flat_hash_map "
            "most of the time and look the element up again; if the value "
            "must keep its address (not the key), use "
            "absl::flat_hash_map<Key, std::unique_ptr<Value>>; "
            "absl::node_hash_map or node_hash_set only when the key must "
            "keep its address too (rare), with a comment that says why",
     .rule_file = "hash-table-choice.md"},
    {.rule = "nested_dcfs_namespace",
     .fix = "put the code in namespace dcfs itself (only dcfs::syscalls and "
            "dcfs::sqlite3 are nested)",
     .rule_file = "flat-namespaces.md"},
    {.rule = "optional_ref_argument",
     .fix = "take absl::optional_ref<const T>, or std::optional<T> by value "
            "when T is trivially copyable and at most two words",
     .rule_file = "optional-ref-arguments.md"},
    {.rule = "pointer_without_nullability",
     .fix = "mark the pointer absl_nonnull or absl_nullable",
     .rule_file = "pointer-nullability.md"},
    {.rule = "program_output",
     .fix = "write program output with absl::PrintF, FPrintF, SNPrintF or "
            "StrFormat, never an iostream or the C printf family (a log line "
            "is LOG)",
     .rule_file = "program-output.md"},
    {.rule = "raw_fd_access",
     .fix = "keep the FileDescriptor and pass it on; take its int only "
            "inside the syscall layer (bedrock/fd.*, syscalls*)",
     .rule_file = "ownership.md"},
    {.rule = "raw_syscall",
     .fix = "call the syscalls:: wrapper (Backing* for a backing file, "
            "bedrock/testonly/files.h in a test); add a missing wrapper to "
            "bedrock/syscalls.h, do not work around it",
     .rule_file = "no-raw-syscalls.md"},
    {.rule = "static_new_state",
     .fix = "make the state a static absl::NoDestructor<State> reached "
            "through a function (or a ::testing::Environment for a resource "
            "no test reads), never a raw `new` pointer",
     .rule_file = "suite-wide-test-state.md"},
    {.rule = "status_dropped",
     .fix = "return the failed Status or put it whole into the message, as "
            "absl::StrCat(what, \": \", status); never fixed text where a "
            "failed Status is in hand",
     .rule_file = "status-never-dropped.md"},
    {.rule = "status_message",
     .fix = "put the whole Status into the message, as absl::StrCat(what, "
            "\": \", status), not status.message(); a Status that is itself "
            "the answer goes through StatusToString",
     .rule_file = "status-never-dropped.md"},
    {.rule = "status_uninitialized",
     .fix = "declare the Status or StatusOr with its initializer, as "
            "absl::Status s = Call();",
     .rule_file = "function-shape.md"},
    {.rule = "status_without_builder",
     .fix = "build the status with bedrock::ErrnoToStatus (a failed call) or a "
            "builder of bedrock/status.h (InternalErrorBuilder() and its "
            "kin), not absl::ErrnoToStatus or an absl::...Error function",
     .rule_file = "statusbuilder.md"},
    {.rule = "switch_exhaustive",
     .fix = "an enum of ours: name every enumerator and write no default "
            "(-Wswitch then refuses a case that is missing); anything else "
            "(an enum of Linux, libc, Abseil, SQLite, an integer, a char): "
            "write a default",
     .rule_file = "exhaustive-switches.md"},
    {.rule = "syscalls_helper",
     .fix = "move the helper out of dcfs::syscalls (to dcfs/testonly/ when "
            "only tests use it, or to the file that uses it) and name only "
            "thin wrappers there, in lower case as their manpages",
     .rule_file = "syscall-helpers-not-in-syscalls.md"},
    {.rule = "thin_syscall_twin",
     .fix = "call the Backing* twin of the thin function",
     .rule_file = "backing-syscalls-only-in-backing.md"},
    {.rule = "top_level_namespace",
     .fix = "put the code in namespace dcfs, or in bedrock if it is "
            "bedrock/'s",
     .rule_file = "flat-namespaces.md"},
    {.rule = "unordered_walk",
     .fix = "sort the walk, or list it with the reason its order cannot "
            "reach I/O, a LOG or a counter in tools/unordered_walk_sites.txt",
     .rule_file = "structural-style-checks.md"},
};

}  // namespace

std::vector<std::string_view> MatcherRules() {
  std::vector<std::string_view> rules;
  for (const MatcherFix &matcher : kMatcherFixes) {
    rules.push_back(matcher.rule);
  }
  return rules;
}

std::string RuleFix(std::string_view rule) {
  const auto *matcher = absl::c_find_if(
      kMatcherFixes,
      [rule](const MatcherFix &entry) { return entry.rule == rule; });
  if (matcher != std::end(kMatcherFixes)) {
    return absl::StrCat("; fix: ", matcher->fix, "; see docs/rules/style/",
                        matcher->rule_file);
  }
  if (rule == kMacroUsageRule) {
    return "; fix: use no new macro: one needs russ's approval, and is "
           "reported instead of added to tools/approved_macros.txt; see "
           "docs/style.md, macros are discouraged";
  }
  return absl::StrCat(
      "; fix: change the code so the check is satisfied; only where it "
      "cannot, NOLINT(",
      rule,
      ") with the reason beside it; see .clang-tidy and "
      "docs/rules/style/structural-style-checks.md");
}

}  // namespace dcfs
