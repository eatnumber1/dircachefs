// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/nfs4_acl.h"

#include <endian.h>
#include <linux/nfs4.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

constexpr uint32_t kRead = NFS4_ACE_READ_DATA;
constexpr uint32_t kWrite = NFS4_ACE_WRITE_DATA | NFS4_ACE_APPEND_DATA;
constexpr uint32_t kExecute = NFS4_ACE_EXECUTE;

constexpr mode_t kUsualMode = S_IFREG | 0644;

struct Ace {
  bool allows = true;
  std::string_view who;
  uint32_t rights = kRead;
  bool group = false;
  uint32_t flags = 0;
};

void AppendWord(std::string &to, uint32_t word) {
  std::array<char, sizeof(uint32_t)> bytes{};
  Store(std::span<char>(bytes), htobe32(word));
  to.append(bytes.begin(), bytes.end());
}

// `aces` as system.nfs4_acl has them.
std::string Xdr(const std::vector<Ace> &aces) {
  std::string xdr;
  AppendWord(xdr, static_cast<uint32_t>(aces.size()));
  for (const Ace &ace : aces) {
    AppendWord(xdr, ace.allows ? NFS4_ACE_ACCESS_ALLOWED_ACE_TYPE
                               : NFS4_ACE_ACCESS_DENIED_ACE_TYPE);
    AppendWord(xdr, ace.flags | (ace.group ? NFS4_ACE_IDENTIFIER_GROUP : 0U));
    AppendWord(xdr, ace.rights);
    AppendWord(xdr, static_cast<uint32_t>(ace.who.size()));
    absl::StrAppend(&xdr, ace.who);
    while (xdr.size() % sizeof(uint32_t) != 0) xdr.push_back('\0');
  }
  return xdr;
}

struct PosixEntry {
  unsigned tag = 0;
  unsigned permissions = 0;
  uint32_t id = 0;
};

std::vector<PosixEntry> Decode(std::string_view posix) {
  std::vector<PosixEntry> entries;
  if (posix.empty()) return entries;
  std::span<const char> left(posix);
  left = left.subspan(sizeof(struct posix_acl_xattr_header));
  for (; !left.empty();
       left = left.subspan(sizeof(struct posix_acl_xattr_entry))) {
    auto entry = Load<struct posix_acl_xattr_entry>(left);
    entries.push_back({.tag = le16toh(entry.e_tag),
                       .permissions = le16toh(entry.e_perm),
                       .id = le32toh(entry.e_id)});
  }
  return entries;
}

std::string TagText(const PosixEntry &entry) {
  switch (entry.tag) {
    case ACL_USER_OBJ:
      return "u:";
    case ACL_USER:
      return absl::StrCat("u:", entry.id);
    case ACL_GROUP_OBJ:
      return "g:";
    case ACL_GROUP:
      return absl::StrCat("g:", entry.id);
    case ACL_MASK:
      return "m:";
    default:
      return "o:";
  }
}

// As getfacl(1) writes it: "u::rw-,u:3000:r--,...", "" for none.
std::string Text(std::string_view posix) {
  std::vector<std::string> text;
  for (const PosixEntry &entry : Decode(posix)) {
    text.push_back(absl::StrCat(
        TagText(entry), ":", (entry.permissions & ACL_READ) != 0 ? "r" : "-",
        (entry.permissions & ACL_WRITE) != 0 ? "w" : "-",
        (entry.permissions & ACL_EXECUTE) != 0 ? "x" : "-"));
  }
  return absl::StrJoin(text, ",");
}

// The ACL made of `aces` that the kernel is given with `mode`.
std::string Translated(const std::vector<Ace> &aces, mode_t mode) {
  absl::StatusOr<std::string> posix = PosixAclOf(Xdr(aces), S_ISDIR(mode));
  EXPECT_THAT(posix, IsOk());
  if (!posix.ok()) return posix.status().ToString();
  return ModeSaysAll(*posix, mode) ? "" : Text(*posix);
}

// fs/nfsd/nfs4acl.c makes these of a mode alone.
TEST(Nfs4AclTest, AListThatSaysWhatTheModeSaysIsNone) {
  EXPECT_EQ(Translated({{.who = "OWNER@", .rights = kRead | kWrite},
                        {.who = "GROUP@"},
                        {.who = "EVERYONE@"}},
                       kUsualMode),
            "");
  EXPECT_EQ(Translated({{.allows = false, .who = "OWNER@"},
                        {.who = "OWNER@", .rights = 0},
                        {.who = "GROUP@"},
                        {.who = "EVERYONE@", .rights = 0}},
                       S_IFREG | 0040),
            "");
}

