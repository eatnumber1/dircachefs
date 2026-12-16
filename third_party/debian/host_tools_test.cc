// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Each Debian host tool runs something real through its debian_tool wrapper.
// Versions are checked to the series only: a snapshot bump moves the patch
// level and must not fail a test. The host's own copy of a tool or of its data
// can hide a file missing from the tree, so the structural assertions (what
// @INC holds, what the loader's environment leaves) guard against a host leak
// on any machine. HOST_TOOLS is `name=path` for every wrapper, space-separated;
// PROBE_OBJECT is an object file with DWARF; TREE is the tree they run.
#include <sys/types.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs::debian {
namespace {

namespace fs = std::filesystem;

using ::absl_testing::IsOk;
using script_test::Outcome;
using ::testing::ContainsRegex;
using ::testing::HasSubstr;
using ::testing::Not;

using Args = std::vector<std::string>;
using Environment = std::vector<std::pair<std::string, std::string>>;

constexpr off_t kMebibyte = 1 << 20;
// The image sizes of the S0 measurements (s0-m1-m7-2026-12-15.md, 1.1): the
// files are sparse, and mkfs.xfs wants at least 300 MiB.
constexpr off_t kExt4Image = 16 * kMebibyte;
constexpr off_t kBtrfsImage = 128 * kMebibyte;
constexpr off_t kXfsImage = 400 * kMebibyte;
// Where a command not found exits (the shells' convention).
constexpr int kNotFound = 127;

class HostToolsTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string tools = script_test::Env("HOST_TOOLS");
    for (std::string_view entry :
         absl::StrSplit(tools, ' ', absl::SkipEmpty())) {
      std::pair<std::string, std::string> pair =
          absl::StrSplit(entry, absl::MaxSplits('=', 1));
      tools_[pair.first] = fs::absolute(pair.second).string();
    }
    const auto *info = testing::UnitTest::GetInstance()->current_test_info();
    ASSERT_OK_AND_ASSIGN(tmp_, script_test::NewDirectory(info->name()));
  }

  // Runs the wrapper `name` with an environment of its own (and `extra`), the
  // test's directory as the working directory and `input` on standard input.
  Outcome Try(const std::string &name, const Args &args,
              const std::string &input = "", const Environment &extra = {}) {
    auto tool = tools_.find(name);
    EXPECT_NE(tool, tools_.end()) << "no wrapper " << name;
    if (tool == tools_.end()) {
      return {};
    }
    std::string input_file;
    if (!input.empty()) {
      input_file = Path("stdin");
      EXPECT_THAT(script_test::WriteFile(input_file, input), IsOk());
    }
    std::map<std::string, std::string> merged = {
        {"PATH", "/nonexistent"}, {"HOME", tmp_}, {"TMPDIR", tmp_}};
    for (const auto &[name, value] : extra) {
      merged[name] = value;
    }
    Environment environment(merged.begin(), merged.end());
    script_test::Options options;
    options.stdin_file = input_file;
    options.directory = tmp_;
    options.environment = environment;
    options.replace_environment = true;
    absl::StatusOr<Outcome> outcome =
        script_test::RunScript(tool->second, args, options);
    EXPECT_THAT(outcome, IsOk());
    return outcome.ok() ? *outcome : Outcome{};
  }

  // Runs it and expects exit status 0; the output.
  std::string Ok(const std::string &name, const Args &args,
                 const std::string &input = "") {
    Outcome outcome = Try(name, args, input);
    EXPECT_EQ(outcome.exit_code, 0)
        << name << " " << absl::StrJoin(args, " ") << "\n"
        << outcome.output;
    return outcome.output;
  }

  std::string Path(const std::string &name) const {
    return absl::StrCat(tmp_, "/", name);
  }

  std::string Sparse(const std::string &name, off_t bytes) {
    std::string path = Path(name);
    EXPECT_THAT(script_test::WriteFile(path, ""), IsOk());
    fs::resize_file(path, static_cast<std::uintmax_t>(bytes));
    return path;
  }

  // Every path of a QEMU module (a .so in a directory named qemu) that
  // qemu-system-x86_64 run with `args` opens, tests the existence of or stats,
  // found or not, from any directory, in the order it first does. The
  // wrapper runs under the strace of Alpine's package (musl, so through its
  // loader), because the trixie host tree has none.
  std::vector<std::string> ModulePaths(const Args &args,
                                       const std::string &input = "") {
    std::string strace = fs::absolute(script_test::Env("STRACE")).string();
    std::string root = fs::path(strace).parent_path().parent_path().string();
    std::string trace = Path("modules.strace");
    Args command = {"--library-path",
                    absl::StrCat(root, "/lib:", root, "/usr/lib"),
                    strace,
                    "-f",
                    "-qq",
                    "-e",
                    "trace=%file",
                    "-o",
                    trace,
                    tools_.at("qemu-system-x86_64")};
    command.insert(command.end(), args.begin(), args.end());
    std::string input_file = Path("stdin");
    EXPECT_THAT(script_test::WriteFile(input_file, input), IsOk());
    Environment environment = {
        {"PATH", "/nonexistent"}, {"HOME", tmp_}, {"TMPDIR", tmp_}};
    script_test::Options options;
    options.stdin_file = input_file;
    options.directory = tmp_;
    options.environment = environment;
    options.replace_environment = true;
    absl::StatusOr<Outcome> outcome = script_test::RunScript(
        fs::absolute(script_test::Env("STRACE_LOADER")).string(), command,
        options);
    EXPECT_THAT(outcome, IsOk());
    EXPECT_EQ(outcome.ok() ? outcome->exit_code : -1, 0)
        << (outcome.ok() ? outcome->output : "");
    absl::StatusOr<std::string> text = script_test::ReadFile(trace);
    EXPECT_THAT(text, IsOk());
    std::vector<std::string> paths;
    for (std::string_view line :
         absl::StrSplit(text.ok() ? *text : "", '\n', absl::SkipEmpty())) {
      // The path is the first quoted string of a file call.
      std::vector<std::string_view> parts = absl::StrSplit(line, '"');
      if (parts.size() < 2) {
        continue;
      }
      std::string path(parts[1]);
      if (absl::StrContains(path, "/qemu/") && absl::EndsWith(path, ".so") &&
          std::find(paths.begin(), paths.end(), path) == paths.end()) {
        paths.push_back(path);
      }
    }
    return paths;
  }

  std::map<std::string, std::string> tools_;
  std::string tmp_;
};

