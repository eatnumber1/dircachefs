// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A whole request: LISTXATTR (dcfs/dir_cache_fs_reads.cc: Listxattr, as it is,
// with RefreshedXattrNames, TrustedNamesListedToCaller, AskToRead, AskAsCaller
// and what they call there, and dcfs/backing.cc: XattrListBytes), for
// crux-llvm, over the stubs of the database, the backing filesystem, the
// server's decision and the reply (xattr_read_stubs.cc,
// xattr_request_stubs.cc).
//
// Proved, for a local filesystem, for one that lists its trusted.* names to
// anyone, to CAP_SYS_ADMIN alone or as dcfs does not know, and for one whose
// server decides, derives a name and has the ACL that dcfs makes; for a file
// that is open in dcfs or not, a symlink, a removed object and a stub; for some
// names or none, known to the cache or not, or that root cannot read; for any
// size; and for a failure of any one step:
// - the caller is told what the backing filesystem lists to it, as listxattr(2)
//   says it: the length for size 0, ERANGE for too little room, else the names,
//   sorted; and once a step failed that the answer needs, its error;
// - so trusted.* names are told only to whom the backing filesystem lists them,
//   the derived name of every object but a symlink, and never the made ACL;
// - where the server decides, user.* names are told but to root, to one whom
//   the attributes, being known, and the ACL surely let read, to one whom the
//   server lets, and to one whose own request the backing filesystem answers;
//   and it is asked for no other names;
// - what the cache knows is not read again; what is read as root is handed to
//   be recorded, whole, as a fill that began before the read; and that it is
//   not recorded is no error;
// - of a removed object nothing is asked of the database, and of a stub its row
//   alone.
//
// How dcfs comes to know that a server lets the caller read is AskToRead's,
// which GETXATTR calls too: the planted mistakes of that are xattr_get_user's.
//
// Not covered: whom a server lets read (nfs4_acl_test.cc); what is recorded
// (harness_xattr_whole.cc and the FillXattrs of metadata_cache.cc); names that
// the backing filesystem lists in another order; two failures, but for names
// that root cannot read; names of other lengths (kName); what is logged.

#include <sys/stat.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <string_view>

#include "absl/status/status.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/xattr_read_ghost.h"
#include "tools/parser_proof/xattr_read_request.h"
#include "tools/parser_proof/xattr_request_ghost.h"

namespace dcfs {
namespace {

// The run takes one of these (NAME: the filesystem whose names are listed), and
// what is answered or the failures (FAILURES): all in one run take crux far
// longer than apart.
enum class Name { kLocal, kTrusted, kOfServer };
constexpr Name kName = NAME;
#ifdef FAILURES
constexpr bool kFailures = true;
#else
constexpr bool kFailures = false;
#endif

// The names, in their order. Each is of the most bytes that libc++ keeps inside
// the string, so that every byte is written (harness_xattr_get_request.cc).
constexpr size_t kFills = 22;
constexpr std::string_view kSecurity = "security.name_22_bytes";
constexpr std::string_view kDerived = "system.nfs4_sacl_of_22";
constexpr std::string_view kTrusted = "trusted.overlay.opaque";
constexpr std::string_view kUser = "user.names_of_22_bytes";
static_assert(kSecurity.size() == kFills && kDerived.size() == kFills &&
              kTrusted.size() == kFills && kUser.size() == kFills);

// The list that is to be told, and what it is made of.
constexpr size_t kRoomForAll = kMostListed * (kFills + 1);
std::array<char, kRoomForAll> g_list;

class List {
 public:
  void Add(std::string_view name) {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (char byte : name) g_list[at_++] = byte;
    g_list[at_++] = '\0';
  }
  std::string_view view() const { return {g_list.data(), at_}; }

