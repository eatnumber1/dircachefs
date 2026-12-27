// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fixture of the kernel facts that compare a file system with what an NFS
// client of it sees: a disk of the guest, exported whole, and an NFSv4.2 mount
// of it.
#ifndef DCFS_TEST_QEMU_GUEST_KERNEL_FACTS_SERVED_DISK_H_
#define DCFS_TEST_QEMU_GUEST_KERNEL_FACTS_SERVED_DISK_H_

#include <string>

#include "gtest/gtest.h"

namespace dcfs {

// A disk of the server, exported whole, and an NFSv4.2 mount of it.
class ServedDiskTest : public testing::Test {
 protected:
  static void SetUpTestSuite();
  static void TearDownTestSuite();

  void SetUp() override;
  void TearDown() override;

  // Serves the disk `device`, of the file system `fstype`.
  void ServeDevice(const std::string &device, const std::string &fstype);
  // Serves the test's own disk, which EnterDebian mounts at kSrc.
  void ServeTestDisk();

  // Where the disk is mounted, and where the client has it.
  static std::string Server();
  static std::string Client();

 private:
  // Exports what is mounted at Server(), and mounts it at Client().
  void Serve();

  bool disk_mounted_ = false;
  bool client_mounted_ = false;
};

}  // namespace dcfs

#endif  // DCFS_TEST_QEMU_GUEST_KERNEL_FACTS_SERVED_DISK_H_
