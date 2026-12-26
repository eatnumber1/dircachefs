<!-- SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 -->
# Running the tests

What the tests establish, and what they do not, is in
[testing.md](testing.md); what CI runs is in [ci.md](ci.md).

Every test, unit tests included, runs as root inside a QEMU guest booted
from the project's own minimal kernel. There is no host-side test
execution: dcfs needs root, `open_by_handle_at`, `FS_IOC_GETFSUUID` and
FUSE passthrough, none of which a development host can be assumed to have.
Guests boot in about a second with KVM (QEMU `microvm`, direct kernel
boot), so `bazel test //...` is dominated by compilation, not booting.
`test/qemu/README.md` has the full details.

## One-time setup

1. Install `truncate` (coreutils; creates the scratch-disk images). QEMU,
   the mkfs tools, its qboot firmware and busybox are Debian trixie
   packages pinned to a snapshot and fetched by Bazel
   (`//third_party/debian`), and the test kernels are built by Bazel from
   kernel.org's releases (`//third_party/linux`); there is no host QEMU,
   qboot, busybox or manual kernel build step any more -- see
   `test/qemu/README.md`.
2. Get write access to `/dev/kvm`: `sudo usermod -aG kvm "$USER"`, then log
   in again. KVM is optional: without it QEMU falls back to software
   emulation (TCG), 2-9x slower (`DCFS_FORCE_TCG=1` forces this).
3. For `nfs_test` only, the small Debian root image it chroots into is
   built by Bazel from a pinned package set
   (`third_party/debian/scripts/mkrootfs.py`, with Debian's `mke2fs` and
   `debugfs`; no host tool, no root):

   ```bash
   bazel build //third_party/debian:rootfs
   ```

   See `third_party/debian/README.md` for the pin and package list.

## The `kvm` group and the Bazel server

The tests' QEMU processes benefit from `/dev/kvm` (without it they fall
back to TCG), and they inherit the groups of
Bazel's long-lived server, not of your shell. Join the `kvm` group and log
in again before the first `bazel test`; if a server was started without the
group, run `bazel shutdown` so that the next invocation starts one that has
it.

## Running tests

```bash
bazel test //...                                     # everything
bazel test //dcfs:metadata_cache_test                # one unit test
bazel test //test/qemu:write_test --test_output=streamed
bazel test --config=asan //dcfs:all                  # under ASan
bazel test --config=ubsan //dcfs:all                 # under UBSan
```

`--test_output=streamed` shows a guest's console as it runs. Afterwards,
each test's output is in `bazel-testlogs/<package>/<target>/test.log`, and
the guest's serial console (including dcfs's own log, for the end-to-end
tests) in `bazel-testlogs/<package>/<target>/test.outputs/serial.log`.

## What is tested

- **Unit tests** (`dcfs/*_test.cc`, Bazel macro `qemu_cc_test`): the
  SQLite wrapper, schema migration, the metadata cache, the backing layer,
  file handles, filesystem identity, the clone of SOURCE, the syscall
  wrappers (including fault injection through link-time wrappers), and
  status and errno handling. Tests that need real filesystem semantics get
  a scratch ext4 disk.
