// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_NFS_DIRECTORY_NAMES_H_
#define TEST_QEMU_GUEST_NFS_DIRECTORY_NAMES_H_

namespace dcfs {

// Whether the NFS client takes in the attributes of a directory before the
// delegation that came with them, so that it asks for the names again
// (docs/plan/notes/nfs-names-fix-draft.md): no released kernel does.
bool AttributesAreTakenBeforeTheDelegation();

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_NFS_DIRECTORY_NAMES_H_