// user:3000:---, the others may read: bob is refused and nobody else.
TEST(Nfs4AclTest, OneUserRefusedIsOneUserRefused) {
  std::vector<Ace> aces = {{.who = "OWNER@", .rights = kRead | kWrite},
                           {.allows = false, .who = "3000"},
                           {.who = "3000", .rights = 0},
                           {.who = "GROUP@"},
                           {.who = "EVERYONE@"}};
  EXPECT_EQ(Translated(aces, kUsualMode),
            "u::rw-,u:3000:---,g::r--,m::r--,o::r--");
}

TEST(Nfs4AclTest, ANameMayBeAnybody) {
  EXPECT_EQ(Translated({{.allows = false, .who = "bob@example.org"},
                        {.who = "OWNER@"},
                        {.who = "carol@example.org", .rights = kWrite},
                        {.who = "EVERYONE@", .rights = kRead | kExecute}},
                       S_IFREG | 0755),
            "u::--x,g::--x,m::--x,o::--x");
  // Not a number, though SimpleAtoi would read one, and one that is no id.
  EXPECT_EQ(Translated({{.who = " 5"},
                        {.who = "+5"},
                        {.who = "99999999999"},
                        {.who = "OWNER@"}},
                       S_IFREG | 0400),
            "");
}

// Who may write into a directory may remove there; one who may only append may
// not write.
TEST(Nfs4AclTest, WritingNeedsAllItsRights) {
  constexpr uint32_t kInto = kWrite | NFS4_ACE_DELETE_CHILD;
  std::vector<Ace> aces = {
      {.who = "OWNER@", .rights = kInto},
      {.who = "7", .rights = kWrite, .group = true},
      {.who = "8", .rights = kInto, .group = true},
      {.who = "9", .rights = NFS4_ACE_APPEND_DATA, .group = true},
      {.who = "GROUP@", .rights = 0},
      {.who = "EVERYONE@", .rights = 0}};
  EXPECT_EQ(Translated(aces, S_IFDIR | 0220),
            "u::-w-,g::---,g:7:---,g:8:-w-,g:9:---,m::-w-,o::---");
  EXPECT_EQ(Translated(aces, S_IFREG | 0220),
            "u::-w-,g::---,g:7:-w-,g:8:-w-,g:9:---,m::-w-,o::---");
}

TEST(Nfs4AclTest, EntriesForChildrenAndForTheLogDecideNothing) {
  std::vector<Ace> aces = {
      {.who = "3000",
       .flags = NFS4_ACE_FILE_INHERIT_ACE | NFS4_ACE_INHERIT_ONLY_ACE},
      {.who = "OWNER@"},
      {.who = "GROUP@", .rights = 0},
      {.who = "EVERYONE@", .rights = 0}};
  EXPECT_EQ(Translated(aces, S_IFDIR | 0400), "");
  std::string audit = Xdr({{.who = "3000"},
                           {.who = "OWNER@"},
                           {.who = "GROUP@", .rights = 0},
                           {.who = "EVERYONE@", .rights = 0}});
  // The first entry's type: the word after the count, its last byte.
  constexpr size_t kTypeAt = (2 * sizeof(uint32_t)) - 1;
  audit[kTypeAt] = NFS4_ACE_SYSTEM_AUDIT_ACE_TYPE;
  EXPECT_THAT(PosixAclOf(audit, false), IsOk());
}

TEST(Nfs4AclTest, BytesThatAreNoListAreAnError) {
  std::string whole = Xdr({{.who = "OWNER@"}, {.who = "EVERYONE@"}});
  for (size_t size = 0; size < whole.size(); ++size) {
    EXPECT_EQ(
        StatusToErrno(PosixAclOf(std::string_view(whole).substr(0, size), false)
                          .status()),
        EIO)
        << size;
  }
}

// --- Nobody gets in whom the list refuses ------------------------------------

// One who asks to read, and is not the owner: of the owner the kernel asks no
// ACL, but the server is asked (DirCacheFS::AskAsCaller).
struct Asker {
  bool user = false;  // uid 7
  bool in_owning_group = false;
  bool in_group = false;  // gid 8
  bool bob = false;       // whom the server calls so
};

// RFC 7530, 6.2.1: the first entry about the asker decides; none refuses.
bool ServerAllows(const std::vector<Ace> &aces, const Asker &asker) {
  auto about = [&asker](std::string_view who) {
    if (who == "OWNER@") return false;
    if (who == "GROUP@") return asker.in_owning_group;
    if (who == "7") return asker.user;
    if (who == "8") return asker.in_group;
    if (who == "bob@x") return asker.bob;
    return true;  // EVERYONE@
  };
  auto decides = absl::c_find_if(
      aces, [&about](const Ace &ace) { return about(ace.who); });
  return decides != aces.end() && decides->allows;
}

