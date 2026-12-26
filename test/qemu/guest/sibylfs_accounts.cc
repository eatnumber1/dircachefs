// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/sibylfs_accounts.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

constexpr std::string_view kPasswd = "/etc/passwd";
constexpr std::string_view kGroup = "/etc/group";
constexpr uint32_t kFirstNumber = 1000;
constexpr uint32_t kNobody = 65534;

std::vector<std::string> Lines(std::string_view text) {
  return absl::StrSplit(text, '\n', absl::SkipEmpty());
}

bool Names(std::string_view line, std::string_view name) {
  return absl::StartsWith(line, absl::StrCat(name, ":"));
}

bool Has(std::string_view text, std::string_view name) {
  std::vector<std::string> lines = Lines(text);
  return std::ranges::any_of(
      lines, [&](std::string_view line) { return Names(line, name); });
}

std::string Without(std::string_view text, std::string_view name) {
  std::string kept;
  for (std::string_view line : Lines(text)) {
    if (!Names(line, name)) absl::StrAppend(&kept, line, "\n");
  }
  return kept;
}

// The number is the third field of a line in both files.
uint32_t NextNumber(const Accounts &accounts) {
  constexpr size_t kNumberField = 2;
  uint32_t next = kFirstNumber;
  for (std::string_view text : {accounts.passwd, accounts.group}) {
    for (std::string_view line : Lines(text)) {
      std::vector<std::string_view> fields = absl::StrSplit(line, ':');
      uint32_t number = 0;
      if (fields.size() > kNumberField &&
          absl::SimpleAtoi(fields[kNumberField], &number) &&
          number != kNobody) {
        next = std::max(next, number + 1);
      }
    }
  }
  return next;
}

absl::StatusOr<Accounts> AddUser(Accounts accounts, std::string_view name,
                                 std::string_view shell) {
  if (Has(accounts.passwd, name) || Has(accounts.group, name)) {
    return AlreadyExistsErrorBuilder() << name;
  }
  uint32_t number = NextNumber(accounts);
  absl::StrAppend(&accounts.passwd, name, ":x:", number, ":", number,
                  "::/:", shell, "\n");
  absl::StrAppend(&accounts.group, name, ":x:", number, ":\n");
  return accounts;
}

absl::StatusOr<Accounts> AddGroup(Accounts accounts, std::string_view name) {
  if (Has(accounts.group, name)) return AlreadyExistsErrorBuilder() << name;
  absl::StrAppend(&accounts.group, name, ":x:", NextNumber(accounts), ":\n");
  return accounts;
}

absl::StatusOr<Accounts> AddMember(Accounts accounts, std::string_view user,
                                   std::string_view group) {
  if (!Has(accounts.group, group)) return NotFoundErrorBuilder() << group;
  std::string changed;
  for (std::string line : Lines(accounts.group)) {
    if (Names(line, group)) {
      absl::StrAppend(&line, absl::EndsWith(line, ":") ? "" : ",", user);
    }
    absl::StrAppend(&changed, line, "\n");
  }
  accounts.group = std::move(changed);
  return accounts;
}

// The operands of `argv` if it is `command` with `count` of them.
std::optional<std::span<const std::string>> Operands(
    std::span<const std::string> argv, std::string_view command, size_t count) {
  if (argv.size() != count + 1 || argv[0] != command) return std::nullopt;
  return argv.subspan(1);
}

}  // namespace

absl::StatusOr<Accounts> ChangeAccounts(const Accounts &accounts,
                                        std::span<const std::string> argv) {
  constexpr size_t kShellAndName = 3;  // -s SHELL NAME
  if (auto of = Operands(argv, "useradd", kShellAndName);
      of && of->front() == "-s") {
    return AddUser(accounts, of->back(), (*of)[1]);
  }
  if (auto of = Operands(argv, "adduser", 2)) {
    return AddMember(accounts, of->front(), of->back());
  }
  if (auto of = Operands(argv, "userdel", 1)) {
    return Accounts{.passwd = Without(accounts.passwd, of->front()),
                    .group = Without(accounts.group, of->front())};
  }
  if (auto of = Operands(argv, "groupadd", 1)) {
    return AddGroup(accounts, of->front());
  }
  if (auto of = Operands(argv, "groupdel", 1)) {
    return Accounts{.passwd = accounts.passwd,
                    .group = Without(accounts.group, of->front())};
  }
  return InvalidArgumentErrorBuilder()
         << "no such account command: " << absl::StrJoin(argv, " ");
}

absl::Status RunAccountCommand(std::span<const std::string> argv) {
  Accounts accounts;
  ASSIGN_OR_RETURN(accounts.passwd, ReadFileToString(kPasswd));
  ASSIGN_OR_RETURN(accounts.group, ReadFileToString(kGroup));
  ASSIGN_OR_RETURN(accounts, ChangeAccounts(accounts, argv));
  RETURN_IF_ERROR(WriteStringToFile(kPasswd, accounts.passwd));
  return WriteStringToFile(kGroup, accounts.group);
}

absl::Status ForgetSibylfsAccounts() {
  RETURN_IF_ERROR(WriteStringToFile(kPasswd,
                                    "root:x:0:0:root:/:/bin/sh\n"
                                    "nobody:x:65534:65534:nobody:/:"
                                    "/bin/false\n"));
  return WriteStringToFile(kGroup, "root:x:0:\nnobody:x:65534:\n");
}

}  // namespace dcfs