TEST_F(HostToolsTest, QemuLoadsItsFirmwareFromTheTree) {
  EXPECT_THAT(
      Ok("qemu-system-x86_64", {"-version"}),
      ContainsRegex("^QEMU emulator version 10\\.0\\.[0-9]+ \\(Debian"));
  // SeaBIOS is in usr/share/seabios and qboot in usr/share/qemu: a wrapper
  // with fewer than two -L cannot load the PC BIOS.
  for (const Args &machine :
       {Args{"-M", "pc"}, Args{"-M", "microvm", "-bios", "qboot.rom"}}) {
    Args args = machine;
    for (const char *arg : {"-S", "-nodefaults", "-display", "none", "-monitor",
                            "stdio", "-m", "16"}) {
      args.emplace_back(arg);
    }
    Outcome outcome = Try("qemu-system-x86_64", args, "quit\n");
    EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
    EXPECT_THAT(outcome.output, Not(HasSubstr("could not load")));
  }
}

// The alsa audio backend is a module (usr/lib/.../qemu/audio-alsa.so); without
// QEMU_MODULE_DIR only the built-in drivers are listed. On a machine with its
// own QEMU, QEMU also tries that one's modules for the drivers the tree does
// not have (audio-jack), refuses them and aborts after printing the list: on
// such a machine this fails, which is the host leak it is there to find.
TEST_F(HostToolsTest, QemuLoadsItsModulesFromTheTree) {
  std::string output = Ok("qemu-system-x86_64", {"-audiodev", "help"});
  EXPECT_THAT(output, ContainsRegex("(^|\n)alsa\n"));
}

