// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_NFS4_ACL_H_
#define DCFS_NFS4_ACL_H_

// The ACL that an NFSv4 server decides by, as the POSIX one that the
// kernel checks for dcfs (FUSE_POSIX_ACL, default_permissions). The client
// shows the server's list as system.nfs4_acl and has no POSIX one
// (kernel_facts_nfs_ test, AnAclBehindAModeOfTheGroupsMask), and the
// mode alone lets in users whom the list refuses.
//
// The two are not of one kind: an NFSv4 ACL is an ordered one of allowed and
// denied rights, with finer rights, for users and groups by name. What a POSIX
// list cannot say, and what dcfs does not know (which groups a user is in, whom
// a name stands for), is refused, never let in. A list that a Linux server made
// of its own POSIX one (fs/nfsd/nfs4acl.c:_posix_to_nfsv4_one, Linux v6.12 and
// v6.18) comes back as that list, but for the bits of each entry that its mask
// takes away.
// Pinned: NfsFactsTest.AnAclOfTheServersIsThePosixOneLessItsMasksBits

#include <sys/types.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs {

// The value of system.posix_acl_access that says of an object what `nfs4` does,
// system.nfs4_acl's value (the XDR of RFC 7530's fattr4_acl): always all of it,
// whatever the object's mode. EIO, dcfs's own, at bytes that are no ACL.
absl::StatusOr<std::string> PosixAclOf(std::span<const char> nfs4,
                                       bool is_directory);

// Whether `mode` says all that `posix` does, one of PosixAclOf's, or empty for
// a server that has none: then the kernel, which checks by the mode it has,
// needs none. Asked of the mode that the kernel was told, which may be older
// than the ACL (docs/design.md, "Who gets in").
bool ModeSaysAll(std::string_view posix, mode_t mode);

// Whether `mode` is the one that a Linux server gives an object along with the
// ACL `posix`, one of PosixAclOf's: the owner's and the others' rights, and the
// mask for the group (fs/posix_acl.c:posix_acl_equiv_mode, Linux v6.18). Never
// where `posix` has less than the server's list, as for one that dcfs reads
// strictly.
// Pinned: NfsDelegationFactsTest.AChownHasTheClientAskForTheModeOfANewAcl
bool ModeIsOfAcl(std::string_view posix, mode_t mode);

// Whether the kernel lets nobody search a directory whom the server refuses,
// as far as a mode and an ACL say: a capability and a 17th group, which the
// server does not know of, are not looked at. `mode` and `posix` are what the
// kernel has. Not where it takes somebody else for the owner or the group than
// the server does (IsUnmappedId), nor where the mode, by which alone it judges
// the owner, and everybody if the group has nothing
// (fs/namei.c:acl_permission_check, Linux v6.12 and v6.18), lets in one whom
// the list refuses.
// Pinned: SearchedFuseHandlesTest.TheServersModeAndAclDecideWhoSearches
bool KernelSearchesAsServer(uid_t owner, gid_t group, mode_t mode,
                            std::string_view posix);

// Whether `id`, of a user or a group, is what an NFS client shows for one that
// it cannot map (user@domain names, idmapd(8)): nobody and nogroup, or -2.
bool IsUnmappedId(uint32_t id);

// Whether an NFS server surely lets user `uid` read an object of `owner`'s:
// `mode` and `posix` are what the cache has. Never by a right that hangs on a
// group, as the server may look up its own for the user (docs/design.md, "Who
// gets in").
//
// PRECONDITION, for the start to check (step 10 of row F1628): a uid means the
// same user on both sides, and 0 is root there: sec=sys, no_root_squash, no
// all_squash.
bool ServerSurelyLetsRead(uid_t uid, uid_t owner, mode_t mode,
                          std::string_view posix);

}  // namespace dcfs

#endif  // DCFS_NFS4_ACL_H_