bool MayRead(const PosixEntry &entry) {
  return (entry.permissions & ACL_READ) != 0;
}

// fs/posix_acl.c:posix_acl_permission, Linux v6.12 and v6.18, for reading, of a
// list with a mask.
bool ListAllows(const std::vector<PosixEntry> &posix, const Asker &asker) {
  std::vector<PosixEntry> about;
  absl::c_copy_if(
      posix, std::back_inserter(about), [&asker](const PosixEntry &entry) {
        return (entry.tag == ACL_USER && asker.user) ||
               (entry.tag == ACL_GROUP && asker.in_group) ||
               (entry.tag == ACL_GROUP_OBJ && asker.in_owning_group);
      });
  auto entry_of = [&posix](unsigned tag) {
    return *absl::c_find_if(
        posix, [tag](const PosixEntry &entry) { return entry.tag == tag; });
  };
  if (about.empty()) return MayRead(entry_of(ACL_OTHER));
  // The user's own entry comes first and decides alone; else any group's does.
  if (about.front().tag == ACL_USER) about.resize(1);
  return MayRead(entry_of(ACL_MASK)) && absl::c_any_of(about, MayRead);
}

// fs/namei.c:acl_permission_check, Linux v6.12 and v6.18, for reading, of one
// who is not the owner.
bool KernelAllows(const std::vector<PosixEntry> &posix, mode_t mode,
                  const Asker &asker) {
  if (!posix.empty() && (mode & S_IRWXG) != 0) return ListAllows(posix, asker);
  return (mode & (asker.in_owning_group ? S_IRGRP : S_IROTH)) != 0;
}

std::vector<Asker> Askers() {
  std::vector<Asker> askers = {{}};
  for (bool Asker::*is :
       {&Asker::user, &Asker::in_owning_group, &Asker::in_group, &Asker::bob}) {
    std::vector<Asker> with = askers;
    for (Asker &asker : with) asker.*is = true;
    askers.insert(askers.end(), with.begin(), with.end());
  }
  return askers;
}

std::vector<Ace> Kinds() {
  std::vector<Ace> kinds;
  for (std::string_view who :
       {"OWNER@", "GROUP@", "EVERYONE@", "7", "8", "bob@x"}) {
    kinds.push_back({.allows = true, .who = who, .group = who == "8"});
    kinds.push_back({.allows = false, .who = who, .group = who == "8"});
  }
  return kinds;
}

struct Verdicts {
  int64_t let_in = 0;
  int64_t refused = 0;
  int64_t wrongly = 0;  // let in through dcfs, and not by the server
};

// Asks the kernel's checks of what dcfs makes of `aces`, for each mode and
// asker.
void Judge(const std::vector<Ace> &aces, const std::vector<Asker> &askers,
           Verdicts &verdicts) {
  ASSERT_OK_AND_ASSIGN(std::string acl, PosixAclOf(Xdr(aces), false));
  // Nor does it ask of a mode that gives the group nothing.
  for (mode_t others : {0U, 0400U, 0004U, 0404U}) {
    mode_t mode = S_IFREG | S_IRGRP | others;
    std::vector<PosixEntry> posix;
    if (!ModeSaysAll(acl, mode)) posix = Decode(acl);
    for (const Asker &asker : askers) {
      bool through = KernelAllows(posix, mode, asker);
      ++(through ? verdicts.let_in : verdicts.refused);
      if (through && !ServerAllows(aces, asker)) ++verdicts.wrongly;
    }
  }
}

// Every list of up to four entries about one right, with every mode and
// everybody who may ask. The rights are decided each by itself, so one stands
// for all.
TEST(Nfs4AclTest, NobodyGetsInWhomTheServerRefuses) {
  constexpr size_t kLongest = 4;
  std::vector<Ace> kinds = Kinds();
  std::vector<Asker> askers = Askers();
  Verdicts verdicts;
  std::vector<std::vector<Ace>> lists = {{}};
  for (size_t length = 0; length <= kLongest; ++length) {
    std::vector<std::vector<Ace>> longer;
    for (const std::vector<Ace> &aces : lists) {
      Judge(aces, askers, verdicts);
      ASSERT_EQ(verdicts.wrongly, 0) << Translated(aces, S_IFREG | S_IRGRP);
      if (length == kLongest) continue;
      for (const Ace &kind : kinds) {
        longer.push_back(aces);
        longer.back().push_back(kind);
      }
    }
    lists = std::move(longer);
  }
  EXPECT_GT(verdicts.let_in, 0);
  EXPECT_GT(verdicts.refused, 0);
}