// QEMU searches QEMU_MODULE_DIR (the tree's) and then the directory it was
// built for, /usr/lib/x86_64-linux-gnu/qemu, which is the host's own QEMU on a
// machine that has one; nothing turns that second search off. So the guests'
// machine is checked to need no module at all: none of the optional parts
// (display, audio, USB, ...) are in its devices, and a module opened from any
// directory, or looked for and not found, fails this and names the path. The
// devices are those of test/qemu/scripts/run-qemu.sh: the microvm machine
// with virtio-mmio disks (raw and qcow2) and a virtio-scsi disk.
TEST_F(HostToolsTest, TheGuestsQemuOpensNoModule) {
  std::string raw = Sparse("raw.img", kExt4Image);
  std::string scsi = Sparse("scsi.img", kExt4Image);
  std::string qcow2 = Path("overlay.qcow2");
  Ok("qemu-img", {"create", "-q", "-f", "qcow2", qcow2, "8M"});
  Args args = {"-M",
               absl::StrJoin({"microvm", "x-option-roms=off", "pit=on",
                              "pic=on", "rtc=on", "isa-serial=on", "acpi=off"},
                             ","),
               "-bios",
               "qboot.rom",
               "-nodefaults",
               "-no-user-config",
               "-display",
               "none",
               "-no-reboot",
               "-serial",
               "null",
               "-monitor",
               "stdio",
               "-S",
               "-accel",
               "tcg",
               "-cpu",
               "max",
               "-m",
               "192",
               "-smp",
               "2",
               "-global",
               "virtio-device.event_idx=off",
               "-drive",
               "id=a,file=" + raw + ",format=raw,if=none",
               "-device",
               "virtio-blk-device,drive=a",
               "-drive",
               "id=b,file=" + qcow2 + ",format=qcow2,if=none",
               "-device",
               "virtio-blk-device,drive=b",
               "-device",
               "virtio-scsi-device,id=scsi0",
               "-drive",
               "id=c,file=" + scsi + ",format=raw,if=none",
               "-device",
               "scsi-hd,drive=c,bus=scsi0.0,scsi-id=0,lun=0"};
  EXPECT_THAT(ModulePaths(args, "quit\n"), testing::IsEmpty());
}

// The check above can fail: a device that is a module (the virtio GPU) makes
// QEMU open it from the tree, and that path is reported.
TEST_F(HostToolsTest, ModuleOpensAreSeen) {
  std::string tree = fs::canonical(script_test::Env("TREE")).string();
  std::vector<std::string> paths = ModulePaths(
      {"-nodefaults", "-no-user-config", "-display", "none", "-S", "-M",
       "microvm", "-device", "virtio-gpu-device", "-monitor", "stdio"},
      "quit\n");
  EXPECT_THAT(paths, testing::Contains(
                         absl::StrCat(tree, "/usr/lib/x86_64-linux-gnu/qemu/",
                                      "hw-display-virtio-gpu.so")));
}

TEST_F(HostToolsTest, QemuImgMakesAnOverlay) {
  std::string base = Path("base.qcow2");
  std::string top = Path("top.qcow2");
  Ok("qemu-img", {"create", "-q", "-f", "qcow2", base, "8M"});
  Ok("qemu-img",
     {"create", "-q", "-f", "qcow2", "-b", base, "-F", "qcow2", top});
  std::string info = Ok("qemu-img", {"info", top});
  EXPECT_THAT(info, HasSubstr("file format: qcow2"));
  EXPECT_THAT(info, HasSubstr("virtual size: 8 MiB"));
  EXPECT_THAT(info, HasSubstr("backing file: " + base));
  EXPECT_THAT(Ok("qemu-img", {"--version"}),
              ContainsRegex("^qemu-img version 10\\.0\\."));
}

