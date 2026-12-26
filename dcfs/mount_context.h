// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNT_CONTEXT_H_
#define DCFS_MOUNT_CONTEXT_H_

#include <optional>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// dcfs.context=VALUE is the SELinux label of the dcfs mount, the kernel's
// `context=` (russ, 2026-12-21: "Ok to context= as the one approved setting,
// and refusing the other three."). The option as it goes into the data of
// the mount(2) (fusewire/fuse_mount.h): `context="VALUE"`, the value in double
// quotes and otherwise as written, which the kernel's SELinux option parser
// keeps whole across the commas of an MLS range (security/selinux/hooks.c,
// selinux_sb_eat_lsm_opts, Linux v6.12 and v7.3). InvalidArgument for an
// empty value and for one with a double quote, which the kernel would strip.
// Read, not pinned: SELinux, which no kernel we build has.
absl::StatusOr<std::string> ContextMountOption(std::string_view value);

// Whether SELinux is among the active security modules.
enum class SelinuxState { kActive, kInactive, kUnknown };

// From the text of /sys/kernel/security/lsm (the active modules, comma
// separated), or nullopt when it could not be read: securityfs may not be
// mounted, and not being able to observe is not "inactive".
SelinuxState SelinuxStateOf(const std::optional<std::string> &active_modules);

// OK unless SELinux is known not to be active: then InvalidArgument naming
// dcfs.context and the modules that are.
absl::Status CheckContextCanApply(SelinuxState state);

// What dcfs.context comes to for the mount: the option for the mount's data
// and whether SELinux is active.
struct ContextChoice {
  std::string option;
  SelinuxState state = SelinuxState::kUnknown;
};

// The choice for the label `label` (none: no choice), reading the active
// security modules with `read_active_modules` only when there is a label. An
// error is a usage error: the label is empty or has a double quote, or
// SELinux is known not to be active. A list that cannot be read is logged and
// leaves the state unknown.
absl::StatusOr<std::optional<ContextChoice>> ChooseContext(
    const std::optional<std::string> &label,
    absl::FunctionRef<absl::StatusOr<std::string>()> read_active_modules);

// `mount_failure`, an error from the mount, as it is for the choice `context`
// (none: the mount had no dcfs.context, and the failure is as it is): the
// kernel refused the mount (an unknown `context` is EINVAL where SELinux is
// not active), so it names dcfs.context, and says that SELinux could not be
// confirmed active when the state is kUnknown.
absl::Status ExplainContextFailure(const absl::Status &mount_failure,
                                   const std::optional<ContextChoice> &context);

}  // namespace dcfs

#endif  // DCFS_MOUNT_CONTEXT_H_
