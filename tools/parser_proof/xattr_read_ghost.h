// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls of a whole GETXATTR or LISTXATTR
// (xattr_read_stubs.cc) keep for its harness, beside what every xattr request
// has (xattr_request_ghost.h): what the object has, what the cache knows of it,
// how a server decides, and the reply.
#ifndef TOOLS_PARSER_PROOF_XATTR_READ_GHOST_H_
#define TOOLS_PARSER_PROOF_XATTR_READ_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "fusewire/fuse_request.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {

// The calls that can fail, each beside those of Step.
enum class ReadStep : uint64_t {
  kNone,
  kKnownOutside,
  kKnownAcl,
  kReadAcl,
  // The server refuses the caller, or cannot say.
  kServer,
  // The xattr that is asked for, or the list.
  kKnownValue,
  kReadValue,
  kRecordList,
};
inline constexpr ReadStep kLastReadStep = ReadStep::kRecordList;

inline constexpr size_t kMostListed = 4;

// What BeginFill gives.
inline constexpr uint64_t kReadSnapshot = 7;

// What the reply says: nothing yet or an errno, a length alone, or bytes.
enum class Said : uint64_t { kNoBytes, kLength, kBytes };

// What the caller's room is for what is asked: none, which asks for the length
// alone, too little, or enough. (Told beside the size, any one that is so: a
// stub that chose by the size would give crux every answer at once.)
enum class Room : uint64_t { kNone, kTooLittle, kEnough };

struct XattrReadGhost {
  size_t size = 0;
  Room room = Room::kNone;

  // The world: the call that fails; the xattr that is asked for, and the ACL
  // that the server decides by; whether the cache knows them; and whether the
  // xattr changes between the sizing of a whole read and the read, so that the
  // caller's own request is what is answered.
  ReadStep failing = ReadStep::kNone;
  StoredXattr xattr;
  StoredXattr acl;
  bool known = false;
  bool acl_known = false;
  bool raced = false;
  bool known_outside = false;
  // What the mode says of the ACL, and whether the mode alone, and with the
  // ACL, surely lets the caller read (dcfs/nfs4_acl.h).
  bool mode_says_all = false;
  bool sure_by_mode = false;
  bool sure_by_acl = false;
  // Whether the server is to be asked at all.
  bool may_ask = false;

  // What the caller is to be told, where it is no errno.
  std::string_view right;

  // Of a LISTXATTR: the names that root reads, sorted, without those that the
  // server derives; and whether they cannot be read.
  std::array<std::string_view, kMostListed> listed = {};
  size_t listed_count = 0;
  bool unread = false;

  // What happened. `failed`: a step failed whose error is the caller's;
  // `refused`: the backing filesystem's answer to the caller's own request is
  // an errno, though nothing failed.
  bool failed = false;
  bool refused = false;
  bool let_in = false;
  // Whether the names were read as root, and handed to be recorded.
  bool read = false;
  bool recorded = false;
  Said said = Said::kNoBytes;
  size_t length = 0;
  bool right_bytes = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern XattrReadGhost g_read __asm__("proof_xattr_read");

// Where the replies go, which are stubbed before they are written.
ReplySink &NoSink();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_XATTR_READ_GHOST_H_