TEST_F(HostToolsTest, Ext4IsMadeAndChecked) {
  std::string image = Sparse("e.img", kExt4Image);
  ASSERT_THAT(script_test::WriteFile(Path("files/hello"), "hi\n"), IsOk());
  Ok("mke2fs", {"-q", "-F", "-t", "ext4", "-d", Path("files"), image});
  Ok("e2fsck", {"-fn", image});
  EXPECT_THAT(Ok("dumpe2fs", {"-h", image}),
              ContainsRegex("Filesystem features:[^\n]*extent"));
  // debugfs prints its version first.
  EXPECT_THAT(Ok("debugfs", {"-R", "cat /hello", image}),
              ContainsRegex("\nhi\n$"));
  EXPECT_THAT(Try("mke2fs", {"-V"}).output, ContainsRegex("^mke2fs 1\\.47\\."));
}

// mke2fs makes the file system its argv[0] names: mkfs.ext4 makes ext4 with no
// -t.
TEST_F(HostToolsTest, MkfsExt4MakesExt4) {
  std::string image = Sparse("e4.img", kExt4Image);
  Ok("mkfs.ext4", {"-q", "-F", image});
  EXPECT_THAT(Ok("dumpe2fs", {"-h", image}),
              ContainsRegex("Filesystem features:[^\n]*extent"));
}

TEST_F(HostToolsTest, XfsIsMadeAndRepaired) {
  std::string image = Sparse("x.img", kXfsImage);
  Ok("mkfs.xfs", {"-q", image});
  Ok("xfs_repair", {"-n", image});
  EXPECT_THAT(Ok("mkfs.xfs", {"-V"}),
              ContainsRegex("^mkfs\\.xfs version 6\\."));
}

TEST_F(HostToolsTest, BtrfsIsMadeAndChecked) {
  std::string image = Sparse("b.img", kBtrfsImage);
  Ok("mkfs.btrfs", {"-q", image});
  Ok("btrfs", {"check", image});
  EXPECT_THAT(Ok("btrfs", {"--version"}), ContainsRegex("^btrfs-progs v6\\."));
}

// pahole -C exits 1 on an object without BTF (it reads BTF first), so only
// what it prints is checked; encoding BTF is what the kernel build does.
TEST_F(HostToolsTest, PaholeReadsDwarfAndEncodesBtf) {
  std::string object = fs::absolute(script_test::Env("PROBE_OBJECT")).string();
  EXPECT_THAT(Ok("pahole", {"--version"}), ContainsRegex("^v1\\.[0-9]+\n$"));
  EXPECT_THAT(Try("pahole", {"-C", "ProbeStruct", object}).output,
              HasSubstr("struct ProbeStruct {"));
  std::string btf = Path("probe.btf");
  Ok("pahole", {"--btf_encode_detached=" + btf, object});
  ASSERT_TRUE(fs::exists(btf));
  EXPECT_GT(fs::file_size(btf), 0U);
}

TEST_F(HostToolsTest, BusyboxHasTheAppletsTheGuestUses) {
  std::vector<std::string> applets =
      absl::StrSplit(Ok("busybox", {"--list"}), '\n', absl::SkipEmpty());
  for (const char *applet : {"sh", "ls", "mount", "insmod"}) {
    EXPECT_THAT(applets, testing::Contains(applet));
  }
  EXPECT_EQ(Ok("busybox", {"echo", "ok"}), "ok\n");
}