- **End-to-end tests** (`test/qemu/guest/*.sh`, macro `qemu_test`) run the
  real daemon against a scratch ext4 disk and check every result both
  through the mount and directly on the backing filesystem. Many of them
  also read `/sys/block/<dev>/stat` to prove that a warm metadata pass
  reads zero sectors from the backing disk, including after a restart:
  `readonly_test`, `passthrough_test`, `lifecycle_test`, `handles_test`,
  `setattr_test`, `create_test`, `rename_test`, `write_test`,
  `credentials_test`, `crash_test`, `power_test`, `release_leak_test`,
  `readdir_boundary_test`, `removed_test`, `boundary_test`, `names_test`,
  `nfs_test` and `boot_test`.
  [`docs/design.md`](design.md#test-strategy) says what each one
  proves.
- **POSIX conformance**: `pjdfstest_test_<fstype>` runs all of pjdfstest
  (about 8800 checks, as root and as unprivileged users) through dcfs, in four
  shards of one guest each, and fails on any failure the backing filesystem
  does not have too (`pjdfstest_<shard>_native_test_<fstype>` runs the suite
  on the backing with no dcfs and checks its failures against a checked-in
  list). Today the runs with and without dcfs fail the same 28 checks on ext4,
  30 on xfs and 32 on btrfs, none of them dcfs-specific. See
  `docs/conformance.md`. Each shard is a few minutes.

Bugs get a regression test first: the test is shown to fail on the
unfixed code, then the fix makes it pass.

## Reproducible build

`bazel run //tools:reproducible_build` builds the shipped `//dcfs:main` and
`//man:dcfs.8` from two copies of the repository at different paths, in two
Bazel output bases (one with its own repository contents cache) and without a
disk cache, and fails unless the outputs are byte-identical (it prints the
strings that differ). CI runs it as the `reproducible` job. The binary builds
against a pinned glibc and Linux headers (the Debian sysroot of `@dcfs_llvm`,
step 7.1b) and the compiler runs on pinned libraries; the host's glibc, which
runs clang and lld, is what is left of the host, so the comparison should hold
across hosts as well (only one host has been measured).
They are identical with nothing special: the
toolchain redacts `__DATE__`/`__TIME__`, compiles with paths relative to the
execroot, and the man page carries no date.

## Coverage

```sh
bazel coverage --config=presubmit //...      # or a single test: bazel coverage //dcfs:status_test
```

Clang's source-based coverage (the pinned toolchain's `coverage` feature) of
the project's code (`dcfs/`, `bench/`, `tools/`; not the tests and not external
repositories), unit and end-to-end tests alike. The combined lcov report is
`bazel-out/_coverage/_coverage_report.dat` (`$(bazel info output_path)/_coverage/`);
a test's own is `bazel-testlogs/<package>/<test>/coverage.dat`. Render one
with `genhtml` if you want a browsable view. How it works: the guest runs the
instrumented binaries, which write `.profraw` files to `/cov`; `guest/init`
tars them onto an extra virtio disk, `run-qemu.sh` merges them
(`llvm-profdata`) and exports lcov (`llvm-cov`) into Bazel's `COVERAGE_DIR`
(`test/qemu/README.md`, "Coverage"). The profiles are written in LLVM's
continuous mode (`%c`, counters mapped into the profile file), so a daemon
that a test SIGTERMs or SIGKILLs still leaves a complete profile; only a guest
that is itself cut off (a power-cut test ending the VM) loses its processes'.
The report covers the small and medium tiers only (`--config=presubmit`):
the large and enormous tests, and the trace-validation tests, are not in it.
CI publishes it as the `coverage-lcov` artifact (dcfs, bench and tools only);
the gate below runs only there. The baseline (small and medium tiers) is
`dcfs/coverage_baseline.txt`: today 97.69% of the lines and 85.16% of the
branches of `dcfs/*.cc`.

The gate (`//tools:coverage_gate_tool`, run by `.github/ci/coverage.sh`
in the CI coverage job only, not in the local tiers): `dcfs/*.cc` line and
branch coverage of the published report must not fall below the committed
baseline `dcfs/coverage_baseline.txt` (`lines 97.69` and `branches 85.16` today,
two decimals). Below it on either, the job fails with the numbers. Above it by
0.1 or more on either, the job passes and prints (and adds to the job summary) a
note, `raise dcfs/coverage_baseline.txt to X / Y`: the baseline only moves up,
in a later commit, and a rise never turns a push red (0.1 is the tolerance for
noise). That commit cites the run in its message, as `Coverage-run:` with the
two values and where the run is, and `gated_files_tool` (the
coverage-baseline check) refuses a change of the baseline at merge that
lowers a value or raises one to anything but a cited run.
`bench/` and `tools/` (`fhtest.c` and `testutil.c` are test helpers) are
printed, not gated. Self-check:
`//tools:coverage_gate_test` runs the gate over canned lcovs below,
equal to, within tolerance of and above a canned baseline (above passes with
the note).
