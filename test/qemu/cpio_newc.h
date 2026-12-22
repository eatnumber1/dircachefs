// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The newc cpio archives the guests' initramfs is made of (the format the
// kernel unpacks): one entry at a time, and the archive of the guest scripts
// of one test (row F1479).
#ifndef TEST_QEMU_CPIO_NEWC_H_
#define TEST_QEMU_CPIO_NEWC_H_

#include <map>
#include <string>
#include <string_view>

#include "absl/container/btree_map.h"

namespace dcfs {

// Appends one entry. Its inode is a function of where it starts, so the same
// entries make the same bytes.
void CpioAddEntry(std::string *archive, std::string_view name, unsigned mode,
                  std::string_view data);

// Appends the entry that ends an archive.
void CpioAddTrailer(std::string *archive);

// The archive of a test's guest scripts, uncompressed: the directory /tests
// and each script, by file name, as /tests/<name> with mode 0755; then, if
// `helpers` has any, /bin/<name> with mode 0755 for each. Archives the kernel
// unpacks one after the other put these over what the image holds.
std::string ScriptsArchive(
    const std::map<std::string, std::string> &scripts,
    const absl::btree_map<std::string, std::string> &helpers = {});

}  // namespace dcfs

#endif  // TEST_QEMU_CPIO_NEWC_H_
