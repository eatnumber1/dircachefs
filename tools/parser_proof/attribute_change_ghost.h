// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls that change an object's attributes
// (attribute_change_stubs.cc) keep for the harness: the object as the kernel
// has it, who the thread is, and what goes wrong.
#ifndef TOOLS_PARSER_PROOF_ATTRIBUTE_CHANGE_GHOST_H_
#define TOOLS_PARSER_PROOF_ATTRIBUTE_CHANGE_GHOST_H_

#include <cstdint>

#include "absl/base/nullability.h"
#include "bedrock/fd.h"
#include "tools/kernel_proof/attribute_calls.h"

namespace dcfs {

struct AttributeWorld {
  // The descriptor on the object that dcfs is given.
  const FileDescriptor *absl_nullable given = nullptr;
  AttributeObject object = {};
  AttributeFate fate = {};
  // What the object's permission bits refuse a write with to the caller's ids,
  // or 0.
  int64_t write_refusal = 0;
  // The error of removing the file capability, independent of changing mode.
  int64_t remove_capability_refusal = 0;

  // Where the object's first data is, if it has any.
  bool has_data = false;
  int64_t data_at = 0;

  // The calls that change the object, whatever they answer.
  int changes = 0;

  // Who makes the calls: the daemon, or the caller within a switch.
  AttributeCaller as = {};
  bool as_caller = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern AttributeWorld g_attributes __asm__("proof_attribute_world");

// What `object` refuses a write with, or 0, where its permission bits refuse
// with `of_the_bits` (fs/namei.c:inode_permission).
int64_t WriteRefusal(const AttributeObject &object, int64_t of_the_bits);

// What a write by `caller`, without its data, leaves of `object`, and what it
// is refused with, or 0. An append-only file takes it as any other does.
int64_t KernelWritesRemoval(AttributeObject &object, AttributeCaller &caller,
                            const AttributeFate &fate);

// The daemon, as the kernel sees it: root, whom nothing is refused.
AttributeCaller TheDaemon();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_ATTRIBUTE_CHANGE_GHOST_H_
