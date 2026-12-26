// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The account commands that fs_test_posix runs for the users and groups of a
// script (guest/sibylfs.h), of which the guest has none: useradd -s SHELL NAME,
// adduser NAME GROUP, userdel NAME, groupadd NAME and groupdel NAME. Each
// changes /etc/passwd and /etc/group.
#ifndef TEST_QEMU_GUEST_SIBYLFS_ACCOUNTS_H_
#define TEST_QEMU_GUEST_SIBYLFS_ACCOUNTS_H_

#include <array>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

inline constexpr std::array<std::string_view, 5> kSibylfsAccountCommands = {
    "useradd", "adduser", "userdel", "groupadd", "groupdel"};

// The texts of the two files.
struct Accounts {
  std::string passwd;
  std::string group;
};

// `accounts` after the command `argv`. A new user has a group of its own name,
// as useradd makes one, and a new number is one above all the others. An error
// for a command that is none of the above, a name that is taken and a group
// that does not exist.
absl::StatusOr<Accounts> ChangeAccounts(const Accounts &accounts,
                                        std::span<const std::string> argv);

// The command `argv` on the guest's files.
absl::Status RunAccountCommand(std::span<const std::string> argv);

// Leaves only root and nobody in the guest's files.
absl::Status ForgetSibylfsAccounts();

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SIBYLFS_ACCOUNTS_H_