 private:
  size_t at_ = 0;
};

void RootReads(std::string_view name) {
  g_read.listed[g_read.listed_count++] = name;
}

// Whether the backing filesystem lists trusted.* names to the caller.
bool ListsTrusted(const ReadCase &c) {
  if (c.caller == 0 || c.admin) return true;
  if (c.trusted == TrustedNamesListedTo::kUnknown) return c.shows_trusted;
  return c.trusted == TrustedNamesListedTo::kAnyone;
}

// The names that root reads of an object that has some, and those to be told.
void AddNames(const ReadCase &c, List &list) {
  switch (kName) {
    case Name::kLocal:
      RootReads(kSecurity);
      list.Add(kSecurity);
      break;
    case Name::kTrusted:
      RootReads(kTrusted);
      if (ListsTrusted(c)) list.Add(kTrusted);
      break;
    case Name::kOfServer:
      break;
  }
  RootReads(kUser);
  list.Add(kUser);
}

// Whether there is such a case: there is not too little room for nothing.
bool AnObject(const ReadCase &c) {
  bool of_server = kName == Name::kOfServer;
  bool may_ask = of_server && !c.local && !c.gone && c.caller != 0;
  AnObjectToRead(c, c.symlink ? S_IFLNK : S_IFREG, may_ask);
  g_read.unread = c.unread;
  List list;
  bool is_stub = c.object == Object::kStub;
  if (of_server && c.made_acl) RootReads(kAccessAcl);
  if (of_server && !is_stub && !c.symlink) list.Add(kDerived);
  if (!is_stub && !c.gone) AddNames(c, list);
  g_read.right = list.view();
  if (g_read.right.empty() && c.room == Room::kTooLittle) return false;
  g_read.size = ASize(c.room, g_read.right.size());
  return true;
}

void ProveRequest(const ReadCase &c) {
  if (!IsOfThisRun()) return;
  AssertMayWaitForDisk();
  Request state;
  if (!AnObject(c)) return;
  AskedRequest asked(c);
  Context &ctx = asked.ctx();
  ctx.filesystem.trusted_names = c.trusted;
  if (kName == Name::kOfServer) {
    ctx.filesystem.nfs4_acls = true;
    ctx.filesystem.checks_the_requester = !c.local;
    ctx.derived_xattr_names.emplace_back(kDerived);
  }

  absl::Status answer =
      asked.fs().Listxattr(state, asked.request(), asked.id(), g_read.size);

  CheckTold(c, answer, c.room == Room::kTooLittle ? ERANGE : 0);
  bool wanted = c.object != Object::kRemoved && c.object != Object::kStub &&
                !g_read.known && !c.unread;
  if (c.failing == Step::kNone && c.failing_read == ReadStep::kNone) {
    Check(g_read.recorded == wanted, "not-handed-to-be-recorded");
  }
  if (answer.ok() && c.object != Object::kStub && g_read.said == Said::kBytes) {
    g_answered = true;
  }
}

void ProveTrusted() {
  for (TrustedNamesListedTo trusted :
       {TrustedNamesListedTo::kAnyone, TrustedNamesListedTo::kCapSysAdmin,
        TrustedNamesListedTo::kUnknown}) {
    for (CacheSays cache : {CacheSays::kKnows, CacheSays::kDoesNot}) {
      ReadCase c = {.cache = cache, .trusted = trusted};
      ForEachRoom(c, ProveRequest);
      c.shows_trusted = true;
      ForEachRoom(c, ProveRequest);
      c.shows_trusted = false;
      c.admin = true;
      ForEachRoom(c, ProveRequest);
      c.admin = false;
      c.caller = 0;
      ForEachRoom(c, ProveRequest);
    }
    ProveRequest({.failing = Step::kCaller, .trusted = trusted});
    ProveRequest({.failing_read = ReadStep::kReadValue, .trusted = trusted});
  }
}

void ProveServer() {
  for (bool symlink : {false, true}) {
    for (bool gone : {false, true}) {
      ReadCase c = {.gone = gone, .symlink = symlink, .made_acl = true};
      ForEachRoom(c, ProveRequest);
      c.cache = CacheSays::kDoesNot;
      ForEachRoom(c, ProveRequest);
    }
  }
  ProveRequest({.local = true});
  ForEachDecision(ProveRequest);
}

void ProveAnswers() {
  for (Object object : {Object::kClosed, Object::kOpen, Object::kRemoved}) {
    for (CacheSays cache : {CacheSays::kKnows, CacheSays::kDoesNot}) {
      ForEachRoom({.object = object, .cache = cache}, ProveRequest);
    }
  }
  for (CacheSays cache : {CacheSays::kKnows, CacheSays::kDoesNot}) {
    ForEachRoom({.cache = cache, .gone = true}, ProveRequest);
  }
  ProveRequest({.cache = CacheSays::kRaced});
  ForEachRoom({.object = Object::kStub}, ProveRequest);
  ForEachRoom({.cache = CacheSays::kDoesNot, .unread = true}, ProveRequest);
  if (kName == Name::kTrusted) ProveTrusted();
  if (kName == Name::kOfServer) ProveServer();
}

void ProveFailures() {
  ForEachFailure({.cache = CacheSays::kKnows}, ProveRequest);
  ForEachFailure({.cache = CacheSays::kDoesNot}, ProveRequest);
  ForEachFailure({.cache = CacheSays::kDoesNot, .unread = true}, ProveRequest);
}

void Prove() {
  if (kFailures) {
    ProveFailures();
  } else {
    ProveAnswers();
  }
  CheckEndIsReached();
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
