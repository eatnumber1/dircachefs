// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <span>

#include "test/qemu/guest/setid_diff.h"

namespace dcfs::setid_diff {
namespace {

// The chown family's divergences, a longer pattern before the shorter one it
// nests in: Judge judges a case by the first row whose pattern matches its
// name, so the shorter would otherwise swallow the longer one's names. Every
// row pins the exact answers of the divergence, so a changed one fails as
// well as a vanished one. docs/design.md, "Caller credentials", "Setuid and
// setgid on writes" describes them; none is an approval of a price: each is
// a finding under its row id (F1045 to F1048, docs/plan/followups/).
constexpr Divergence kChownDivergences[] = {
    {.pattern = "4666-root-chown-cap-heldwrite-chmodheld*",
     .native = "ok 0:2000 666 -",
     .dcfs = "ok 0:2000 4666 -",
     .reason = "root's chown(path, -1, -1) of a held file with "
               "security.capability is a REMOVEXATTR and an empty SETATTR, "
               "as root's write; the unsafe direction",
     .approval = "finding, F1045"},
    {.pattern = "2666-other-chown-heldwrite-chmodheld*",
     .native = "EPERM 0:2000 2666 -",
     .dcfs = "ok 0:2000 666 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setgid file is "
               "taken for a write's removal: it succeeds and clears the "
               "bits where the native file system refuses it with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "2666-root-chown-heldwrite-chmodheld*",
     .native = "ok 0:2000 2666 -",
     .dcfs = "ok 0:2000 666 -",
     .reason = "root's chown(path, -1, -1) of a held setgid file without "
               "group execute, where root is not in the file's group, is "
               "taken for a write's removal and clears setgid, where root's "
               "CAP_FSETID keeps it natively",
     .approval = "finding, F1045"},
    {.pattern = "2776-fsetid-chown-cap-heldwrite*",
     .native = "EPERM 0:2000 2776 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "ok 0:2000 2776 -",
     .reason = "another CAP_FSETID holder's chown(path, -1, -1) of a held "
               "file with security.capability is a REMOVEXATTR and an "
               "empty SETATTR, as that holder's write: the chown, which "
               "the native file system refuses with EPERM, succeeds, and "
               "the capability, which it keeps, is removed",
     .approval = "finding, F1045"},
    {.pattern = "4666-fsetid-chown-cap-heldwrite*",
     .native = "EPERM 0:2000 4666 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "ok 0:2000 4666 -",
     .reason = "another CAP_FSETID holder's chown(path, -1, -1) of a held "
               "file with security.capability is a REMOVEXATTR and an "
               "empty SETATTR, as that holder's write: the chown, which "
               "the native file system refuses with EPERM, succeeds, and "
               "the capability, which it keeps, is removed",
     .approval = "finding, F1045"},
    {.pattern = "6666-fsetid-chown-cap-heldwrite*",
     .native = "EPERM 0:2000 6666 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "ok 0:2000 6666 -",
     .reason = "another CAP_FSETID holder's chown(path, -1, -1) of a held "
               "file with security.capability is a REMOVEXATTR and an "
               "empty SETATTR, as that holder's write: the chown, which "
               "the native file system refuses with EPERM, succeeds, and "
               "the capability, which it keeps, is removed",
     .approval = "finding, F1045"},
    {.pattern = "6776-fsetid-chown-cap-heldwrite*",
     .native = "EPERM 0:2000 6776 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "ok 0:2000 6776 -",
     .reason = "another CAP_FSETID holder's chown(path, -1, -1) of a held "
               "file with security.capability is a REMOVEXATTR and an "
               "empty SETATTR, as that holder's write: the chown, which "
               "the native file system refuses with EPERM, succeeds, and "
               "the capability, which it keeps, is removed",
     .approval = "finding, F1045"},
    {.pattern = "sgid2b-setuid-root-capchownheld*",
     .native = "ok 0:2000 666 -",
     .dcfs = "ok 0:2000 4666 -",
     .reason = "root's chown(path, -1, -1) of a held file with "
               "security.capability is a REMOVEXATTR and an empty SETATTR, "
               "as root's write; the unsafe direction",
     .approval = "finding, F1045"},
    {.pattern = "6666-member-chown-cap-heldwrite*",
     .native = "EPERM 0:2000 6666 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "ok 0:2000 2666 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setid file is "
               "taken for a write's removal: it succeeds and clears what "
               "that write would, where the native file system refuses the "
               "chown with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "2666-other-chown-cap-heldwrite*",
     .native = "EPERM 0:2000 2666 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "ok 0:2000 666 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setid file is "
               "taken for a write's removal: it succeeds and clears what "
               "that write would, where the native file system refuses the "
               "chown with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "6666-other-chown-cap-heldwrite*",
     .native = "EPERM 0:2000 6666 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "ok 0:2000 666 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setid file is "
               "taken for a write's removal: it succeeds and clears what "
               "that write would, where the native file system refuses the "
               "chown with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "6666-root-chown-cap-heldwrite*",
     .native = "ok 0:2000 2666 -",
     .dcfs = "ok 0:2000 6666 -",
     .reason = "root's chown(path, -1, -1) of a held file with "
               "security.capability is a REMOVEXATTR and an empty SETATTR, "
               "as root's write; the unsafe direction",
     .approval = "finding, F1045"},
    {.pattern = "2776-root-chown-cap-heldwrite*",
     .native = "ok 0:2000 776 -",
     .dcfs = "ok 0:2000 2776 -",
     .reason = "root's chown(path, -1, -1) of a held file with "
               "security.capability is a REMOVEXATTR and an empty SETATTR, "
               "as root's write; the unsafe direction",
     .approval = "finding, F1045"},
    {.pattern = "6776-root-chown-cap-heldwrite*",
     .native = "ok 0:2000 776 -",
     .dcfs = "ok 0:2000 6776 -",
     .reason = "root's chown(path, -1, -1) of a held file with "
               "security.capability is a REMOVEXATTR and an empty SETATTR, "
               "as root's write; the unsafe direction",
     .approval = "finding, F1045"},
    {.pattern = "2666-fsetid-chown-heldwrite*",
     .native = "ok 0:2000 2666 -",
     .dcfs = "ok 0:2000 666 -",
     .reason = "a CAP_FSETID holder's chown(path, -1, -1) of a held setgid "
               "file without group execute is taken for a write's removal "
               "and clears setgid, where the holder's CAP_FSETID keeps it "
               "natively",
     .approval = "finding, F1045"},
    {.pattern = "sgid2b-sgid-other-chownheld*",
     .native = "EPERM 0:2000 2666 -",
     .dcfs = "ok 0:2000 666 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setgid file is "
               "taken for a write's removal: it succeeds and clears the "
               "bits where the native file system refuses it with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "6666-member-chown-heldwrite*",
     .native = "EPERM 0:2000 6666 -",
     .dcfs = "ok 0:2000 2666 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setid file is "
               "taken for a write's removal: it succeeds and clears what "
               "that write would, where the native file system refuses the "
               "chown with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "sgid2b-sgid-root-chownheld*",
     .native = "ok 0:2000 2666 -",
     .dcfs = "ok 0:2000 666 -",
     .reason = "root's chown(path, -1, -1) of a held setgid file without "
               "group execute, where root is not in the file's group, is "
               "taken for a write's removal and clears setgid, where root's "
               "CAP_FSETID keeps it natively",
     .approval = "finding, F1045"},
    {.pattern = "2776-*-chown-cap-heldwrite*",
     .native = "EPERM 0:2000 2776 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "ok 0:2000 776 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setid file is "
               "taken for a write's removal: it succeeds and clears what "
               "that write would, where the native file system refuses the "
               "chown with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "4666-*-chown-cap-heldwrite*",
     .native = "EPERM 0:2000 4666 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "ok 0:2000 666 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setid file is "
               "taken for a write's removal: it succeeds and clears what "
               "that write would, where the native file system refuses the "
               "chown with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "6776-*-chown-cap-heldwrite*",
     .native = "EPERM 0:2000 6776 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "ok 0:2000 776 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setid file is "
               "taken for a write's removal: it succeeds and clears what "
               "that write would, where the native file system refuses the "
               "chown with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "sgid2b-sgid-nofsetid-chown*",
     .native = "ok 0:2000 666 -",
     .dcfs = "ok 0:2000 2666 -",
     .reason = "root without CAP_FSETID keeps setgid on a chown of a file "
               "without group execute whose group it is not in, where the "
               "native file system clears it",
     .approval = "finding, F1047"},
    {.pattern = "6666-root-chown-heldwrite*",
     .native = "ok 0:2000 2666 -",
     .dcfs = "ok 0:2000 666 -",
     .reason = "root's chown(path, -1, -1) of a held setgid file without "
               "group execute, where root is not in the file's group, is "
               "taken for a write's removal and clears setgid, where root's "
               "CAP_FSETID keeps it natively",
     .approval = "finding, F1045"},
    {.pattern = "sgid2b-sgid-fsetid-chown*",
     .native = "ok 0:2000 2666 -",
     .dcfs = "EPERM 0:2000 2666 -",
     .reason = "the chown decides setgid as if the caller lacked "
               "CAP_FSETID unless it is root: dcfs refuses it with EPERM "
               "and changes nothing, where the native file system "
               "succeeds (chown(path, -1, -1) by a "
               "non-root CAP_FSETID holder of a file root owns)",
     .approval = "finding, F1048"},
    {.pattern = "2776-*-chown-heldwrite*",
     .native = "EPERM 0:2000 2776 -",
     .dcfs = "ok 0:2000 776 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setid file is "
               "taken for a write's removal: it succeeds and clears what "
               "that write would, where the native file system refuses the "
               "chown with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "4666-*-chown-heldwrite*",
     .native = "EPERM 0:2000 4666 -",
     .dcfs = "ok 0:2000 666 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setid file is "
               "taken for a write's removal: it succeeds and clears what "
               "that write would, where the native file system refuses the "
               "chown with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "6666-*-chown-heldwrite*",
     .native = "EPERM 0:2000 6666 -",
     .dcfs = "ok 0:2000 666 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setid file is "
               "taken for a write's removal: it succeeds and clears what "
               "that write would, where the native file system refuses the "
               "chown with EPERM",
     .approval = "finding, F1045"},
    {.pattern = "6776-*-chown-heldwrite*",
     .native = "EPERM 0:2000 6776 -",
     .dcfs = "ok 0:2000 776 -",
     .reason = "a non-owner's chown(path, -1, -1) of a held setid file is "
               "taken for a write's removal: it succeeds and clears what "
               "that write would, where the native file system refuses the "
               "chown with EPERM",
     .approval = "finding, F1045"},
    // F1046: fuse_setattr drops the kill bits' mode change before
    // setattr_prepare's owner check (fs/fuse/dir.c, Linux v7.3-rc7);
    // notify_change makes ATTR_KILL_* into ATTR_MODE (fs/attr.c);
    // fuse_do_setattr sends the SETATTR with fuse_simple_request
    // (fs/fuse/dir.c).
    {.pattern = "2666-other-chown-cap*",
     .native = "EPERM 0:2000 2666 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "EPERM 0:2000 2666 -",
     .reason = "fuse_setattr drops the setuid or setgid removal's mode "
               "change (ATTR_KILL_SUID or ATTR_KILL_SGID, which "
               "notify_change turns into ATTR_MODE) before "
               "setattr_prepare's owner check, so the REMOVEXATTR comes "
               "before the EPERM",
     .approval = "finding, F1046"},
    {.pattern = "2666-nofsetid-chown*",
     .native = "ok 0:2000 666 -",
     .dcfs = "ok 0:2000 2666 -",
     .reason = "root without CAP_FSETID keeps setgid on a chown of a file "
               "without group execute whose group it is not in, where the "
               "native file system clears it",
     .approval = "finding, F1047"},
    {.pattern = "6666-nofsetid-chown*",
     .native = "ok 0:2000 666 -",
     .dcfs = "ok 0:2000 2666 -",
     .reason = "root without CAP_FSETID keeps setgid on a chown of a file "
               "without group execute whose group it is not in, where the "
               "native file system clears it",
     .approval = "finding, F1047"},
    {.pattern = "2666-fsetid-chown*",
     .native = "ok 0:2000 2666 -",
     .dcfs = "EPERM 0:2000 2666 -",
     .reason = "the chown decides setgid as if the caller lacked "
               "CAP_FSETID unless it is root: dcfs refuses it with EPERM "
               "and changes nothing, where the native file system "
               "succeeds (chown(path, -1, -1) by a "
               "non-root CAP_FSETID holder of a file root owns)",
     .approval = "finding, F1048"},
    {.pattern = "2666-userns-chown*",
     .native = "ok 0:2000 666 -",
     .dcfs = "ok 0:2000 2666 -",
     .reason = "the caller is root of a user namespace that does not map "
               "the file's group, so the native chown clears setgid; dcfs "
               "runs the chown with its own CAP_FSETID, over the file, and "
               "keeps it",
     .approval = "finding, F1047"},
    {.pattern = "6666-userns-chown*",
     .native = "ok 0:2000 666 -",
     .dcfs = "ok 0:2000 2666 -",
     .reason = "the caller is root of a user namespace that does not map "
               "the file's group, so the native chown clears setgid; dcfs "
               "runs the chown with its own CAP_FSETID, over the file, and "
               "keeps it",
     .approval = "finding, F1047"},
    {.pattern = "2776-*-chown-cap*",
     .native = "EPERM 0:2000 2776 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "EPERM 0:2000 2776 -",
     .reason = "fuse_setattr drops the setuid or setgid removal's mode "
               "change (ATTR_KILL_SUID or ATTR_KILL_SGID, which "
               "notify_change turns into ATTR_MODE) before "
               "setattr_prepare's owner check, so the REMOVEXATTR comes "
               "before the EPERM",
     .approval = "finding, F1046"},
    {.pattern = "4666-*-chown-cap*",
     .native = "EPERM 0:2000 4666 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "EPERM 0:2000 4666 -",
     .reason = "fuse_setattr drops the setuid or setgid removal's mode "
               "change (ATTR_KILL_SUID or ATTR_KILL_SGID, which "
               "notify_change turns into ATTR_MODE) before "
               "setattr_prepare's owner check, so the REMOVEXATTR comes "
               "before the EPERM",
     .approval = "finding, F1046"},
    {.pattern = "6666-*-chown-cap*",
     .native = "EPERM 0:2000 6666 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "EPERM 0:2000 6666 -",
     .reason = "fuse_setattr drops the setuid or setgid removal's mode "
               "change (ATTR_KILL_SUID or ATTR_KILL_SGID, which "
               "notify_change turns into ATTR_MODE) before "
               "setattr_prepare's owner check, so the REMOVEXATTR comes "
               "before the EPERM",
     .approval = "finding, F1046"},
    {.pattern = "6776-*-chown-cap*",
     .native = "EPERM 0:2000 6776 "
               "security.capability=0000000200200000000000000000000000000000",
     .dcfs = "EPERM 0:2000 6776 -",
     .reason = "fuse_setattr drops the setuid or setgid removal's mode "
               "change (ATTR_KILL_SUID or ATTR_KILL_SGID, which "
               "notify_change turns into ATTR_MODE) before "
               "setattr_prepare's owner check, so the REMOVEXATTR comes "
               "before the EPERM",
     .approval = "finding, F1046"},
};

}  // namespace

OpKind SelectedOperation() { return OpKind::kChown; }

std::span<const Divergence> OperationDivergences() { return kChownDivergences; }

}  // namespace dcfs::setid_diff
