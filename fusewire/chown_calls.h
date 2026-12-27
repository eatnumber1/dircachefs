// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef FUSEWIRE_CHOWN_CALLS_H_
#define FUSEWIRE_CHOWN_CALLS_H_

#include <cstddef>
#include <cstdint>
#include <span>

#include "bedrock/proc_status.h"

namespace dcfs {

// A system call that changes a file's owner and group.
struct ChownCall {
  int64_t number;
  size_t owner_argument;  // the group is the next
  uint32_t same_id;       // the id that leaves the owner, or the group, as it
                          // is: all the bits that the kernel takes of one
};

// Those of the i386 programs that an x86-64 kernel runs; none elsewhere. In a
// source file of its own: its header names the i386 numbers as <sys/syscall.h>
// does the native ones.
std::span<const ChownCall> I386ChownCalls();

// Whether `call`, by whose thread a SETATTR that sets nothing or a REMOVEXATTR
// of security.capability came, is a chown that names neither an owner nor a
// group. The two ABIs share numbers, and `call` does not say which it is of,
// nor need it: a call of the other one with a number of these sets a size or a
// mode (i386's truncate, ftruncate and fchmod), or has no such arguments.
// Pinned: CallerSyscallFactsTest.TheCallerOfASetattrIsShownInItsCall
bool IsAChownOfNobodyNew(const ProcSyscall &call);

}  // namespace dcfs

#endif  // FUSEWIRE_CHOWN_CALLS_H_
