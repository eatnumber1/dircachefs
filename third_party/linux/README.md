# The test kernel: Alpine's linux-virt (Phase 24)

Every QEMU test boots Alpine's `linux-virt` kernel of the pinned Alpine
branch (`MODULE.bazel`'s `ALPINE_BRANCH`, `third_party/alpine/README.md`):
`//third_party/linux:vmlinuz` is the package's `/boot/vmlinuz-virt`. It
replaces the kernel Bazel used to build from source (a pinned kernel.org
release from `tinyconfig` plus a fragment: about 690 s on a cold cache, with
host flex, bison, libelf and GNU bc).

## Series, not version

The branch carries one kernel series for its life (v3.24: 6.18), so the
branch is the pin. Alpine publishing 6.18.56 for 6.18.55 is taken as it
comes: `guest/boot.sh` accepts `6.18.*-virt`, never an exact release, and
nothing hard-codes `uname -r` or the module directory (which carries the
release). The kernel and its modules always come from the same apk. A new
branch with another series needs `boot.sh`'s pattern updated (the failure
says so).

We pin the major.minor and let the patch version float (russ, 2026-10-18:
"if the Alpine precompiled kernels float with their patch version, and a
pinned one won't be available long-term, I don't want to switch to compiling
the kernel ourselves. We can change the pin, but when we do we'll pin to a
major+minor, and let the patch version float."). There is no from-source
kernel build; step 3.2 stays retired. Lanes' kernel versions may diverge,
and the 150G disk-cache cap covers that.

Planned for step 24.2 (Thursday 2026-10-22): branch v3.22 (`linux-virt` and
`linux-virt-dev` 6.12.x, supported until 2027-05-01), so the minimum
supported kernel is 6.12 LTS. `boot.sh` then accepts `6.12.*-virt`, and the
toolchain's UAPI headers come from the same branch's `linux-virt-dev` through
a genrule. Until 24.2 lands, this README describes 6.18 (v3.24).

## Modules

Alpine builds most drivers as modules (virtio_blk, fuse, ext4, xfs, btrfs,
nfs, device-mapper targets), so a guest loads what its test needs, and only
that: loading is the bulk of the boot time (measured: xfs about 2 s, ext4
0.85 s, jbd2 0.5 s, btrfs 0.5 s, virtio_blk 0.5 s under KVM; the whole set
5 s against 1.8 s for the minimum).

`qemu_test`, `qemu_test_matrix` and `qemu_cc_test` take `modules = [...]`.
What every test needs is the default: `fuse` always, and `virtio_blk` and
the filesystem modules of the test's `disks` (and of its `rootfs`). `modules`
adds to that. `test/qemu/scripts/mkmodules.py` builds, per distinct module
set, a small cpio archive with the modules and their dependencies
(`modules.dep`, plus `modules.softdep`: btrfs wants its checksum algorithms
loaded first), decompressed at build time; `run-qemu.sh` appends it to the
shared initramfs and `guest/init` runs `insmod` over `/etc/dcfs-modules`,
which lists them in load order. A module the kernel has built in is skipped
(an Alpine config change inside a branch never fails a test); an unknown
module fails the build with its name.

## The option list

`required_options.txt` lists the kernel options the tests rely on, each with
its reason (it was `kernel.config`, the build fragment).
`//third_party/linux:kernel_config_test` checks every one against the
package's `/boot/config-*`: built in or a module, never off (`=y` in the
list); the options nothing can load a module for (the console, virtio-mmio,
the initramfs, module support, the early mounts) are listed `=builtin` and
must be built in. To add a
requirement, add the line with the reason; if Alpine's kernel lacks it the
test fails, and the options of the kernel are Alpine's to choose, so the answer
is then to drop the need or to take a different kernel (not to patch one).
`CONFIG_DM_DUST` is the one option we gave up (Alpine does not build it;
Phase 11 uses dm-error and dm-flakey).

## What we do not control

Alpine's kernel has ACPI, EFI, many drivers and module signing
(`MODULE_SIG` on, not forced: our modules are the signed ones from the apk,
loaded by `insmod`). The bzImage is 12.6 MB (the old one 3.5 MB) and boots
in about the same time with the minimal module set (spike, 2026-10-07).
The kernel image and modules are in the Bazel output base; `bazel cquery
--output=files @alpine_linux_virt//:root/boot/vmlinuz-virt` names the file.

## Kernel matrix (not yet)

Testing the minimum supported kernel (6.9) as well would need a second
kernel with none of the options newer than 6.9 (`FUSE_IO_URING` is 6.14) and
a Bazel flag choosing the kernel in the `qemu_test` macros. Alpine's older
branches carry older series (v3.20: 6.6), so a second `alpine_package` of an
older branch is one candidate; nothing here does it yet.

## QEMU guest kernels