// F1338 S7 makes this busybox the host_tools one: every applet the host
// scripts run (//test/qemu:host_tools, the APPLETS file DCFS_HOST_TOOLS names)
// must be in it.
TEST_F(HostToolsTest, BusyboxHasTheAppletsTheHostScriptsRun) {
  std::vector<std::string> have =
      absl::StrSplit(Ok("busybox", {"--list"}), '\n', absl::SkipEmpty());
  std::ifstream list(script_test::Env("DCFS_HOST_TOOLS"));
  ASSERT_TRUE(list.is_open());
  std::vector<std::string> missing;
  for (std::string applet; std::getline(list, applet);) {
    if (!applet.empty() && std::ranges::find(have, applet) == have.end()) {
      missing.push_back(applet);
    }
  }
  EXPECT_THAT(missing, testing::IsEmpty());
}

TEST_F(HostToolsTest, GawkAndPatchelfRun) {
  EXPECT_EQ(Ok("gawk", {"BEGIN { print 1 + 2 }"}), "3\n");
  // gawk's search paths default to the host's directories.
  std::string tree = fs::canonical(script_test::Env("TREE")).string();
  EXPECT_THAT(Ok("gawk", {R"(BEGIN { print ENVIRON["AWKPATH"];
                              print ENVIRON["AWKLIBPATH"] })"}),
              ContainsRegex("^" + tree + "/[^\n]*\n" + tree + "/[^\n]*\n$"));
  EXPECT_EQ(Ok("gawk", {"-l", "ordchr", R"(BEGIN { print ord("A") })"}),
            "65\n");
  EXPECT_EQ(Ok("gawk", {R"(@include "join"
BEGIN { a[1] = "x"; a[2] = "y"; print join(a, 1, 2, "-") })"}),
            "x-y\n");
  EXPECT_THAT(Ok("patchelf", {"--version"}), ContainsRegex("^patchelf 0\\."));
}

TEST_F(HostToolsTest, MakeRunsAMakefile) {
  ASSERT_THAT(
      script_test::WriteFile(Path("Makefile"), "out.txt:\n\techo built > $@\n"),
      IsOk());
  Ok("make", {"-C", tmp_});
  absl::StatusOr<std::string> built = script_test::ReadFile(Path("out.txt"));
  ASSERT_THAT(built, IsOk());
  EXPECT_EQ(*built, "built\n");
}

// perl's built-in @INC names /etc/perl and /usr/..., which a loader-run perl
// would read from the host (its XS modules are another version's), and $^X is
// /proc/self/exe: the loader.
TEST_F(HostToolsTest, PerlSeesOnlyTheTreeAndRunsItselfAsTheWrapper) {
  std::string tree = fs::canonical(script_test::Env("TREE")).string();
  std::string inc = Ok("perl", {"-e", R"(print join("\n", @INC), "\n")"});
  for (std::string_view entry : absl::StrSplit(inc, '\n', absl::SkipEmpty())) {
    EXPECT_THAT(std::string(entry), testing::StartsWith(tree + "/"));
  }
  EXPECT_THAT(inc, Not(HasSubstr("/etc/perl")));
  std::string self = Ok("perl", {"-e", "print $^X"});
  EXPECT_EQ(fs::path(self).filename(), "perl");
  EXPECT_THAT(self, Not(HasSubstr("ld-linux")));
  EXPECT_EQ(Ok("perl", {"-e", "print `$^X -e 'print 5'`"}), "5");
}

TEST_F(HostToolsTest, PerlFindsItsOwnModules) {
  EXPECT_THAT(Ok("perl", {"-MConfig", "-MFile::Find", "-MData::Dumper", "-e",
                          R"(print "$Config{version}\n")"}),
              ContainsRegex("^5\\.40\\.[0-9]+\n$"));
}

// python3 is the kernel build's alone (its own tree, trixie_python_tree). A
// loader-run python3 would take its prefix from /proc/self/exe (the loader), so
// the wrapper names the stdlib itself; sys.path must hold nothing outside the
// tree (no /usr/lib/python3, no user site, no script directory), and
// sys.executable is the wrapper, so a script that runs sys.executable runs
// python3 again.
TEST_F(HostToolsTest, Python3SeesOnlyItsTreeAndRunsItselfAsTheWrapper) {
  std::string tree = fs::canonical(script_test::Env("PYTHON_TREE")).string();
  std::string path =
      Ok("python3", {"-c", "import sys; print(*sys.path, sep='\\n')"});
  int entries = 0;
  for (std::string_view entry : absl::StrSplit(path, '\n', absl::SkipEmpty())) {
    EXPECT_THAT(std::string(entry), testing::StartsWith(tree + "/"));
    ++entries;
  }
  EXPECT_GT(entries, 0);
  EXPECT_THAT(path, Not(HasSubstr("/etc/")));
  std::string self = Ok("python3", {"-c", "import sys; print(sys.executable)"});
  EXPECT_EQ(fs::path(absl::StripAsciiWhitespace(self)).filename(), "python3");
  EXPECT_THAT(self, Not(HasSubstr("ld-linux")));
  EXPECT_EQ(
      Ok("python3", {"-c",
                     "import subprocess, sys; print(subprocess.check_"
                     "output([sys.executable, '-c', 'print(5)']).decode())"}),
      "5\n\n");
}

// A script's own directory and the working directory are not on sys.path
// either (PYTHONSAFEPATH): the kernel's scripts import only the stdlib, and a
// planted module must not be found.
TEST_F(HostToolsTest, Python3DoesNotImportFromTheScriptOrTheWorkingDirectory) {
  ASSERT_THAT(script_test::WriteFile(Path("planted.py"), "print('planted')\n"),
              IsOk());
  ASSERT_THAT(script_test::WriteFile(Path("run.py"), "import planted\n"),
              IsOk());
  EXPECT_NE(Try("python3", {Path("run.py")}).exit_code, 0);
  EXPECT_NE(Try("python3", {"-c", "import planted"}).exit_code, 0);
}

// What scripts/bpf_doc.py of the kernel needs, as a script of the same shape:
// argparse, re, sys, os and subprocess, a class hierarchy and a printer.
TEST_F(HostToolsTest, Python3RunsAKernelDocScript) {
  ASSERT_THAT(script_test::WriteFile(Path("doc.py"), R"(#!/usr/bin/env python3
import argparse, os, re, subprocess, sys
class Printer:
    def __init__(self, parser):
        self.parser = parser
    def print_header(self):
        print('#define FN(x) x')
parser = argparse.ArgumentParser(description='bpf_doc-like')
parser.add_argument('--header', action='store_true')
args = parser.parse_args()
words = re.findall(r'[a-z]+', 'bpf probe read')
Printer(parser).print_header()
print(len(words), os.path.basename('/a/b'))
print(subprocess.run([sys.executable, '-c', 'print(1)'],
                     capture_output=True, text=True).stdout.strip())
)"),
              IsOk());
  EXPECT_EQ(Ok("python3", {Path("doc.py"), "--header"}),
            "#define FN(x) x\n3 b\n1\n");
}

// Every extension module of the tree loads: lib-dynload is dlopen'd, so
// ld.so --list of python3 does not see its libraries.
TEST_F(HostToolsTest, Python3LoadsItsExtensionModules) {
  EXPECT_EQ(Ok("python3", {"-c",
                           "import _ssl, _sqlite3, _ctypes, zlib, bz2, lzma, "
                           "pyexpat, readline, _hashlib, _uuid; print('ok')"}),
            "ok\n");
}

TEST_F(HostToolsTest, BisonAndFlexFindTheirM4) {
  ASSERT_THAT(script_test::WriteFile(Path("g.y"), "%%\ns: ;\n"), IsOk());
  Ok("bison", {"-o", Path("g.c"), Path("g.y")});
  EXPECT_THAT(script_test::ReadFile(Path("g.c")),
              absl_testing::IsOkAndHolds(HasSubstr("yyparse")));
  ASSERT_THAT(script_test::WriteFile(Path("l.l"), "%%\n.  ;\n"), IsOk());
  Ok("flex", {"-o", Path("l.c"), Path("l.l")});
  EXPECT_THAT(script_test::ReadFile(Path("l.c")),
              absl_testing::IsOkAndHolds(HasSubstr("yylex")));
}

TEST_F(HostToolsTest, TextAndLinkTools) {
  EXPECT_EQ(Ok("bc", {}, "2^10\n"), "1024\n");
  EXPECT_EQ(Ok("m4", {}, "define(x,7)x\n"), "7\n");
  EXPECT_EQ(Ok("sed", {"s/a/b/"}, "a\n"), "b\n");
  EXPECT_EQ(Ok("grep", {"-c", "x"}, "x\nx\n"), "2\n");
  EXPECT_THAT(Ok("ld", {"--version"}),
              ContainsRegex("^GNU ld \\(GNU Binutils for Debian\\)"));
}

TEST_F(HostToolsTest, ArchiveTools) {
  ASSERT_THAT(script_test::WriteFile(Path("d"), "payload\n"), IsOk());
  Ok("gzip", {"-k", Path("d")});
  Ok("xz", {"-k", Path("d")});
  Ok("tar", {"-cf", Path("d.tar"), "-C", tmp_, "d"});
  EXPECT_EQ(Ok("tar", {"-tf", Path("d.tar")}), "d\n");
  EXPECT_TRUE(fs::exists(Path("d.gz")));
  EXPECT_TRUE(fs::exists(Path("d.xz")));
}

// What the tool finds by name must be a wrapper too: kbuild runs perl, bison,
// flex and awk by name from a PATH of the wrappers' directory, so argv[0] has
// no directory.
TEST_F(HostToolsTest, AWrapperRunByBareNameFindsItsFilesOnThePath) {
  std::string bin = fs::path(tools_["busybox"]).parent_path().string();
  Outcome outcome = Try("busybox", {"sh", "-c", "gawk 'BEGIN { print 7 }'"}, "",
                        {{"PATH", bin}});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_EQ(outcome.output, "7\n");
}

TEST_F(HostToolsTest, TheCallersLoaderEnvironmentDoesNotReachTheTool) {
  Outcome outcome =
      Try("busybox",
          {"sh", "-c",
           "echo [$LD_PRELOAD][$LD_LIBRARY_PATH][$LD_AUDIT][$GCONV_PATH]"
           "[$LOCPATH][$NLSPATH]$LC_ALL"},
          "",
          {{"LD_PRELOAD", "/nonexistent.so"},
           {"LD_LIBRARY_PATH", "/nonexistent"},
           {"LD_AUDIT", "/nonexistent.so"},
           {"GCONV_PATH", "/nonexistent"},
           {"LOCPATH", "/nonexistent"},
           {"NLSPATH", "/nonexistent"},
           {"LC_ALL", "de_DE.UTF-8"}});
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  // The launcher itself is started with the caller's LD_PRELOAD, which the
  // host's loader complains of before the launcher clears it.
  EXPECT_THAT(outcome.output,
              ContainsRegex("(^|\n)\\[\\]\\[\\]\\[\\]\\[\\]\\[\\]\\[\\]C\n$"));
}

// With no tree next to it a wrapper must run nothing: an empty root would start
// the host's own programs.
TEST_F(HostToolsTest, AWrapperWithoutItsTreeRunsNothing) {
  std::string lonely = Path("lonely");
  fs::copy_file(tools_["busybox"], lonely);
  fs::copy_file(tools_["busybox"] + ".cfg", lonely + ".cfg");
  absl::StatusOr<Outcome> outcome = script_test::RunScript(lonely, {"--list"});
  ASSERT_THAT(outcome, IsOk());
  EXPECT_EQ(outcome->exit_code, kNotFound);
  EXPECT_THAT(outcome->output, HasSubstr("cannot find the tree"));
}

}  // namespace
}  // namespace dcfs::debian