// --- What the server need not be asked ---------------------------------------

constexpr uid_t kOwner = 1000;
constexpr uid_t kUser = 7;  // whom an ACE of "7" names
constexpr uid_t kStranger = 4000;

// Whether a server with `aces` lets `uid` read a file of `owner`'s, if it takes
// `asker`'s groups for theirs: its own, which nobody here knows.
bool ServerLetsRead(const std::vector<Ace> &aces, uid_t uid, uid_t owner,
                    Asker asker) {
  asker.user = uid == kUser;
  std::vector<Ace> as_asked = aces;
  // ServerAllows is of one who is not the owner.
  for (Ace &ace : as_asked) {
    if (ace.who == "OWNER@" && uid == owner) ace.who = "EVERYONE@";
  }
  return ServerAllows(as_asked, asker);
}

// Every ACL of up to `longest` entries of Kinds().
std::vector<std::vector<Ace>> AclsUpTo(size_t longest) {
  std::vector<std::vector<Ace>> acls = {{}};
  size_t begin = 0;
  for (size_t length = 0; length < longest; ++length) {
    for (size_t end = acls.size(); begin < end; ++begin) {
      for (const Ace &kind : Kinds()) {
        std::vector<Ace> longer = acls[begin];
        longer.push_back(kind);
        acls.push_back(std::move(longer));
      }
    }
  }
  return acls;
}

// A user who would read an object, and what the cache has of it.
struct Reading {
  uid_t uid = 0;
  uid_t owner = 0;
  mode_t mode = 0;
};

std::vector<Reading> Readings() {
  std::vector<Reading> readings;
  for (mode_t mode : {0U, 0400U, 0040U, 0004U, 0440U, 0404U, 0044U, 0444U}) {
    for (uid_t uid : {kOwner, kUser, kStranger}) {
      for (uid_t owner : {kOwner, kUser}) {
        readings.push_back({.uid = uid, .owner = owner, .mode = mode});
      }
    }
  }
  return readings;
}

// Of every ACL of up to three entries, every mode that the cache may have,
// older than the ACL or not, and whatever groups the server takes a user to be
// in: if its yes is sure, it is one.
TEST(ServerSurelyLetsReadTest, WhatIsSureIsWhatTheServerSays) {
  int64_t sure = 0;
  int64_t wrong = 0;
  for (const std::vector<Ace> &aces : AclsUpTo(3)) {
    ASSERT_OK_AND_ASSIGN(std::string posix, PosixAclOf(Xdr(aces), false));
    for (const Reading &r : Readings()) {
      if (!ServerSurelyLetsRead(r.uid, r.owner, S_IFREG | r.mode, posix)) {
        continue;
      }
      ++sure;
      wrong += absl::c_count_if(Askers(), [&](const Asker &asker) {
        return !ServerLetsRead(aces, r.uid, r.owner, asker);
      });
    }
  }
  EXPECT_EQ(wrong, 0);
  EXPECT_GT(sure, 0);
}

// What the server decides by is the mode, or an ACL that says the same:
// nobody's right that hangs on a group is sure, the owner's and everybody's
// are.
TEST(ServerSurelyLetsReadTest, WhoseYesIsSure) {
  auto sure = [](uid_t uid, mode_t mode) {
    return ServerSurelyLetsRead(uid, kOwner, S_IFDIR | mode, "");
  };
  EXPECT_TRUE(sure(0, 0));
  EXPECT_TRUE(sure(kOwner, 0700));
  EXPECT_FALSE(sure(kOwner, 0077));
  EXPECT_TRUE(sure(kStranger, 0755));
  EXPECT_FALSE(sure(kStranger, 0750)) << "by a group";
  EXPECT_FALSE(sure(kStranger, 0705)) << "but for a group";
  EXPECT_FALSE(sure(kStranger, 0700));
}

// The owner that is shown as nobody may be anybody.
TEST(ServerSurelyLetsReadTest, AnUnmappedOwnerIsNobodysRight) {
  constexpr uid_t kNobody = 65534;
  for (uid_t owner : {kNobody, static_cast<uid_t>(-2)}) {
    for (uid_t uid : {owner, kStranger}) {
      EXPECT_FALSE(ServerSurelyLetsRead(uid, owner, S_IFDIR | 0700, ""));
      EXPECT_FALSE(ServerSurelyLetsRead(uid, owner, S_IFDIR | 0077, ""));
      EXPECT_TRUE(ServerSurelyLetsRead(uid, owner, S_IFDIR | 0755, ""));
    }
  }
}

}  // namespace
}  // namespace dcfs