`//third_party/linux:qemu_6_18` and `:qemu_6_12` are x86-64 kernels that Bazel
builds from kernel.org tarballs (`@linux_6_18_tarball`, shared with UML,
6.18.68; `@linux_6_12_tarball`, 6.12.122, the latest 6.12 point release when
pinned). Nothing uses them yet (F1338 S4). `qemu_kernel.bzl` defines each:
`tinyconfig` plus the fragment `need_fragment` writes from the needs of
`qemu/provides.txt` (and, for 6.18, `qemu/provides_6_18.txt`: the needs a 6.12
kernel cannot provide), `qemu/runner.config` and the baseline of
`test/qemu/need_kernel_config.txt`. Everything is built in
(`CONFIG_MODULES` is off). The bzImage is gzip-compressed.

`:NAME_config_test` checks the built `.config` with `need_fragment --check`;
`:qemu_boot_test_6_18` and `_6_12` boot each kernel under today's QEMU (TCG,
microvm, qboot) with an initramfs of one static init and check the release
`uname` reports. Measured on a BuildBuddy executor: 6.18.55 boots to userspace
in 1.6 s under TCG, bzImage 4.7 MB; 6.12.122 in 1.7 s, 4.5 MB.

An x86-64 kernel always builds objtool (`HAVE_STATIC_CALL_INLINE` selects it),
which links libelf: the kernel links the static `libelf.a`, `libz.a` and
`libzstd.a` of `//third_party/debian:trixie_host_tree` (`libelf-dev`,
`zlib1g-dev` and `libzstd-dev` of the `trixie_host` set; `qemu_kernel.bzl`
links just those files and their headers into two directories of the build,
because the tree's `usr/include` also holds glibc's headers, which must not
come before the sysroot's). `qemu/eu_search.c` is the two functions of
elfutils' libeu that `libelf.a` calls and does not contain: no package of
`trixie_host` ships `libeu.a`, so the shim stays. The tools are the same
Debian wrappers as UML's, plus `dd`, `diff`, `install` and `pahole`.

## User-Mode Linux

`//third_party/linux:uml_6_18` is a User-Mode Linux (`ARCH=um`) kernel that
Bazel builds from the pinned kernel.org 6.18.68 tarball (`MODULE.bazel`,
`@linux_6_18_tarball`, sha256 pinned). It is the guest of tests that need a
kernel but not KVM, so they run on a BuildBuddy executor. The only 6.x UML
that works there is 6.16 or later in seccomp mode: 6.12's UML has only ptrace
mode, which crashed on executors with AMX. Boot with `seccomp=on`, so a host
that cannot do it fails loudly where `auto` would fall back to ptrace.

`//third_party/linux:uml_smoke_test` boots it with a root of one host
directory (`rootfstype=hostfs`) and a static init, and checks the release
`/proc/version` reports, `fuse` in `/proc/filesystems`, and the seccomp line
of UML's startup. The guest powers itself off; the only limit is Bazel's.

**Adding a kernel.** One more `uml_kernel(name, tarball, config_fragments)`
call in `BUILD.bazel` (`linux.bzl`) and one `http_file` in `MODULE.bazel` with
the release's sha256 (and its row in `tools/sbom/pins.json`). Fragments are
`uml/*.config`, each option with the reason it is there. `uml/baseline.config`
lists what every guest test needs, so nothing rests on the ARCH=um defconfig
or on a default (the defconfig has PID_NS off, and the EXPERT option changes
defaults); `uml/needs.config` holds the options of the needs the tests
declare (modules today: `test/qemu/modules.bzl`, `CTHON04_MODULES` in
`test/qemu/BUILD.bazel`; the need names follow the list another change is
adding), one group under each need's name, and says which needs UML can never
meet. Each option is in one fragment only. Build `:NAME_config` alone to try a
fragment: it fails, naming the line, when Kconfig drops or changes an option
a fragment sets or two fragments set one option, and the kernel action
checks the same lines again on the `.config` it ends up with. `uml_kernel`
is a wrapper of `linux_kernel(name, arch, tarball, fragments, base, kbuild,
make_target, outputs, toolchain, extra_tools, patches)` (`linux.bzl`): `arch`
is make's ARCH, `base` the make target that writes the starting `.config`
(`defconfig`, `tinyconfig`), `kbuild` the package of the build's tools
(`//third_party/debian`), `outputs`
the files of the build tree to keep and `toolchain` the make arguments that
name the compiler and linker. A QEMU kernel built from source is the same
rule with `arch = "x86_64"`, `base = "tinyconfig"`, fragments from
`kernel_fragment`, `make_target = "bzImage"`, `LLVM=1` as its `toolchain`
and the llvm binutils as `extra_tools` (`qemu_kernel.bzl`; the QEMU tests
still use Alpine's kernel, above).

**What the build uses of the host.** Only what the repository declares: the
pinned clang (`@dcfs_llvm`, with its glibc sysroot) compiles the kernel,
GNU ld links it, and make, perl, tar, xz, gzip, binutils, coreutils,
findutils, sed, grep, gawk, diffutils, libc-bin's getconf and flex, bison,
bc and m4 are Debian 13's (`//third_party/debian`, the `trixie_host` tree
run through its glibc loader; third_party/debian/README.md). The
action's PATH holds the clang directory and the wrappers directory of that
package, nothing of the executor's image:
`uml_toolenv_test` checks that every tool of `_USED` resolves to the pinned
LLVM or a Debian wrapper, and that git, python3 (of the UML kernels), a second
compiler or linker, pahole, rustc and bindgen are "not found" (git and python3
are run by the build, in `scripts/setlocalversion` and a Kconfig probe, and
kept out so the answer is fixed). The QEMU kernels have BTF (F1541), and so
pahole and a python3 of their own (`//third_party/debian:python3`, a pinned
python3.13 with a tree of its own: `resolve_btfids` runs `scripts/bpf_doc.py`);
`uml_toolenv_test` also lists every script the kernel could exec and requires
its `#!` interpreter to be `/usr/bin/env` (which finds a wrapper by the PATH),
`/bin/sh` or `/bin/bash`: the build takes the execute permission off every
other script (`_DEFANG`), so an absolute `#!/usr/bin/perl` fails and never
runs the image's perl. What stays the host's: `/bin/bash` (the genrule's shell),
`/bin/sh` (make's shell and `CONFIG_SHELL`), the kernel and its loader and
glibc, which run clang and the Debian wrappers. The Debian packages are
pinned by the snapshot (`third_party/debian/README.md`), so the kernel's
bytes depend on clang (pinned) and on GNU ld (trixie's binutils). Notes from
building it:
the kernel is compiled with `KCFLAGS=-momit-leaf-frame-pointer`, because
clang with `CONFIG_FRAME_POINTER` gives `stub_signal_restorer` a `push %rbp`
before its `rt_sigreturn`, which the stub must not have, and every guest
process then crashes in seccomp mode; ld.lld could not be used for the final
link (it places the libc's orphan sections after the data without page
alignment, so segments share pages, and puts a static link's IRELATIVE
relocations where glibc does not look).
The action asks for 16 CPUs (`EstimatedCPU`). The kernel is linked
statically (`CONFIG_STATIC_LINK`, against the sysroot's glibc 2.41
`libc.a`), so a cached copy runs on a host with another glibc; the smoke
test checks that the ELF has no `PT_INTERP`. Two uncached remote builds of the same inputs gave
the same sha256 (37f9b274...c95c1, measured 2026-12-13).

**What differs from the QEMU kernel.**

- Not SMP: 6.18's `arch/um/Kconfig` limits `NR_CPUS` to 1 (SMP arrives in
  6.19). A test needing two CPUs runs under QEMU.
- No modules (`# CONFIG_MODULES is not set`): everything is built in, so a
  guest has no `insmod` step and `modules = [...]` means nothing there.
- No BTF and no kprobes: cost_attribution cannot run on UML.
- Disks are `ubdN=FILE` (`/dev/ubdX`), not virtio-blk (`/dev/vdX`).
- Time travel is built in (`UML_TIME_TRAVEL_SUPPORT`, which needs `CONFIG_SMP`
  off, as 6.18 has it) and off: a guest that boots without `time-travel` on
  the command line runs as a kernel without the option (the mode stays
  `TT_MODE_OFF`; `arch/um/kernel/time.c` and `process.c` take the same
  branches). It is one kernel, not two.

**Running a guest test on it.** `qemu_cc_test(..., uml = True)` also declares
`<name>_uml`: the same test binary in the same initramfs, run by
`test/qemu/uml_runner.cc` with the kernel above. The runner makes the disks
as `ubdN` files with the same mkfs tools as `run-qemu.sh`, appends to the
initramfs a small archive (`uml_guest.cc` as `/init`, which links
`/dev/vd<letter>` to each `/dev/ubd<letter>` and runs the guest's own init as
`/init.qemu`, and as `/bin/reboot`, which powers off where busybox's would
restart the kernel) and decides the verdict by the console as `run-qemu.sh
--unit` does. It refuses a test whose rows in `test/qemu/test_needs.txt` name
a need that `test/qemu/uml_provides.txt` lacks. It has no time limit of its
own: the target has the one limit of every guest test, and a run that reaches
it shows as a Bazel timeout, not as `run-qemu.sh`'s HANG-SUSPECTED.
The runner holds no cost budget: the disks' and the daemon's counts are
reports, and so is the CPU time.

Two things a `uml = True` test does not tell. A module a test uses without
declaring it fails under QEMU (guest/init's modprobe trap names it), and
passes under UML, where everything is built in. And a test that names a disk
by its `vd` name in `/sys` (`virtio_disk_names`) fails there, since UML's disk
is `ubd`; reading the disk's counters (`io_counters`) works, UML counting a
known workload as QEMU does (`disk_counters_test`: 100 reads, 12800 sectors,
6553600 bytes in both).
