// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The golden cases of the FUSE wire format, one input per message kind dcfs
// sends, encoded by //dcfs:fuse_wire here and by libfuse in
// fuse_wire_libfuse.h: compared with each other by
// fuse_wire_differential_test and with dcfs/fuse_wire_golden.txt, libfuse's
// record, by fuse_wire_golden_test. The cases are the design note's
// (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 4.1), and the
// INIT replies are for each tested kernel's offer (fuse_init_offers.h).
#ifndef DCFS_TESTONLY_FUSE_WIRE_CASES_H_
#define DCFS_TESTONLY_FUSE_WIRE_CASES_H_

#include <sys/stat.h>
#include <sys/statvfs.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/fuse_wire.h"

namespace dcfs {

// The unique of every request a reply case answers.
inline constexpr uint64_t kGoldenUnique = 0x0123456789abcdef;

// The protocol minor of libfuse 3.18.2's fuse_kernel.h, which its INIT reply
// names; //dcfs:fuse_wire names its own header's, 46. The kernel reads the
// daemon's minor only to check it against minors below 24
// (fs/fuse/inode.c:process_init_reply, Linux v7.3-rc7), so the two replies
// mean the same; WithLibfuseMinor puts libfuse's in a fuse_wire reply.
inline constexpr uint32_t kLibfuseMinor = 45;

// The inputs of each reply. A test helper reuses no production struct
// (docs/rules/style/test-helper-structs.md), so these are dcfs's choices
// spelled out, which each encoder turns into its own types.
struct EntryCase {
  uint64_t nodeid = 0;
  uint64_t generation = 0;
  struct stat attr = {};
  absl::Duration entry_timeout;
  absl::Duration attr_timeout;
};
struct AttrCase {
  struct stat attr = {};
  absl::Duration timeout;
};
struct OpenCase {
  uint64_t fh = 0;
  std::optional<int32_t> backing_id;
};
struct CreateCase {
  EntryCase entry;
  OpenCase open;
};
struct WrittenCase {
  uint32_t size = 0;
};
struct CopiedCase {
  bool wide = false;  // COPY_FILE_RANGE_64's reply
  uint64_t bytes = 0;
};
struct LseekCase {
  int64_t offset = 0;
};
struct XattrSizeCase {
  uint32_t size = 0;
};
struct StatfsCase {
  struct statvfs stats = {};
};
struct IoctlCase {
  int32_t result = 0;
  std::string out;
};
// An error reply: libfuse's fuse_reply_err(req, errnum), fuse_wire's
// EncodeErrorReply(ReplyError::FromErrno(errnum)).
struct ErrorCase {
  int errnum = 0;
};
// A success with no body (RELEASE, FLUSH, FSYNC and the like): libfuse's
// fuse_reply_err(req, 0).
struct EmptyCase {};
// The same reply, sent as dcfs's FuseRequest sends it once the body is
// fuse_wire's: libfuse's fuse_reply_buf(req, nullptr, 0), which is the same
// bytes in the same single-element writev as fuse_reply_err(req, 0)
// (lib/fuse_lowlevel.c:send_reply, libfuse 3.18.2).
struct EmptyBufferCase {};

using ReplyInput =
    std::variant<EntryCase, AttrCase, OpenCase, CreateCase, WrittenCase,
                 CopiedCase, LseekCase, XattrSizeCase, StatfsCase, IoctlCase,
                 ErrorCase, EmptyCase, EmptyBufferCase>;

struct ReplyCase {
  std::string name;
  ReplyInput input;
};

// One directory entry; for READDIRPLUS, `plus` is its entry.
struct DirentInput {
  std::string name;
  uint64_t ino = 0;
  mode_t mode = 0;
  uint64_t next_offset = 0;
  std::optional<EntryCase> plus;
};

// A READDIR or READDIRPLUS body: `entries` added in order to a buffer of
// `size` bytes until one does not fit.
struct DirentCase {
  std::string name;
  size_t size = 0;
  std::vector<DirentInput> entries;
};

struct InvalInodeCase {
  std::string name;
  uint64_t nodeid = 0;
  int64_t offset = 0;
  int64_t length = 0;
};

// An INIT offer as the kernel's fuse_init_in carries it, and what dcfs's
// DirCacheFS::Init chooses for it (dcfs/dir_cache_fs.cc), written out.
struct InitCase {
  std::string name;
  uint32_t minor = 0;
  uint32_t max_readahead = 0;
  uint64_t flags = 0;  // flags | flags2 << 32
  uint32_t max_backing_stack_depth = 0;
};

std::vector<ReplyCase> ReplyCases();
std::vector<DirentCase> DirentCases();
std::vector<InvalInodeCase> InvalInodeCases();
std::vector<InitCase> InitCases();

// The bytes of each case, by its name, in the order of the lists above.
using GoldenSet = std::vector<std::pair<std::string, std::string>>;

// Every case as //dcfs:fuse_wire encodes it: a reply case and an INIT case
// as the whole message (header, then body), a dirent case as the body, an
// INVAL_INODE case as the whole notification.
GoldenSet FuseWireEncodings();

// A decoded request as the decode differential compares it with what
// libfuse hands dcfs's ops (fuse_wire_libfuse.h): the op, the node, the
// caller (with the umask libfuse sets in fuse_req_ctx only for MKNOD,
// MKDIR, CREATE and TMPFILE), then the op's own fields as libfuse passes
// them on (SETATTR's valid bits AttrChanges names and whether it has another
// that libfuse passes on, FLUSH without the flush flag libfuse adds, a
// copy's length after the clamp).
std::string Describe(const DecodedRequest &request);

// `message`, an INIT reply, with libfuse's protocol minor (kLibfuseMinor).
std::string WithLibfuseMinor(std::string message);

// dcfs/fuse_wire_golden.txt's text of `goldens`: a header comment, then one
// line per case, its name and its bytes in hex.
std::string FormatGoldens(const GoldenSet &goldens);
// The cases of a golden file's text.
absl::StatusOr<GoldenSet> ParseGoldens(std::string_view text);

// The index of request type `T` in RequestBody (fuse_wire.h), which names a
// request type at run time: RequestBody::index() of a decoded request.
template <typename T, size_t kIndex = 0>
constexpr size_t RequestIndex() {
  if constexpr (std::is_same_v<
                    T, std::variant_alternative_t<kIndex, RequestBody>>) {
    return kIndex;
  } else {
    return RequestIndex<T, kIndex + 1>();
  }
}

// A request as the kernel sends it, and what libfuse hands dcfs's op for
// it, as Describe spells a decoded request.
struct DecodeCase {
  std::string name;
  std::string message;
  std::string libfuse;
};

// dcfs/fuse_wire_request_golden.txt's text of `cases`: a header comment,
// then one line per case, its name, its message in hex and libfuse's
// decoding of it.
std::string FormatRequestGoldens(const std::vector<DecodeCase> &cases);
// The cases of a request golden file's text.
absl::StatusOr<std::vector<DecodeCase>> ParseRequestGoldens(
    std::string_view text);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_FUSE_WIRE_CASES_H_
