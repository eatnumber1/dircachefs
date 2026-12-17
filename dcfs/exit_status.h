// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_EXIT_STATUS_H_
#define DCFS_EXIT_STATUS_H_

namespace dcfs {

// mount(8)'s exit status 32, "mount failure" (mount(8), EXIT STATUS): what a
// failed start, and a daemon that cannot go on serving, exits with. A usage
// mistake is 1, "incorrect invocation or permissions", as the same section
// says.
inline constexpr int kMountExitFailure = 32;

}  // namespace dcfs

#endif  // DCFS_EXIT_STATUS_H_
