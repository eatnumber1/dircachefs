// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/debian/mkrootfs.h"

#include <fcntl.h>
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "third_party/debian/rootfs_tree.h"
#include "third_party/debian/tar_entries.h"

namespace dcfs {
namespace {

using Environment = std::vector<std::pair<std::string, std::string>>;

// The clock of e2fsprogs.
Environment ClockAt(int64_t epoch) {
  return {{"SOURCE_DATE_EPOCH", absl::StrCat(epoch)},
          {"E2FSPROGS_FAKE_TIME", absl::StrCat(epoch)}};
}

// Runs argv[0]; what it prints, or an error unless it exits 0.
absl::StatusOr<std::string> Run(const std::vector<std::string> &argv,
                                const Environment &environment,
                                std::string_view input = {}) {
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(argv[0], argv, Capture::kOutput,
                              {.environment = environment, .input = input}));
  if (run.wait_status != 0) {
    return InternalErrorBuilder() << absl::StrJoin(argv, " ")
                                  << ": wait status " << run.wait_status << "\n"
                                  << run.output;
  }
  return std::move(run.output);
}

// `path` of the image as debugfs reads an argument.
absl::StatusOr<std::string> Quoted(std::string_view path) {
  if (absl::StrContains(path, '"') || absl::StrContains(path, '\n')) {
    return InvalidArgumentErrorBuilder()
           << "a path that debugfs cannot be told: " << path;
  }
  return absl::StrCat("\"", path, "\"");
}

// The filesystem in an image, through debugfs.
class ImageEditor {
 public:
  // `image` may end in ?offset=N, for a filesystem N bytes into the file.
  ImageEditor(std::string debugfs, std::string image, Environment environment)
      : debugfs_(std::move(debugfs)),
        image_(std::move(image)),
        environment_(std::move(environment)) {}

  // Runs commands that say nothing unless they fail: debugfs exits 0 all the
  // same, so what it prints is the only sign. It prints its version and each
  // command, and the inode of each file it writes.
  absl::Status Change(std::string_view commands) const {
    ASSIGN_OR_RETURN(std::string output, Debugfs(commands));
    std::vector<std::string_view> problems;
    for (std::string_view line :
         absl::StrSplit(output, '\n', absl::SkipWhitespace())) {
      if (!line.starts_with("debugfs") &&
          !line.starts_with("Allocated inode:")) {
        problems.push_back(line);
      }
    }
    if (problems.empty()) return absl::OkStatus();
    constexpr size_t kShown = 20;
    problems.resize(std::min(problems.size(), kShown));
    return InternalErrorBuilder() << "debugfs failed:\n"
                                  << absl::StrJoin(problems, "\n");
  }

  // Those of `paths` that the image has nothing at.
  absl::StatusOr<absl::btree_set<std::string>> Missing(
      const std::vector<std::string> &paths) const {
    // No path of a command has this in it, so where it is a path begins, in
    // whatever way the errors and the output of debugfs are mixed.
    constexpr std::string_view kMark = "/./";
    std::string commands;
    for (const std::string &path : paths) {
      ASSIGN_OR_RETURN(std::string quoted, Quoted(absl::StrCat(kMark, path)));
      absl::StrAppend(&commands, "stat ", quoted, "\n");
    }
    ASSIGN_OR_RETURN(std::string output, Debugfs(commands));
    absl::btree_set<std::string> missing;
    for (std::string_view text : absl::StrSplit(output, kMark)) {
      size_t end = text.find(": File not found by ext2_lookup");
      if (end != std::string_view::npos) missing.emplace(text.substr(0, end));
    }
    return missing;
  }

  // Adds `lines` to the file at `path`, by way of a new file at `scratch`. It
  // stays root's, with the mode it is given here.
  absl::Status Append(std::string_view path,
                      const std::vector<std::string> &lines,
                      const std::string &scratch) const {
    if (lines.empty()) return absl::OkStatus();
    RETURN_IF_ERROR(
        Change(absl::StrCat("dump \"", path, "\" \"", scratch, "\"\n")));
    ASSIGN_OR_RETURN(std::string text, ReadFileToString(scratch));
    for (const std::string &line : lines) absl::StrAppend(&text, line, "\n");
    RETURN_IF_ERROR(WriteStringToFile(scratch, text));
    return Change(absl::StrCat("rm \"", path, "\"\nwrite \"", scratch, "\" \"",
                               path, "\"\nsif \"", path, "\" mode 0100644\n"));
  }

 private:
  absl::StatusOr<std::string> Debugfs(std::string_view commands) const {
    return Run({debugfs_, "-w", "-f", "-", image_}, environment_, commands);
  }

  std::string debugfs_;
  std::string image_;
  Environment environment_;
};

// The commands that give `path` the owner and the mode of `node`.
absl::StatusOr<std::string> OwnershipOf(std::string_view path,
                                        const RootfsNode &node) {
  ASSIGN_OR_RETURN(std::string quoted, Quoted(absl::StrCat("/", path)));
  return absl::StrFormat(
      "sif %1$s mode 0%2$o\nsif %1$s uid %3$d\nsif %1$s gid %4$d\n", quoted,
      node.mode, node.uid, node.gid);
}

// Adds the files of the host, each with its own permission bits.
absl::Status AddHostFiles(const HostFiles &files, RootfsTree &tree) {
  for (const std::string &path : files.paths) {
    std::string_view name = path;
    if (files.prefix.empty()) {
      name = name.substr(name.rfind('/') + 1);
    } else if (!absl::ConsumePrefix(&name, files.prefix)) {
      return InvalidArgumentErrorBuilder()
             << "--tree: " << path << " does not start with " << files.prefix;
    }
    name = absl::StripPrefix(name, "/");
    if (name.empty() ||
        absl::StrContains(absl::StrCat("/", name, "/"), "/../")) {
      return InvalidArgumentErrorBuilder()
             << "--tree: " << path << " strips to an unsafe name";
    }
    ASSIGN_OR_RETURN(struct stat attributes, BackingFstatat(DirFd::kCwd, path));
    constexpr mode_t kPermissions = 0777;
    RETURN_IF_ERROR(tree.AddHostFile(absl::StrCat(files.destination, "/", name),
                                     path, attributes.st_mode & kPermissions));
  }
  return absl::OkStatus();
}

// Paths no package ships: the maintainer scripts that would make them do not
// run here.
absl::Status AddUnshipped(RootfsTree &tree) {
  // chosen: what the scripts give a file and a directory.
  constexpr mode_t kFileMode = 0644;
  constexpr mode_t kDirectoryMode = 0755;
  TarEntry file = {.name = "",
                   .kind = TarKind::kFile,
                   .mode = kFileMode,
                   .uid = 0,
                   .gid = 0,
                   .mtime = 0,
                   .contents = "",
                   .target = ""};
  std::vector<TarEntry> entries;
  for (auto [name, target] :
       std::vector<std::pair<std::string_view, std::string_view>>{
           // rpc.mountd's crossmnt handling reads /etc/mtab whatever is there.
           {"etc/mtab", "/proc/self/mounts"},
           // guest/init changes its root to this one and runs /bin/sh.
           {"bin/sh", "/bin/bash"},
           {"usr/bin/awk", "mawk"}}) {
    TarEntry link = file;
    link.name = name;
    link.kind = TarKind::kSymlink;
    link.target = target;
    entries.push_back(std::move(link));
  }
  // exportfs does not start without the first, and keeps its table in the
  // second (trixie's nfs-kernel-server postinst makes it).
  for (std::string_view name : {"etc/exports", "var/lib/nfs/etab"}) {
    TarEntry empty = file;
    empty.name = name;
    entries.push_back(std::move(empty));
  }
  // guest/init copies the programs under test here.
  TarEntry directory = file;
  directory.name = "usr/local/bin";
  directory.kind = TarKind::kDirectory;
  directory.mode = kDirectoryMode;
  entries.push_back(std::move(directory));
  for (const TarEntry &entry : entries) RETURN_IF_ERROR(tree.Add(entry));
  return absl::OkStatus();
}

// The tree of the tar alone.
absl::StatusOr<RootfsTree> TreeOfTar(const ImageContents &contents) {
  ASSIGN_OR_RETURN(std::string tar, ReadFileToString(contents.tar));
  ASSIGN_OR_RETURN(std::vector<TarEntry> entries, ReadTar(tar));
  RootfsTree tree(contents.epoch);
  for (const TarEntry &entry : entries) {
    if (entry.mtime > contents.epoch) {
      return InvalidArgumentErrorBuilder()
             << entry.name << ": its time, " << entry.mtime
             << ", is later than --source-date-epoch " << contents.epoch
             << ", to which e2fsprogs would clamp it; move the epoch with the "
                "snapshot pin";
    }
    RETURN_IF_ERROR(tree.Add(entry));
  }
  return tree;
}

absl::StatusOr<std::string> WorkDirectoryBeside(std::string_view out) {
  size_t slash = out.rfind('/');
  return MakeTempDirectory(
      slash == std::string_view::npos ? "." : out.substr(0, slash),
      "mkrootfs.");
}

}  // namespace

absl::Status MakeImage(const ImageContents &contents, const NewImage &image) {
  ASSIGN_OR_RETURN(RootfsTree tree, TreeOfTar(contents));
  RETURN_IF_ERROR(AddUnshipped(tree));
  for (const HostFiles &files : contents.files) {
    RETURN_IF_ERROR(AddHostFiles(files, tree));
  }
  return WriteImage(tree, contents.epoch, image);
}

absl::Status WriteImage(const RootfsTree &tree, int64_t epoch,
                        const NewImage &image) {
  ASSIGN_OR_RETURN(std::string work, WorkDirectoryBeside(image.out));
  absl::Cleanup remove = [&work] { RemoveAll(work); };
  std::string root = absl::StrCat(work, "/root");
  RETURN_IF_ERROR(MakeDirectory(root));
  RETURN_IF_ERROR(tree.WriteTo(root));
  RETURN_IF_ERROR(WriteStringToFile(image.out, ""));
  RETURN_IF_ERROR(BackingTruncate(image.out, image.size));
  Environment environment = ClockAt(epoch);
  environment.emplace_back("MKE2FS_CONFIG", image.mke2fs_conf);
  std::vector<std::string> command = {
      image.mke2fs, "-q",
      "-t",         "ext4",
      "-L",         image.label,
      "-U",         image.uuid,
      "-E",         absl::StrCat("hash_seed=", image.hash_seed)};
  if (!image.journal) command.insert(command.end(), {"-O", "^has_journal"});
  command.insert(command.end(), {"-d", root, "-F", image.out});
  RETURN_IF_ERROR(Run(command, environment).status());
  ASSIGN_OR_RETURN(std::string commands, OwnershipOf("", tree.root()));
  for (const auto &[path, index] : tree.paths()) {
    ASSIGN_OR_RETURN(std::string more, OwnershipOf(path, tree.NodeAt(index)));
    commands += more;
  }
  // At the epoch too: debugfs writes its clock into the superblock.
  return ImageEditor(image.debugfs, image.out, ClockAt(epoch)).Change(commands);
}

absl::StatusOr<off_t> ParseSize(std::string_view text) {
  constexpr off_t kUnit = 1024;
  constexpr std::string_view kUnits = "KMG";
  off_t scale = 1;
  std::string_view digits = text;
  size_t unit =
      text.empty() ? std::string_view::npos : kUnits.find(text.back());
  if (unit != std::string_view::npos) {
    digits.remove_suffix(1);
    for (size_t i = 0; i <= unit; ++i) scale *= kUnit;
  }
  off_t count = 0;
  if (!absl::SimpleAtoi(digits, &count) || count <= 0 ||
      count > std::numeric_limits<off_t>::max() / scale) {
    return InvalidArgumentErrorBuilder() << "not a size: " << text;
  }
  return count * scale;
}

absl::StatusOr<off_t> FirstPartition(std::string_view path) {
  // UEFI specification 2.10, tables 5.5 (the header, at the second block) and
  // 5.6 (an entry). The numbers are little-endian, as this host's are.
  constexpr off_t kBlock = 512;
  constexpr std::string_view kSignature = "EFI PART";
  constexpr size_t kSignatureSize = kSignature.size();
  constexpr size_t kUnreadOfHeader = 64;
  constexpr size_t kUnreadOfEntry = 32;
  struct Header {
    char signature[kSignatureSize];
    char unread[kUnreadOfHeader];
    uint64_t entries_block;
  };
  struct Entry {
    char unread[kUnreadOfEntry];
    uint64_t first_block;
    uint64_t last_block;
  };
  ASSIGN_OR_RETURN(FileDescriptor disk,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  Header header = {};
  ASSIGN_OR_RETURN(size_t got,
                   BackingPread(disk, &header, sizeof(header), kBlock));
  if (got != sizeof(header) ||
      std::string_view(header.signature, sizeof(header.signature)) !=
          kSignature) {
    return InvalidArgumentErrorBuilder() << path << " has no GPT header";
  }
  constexpr uint64_t kMostBlocks =
      static_cast<uint64_t>(std::numeric_limits<off_t>::max() / kBlock);
  Entry entry = {};
  if (header.entries_block <= kMostBlocks) {
    ASSIGN_OR_RETURN(
        got, BackingPread(disk, &entry, sizeof(entry),
                          static_cast<off_t>(header.entries_block) * kBlock));
  }
  if (got != sizeof(entry) || entry.first_block == 0 ||
      entry.last_block < entry.first_block || entry.last_block > kMostBlocks) {
    return InvalidArgumentErrorBuilder()
           << path << ": the first partition of its GPT is empty";
  }
  return static_cast<off_t>(entry.first_block) * kBlock;
}

absl::Status DeriveImage(const ImageContents &contents,
                         const DerivedImage &image) {
  ASSIGN_OR_RETURN(RootfsTree tree, TreeOfTar(contents));
  for (const HostFiles &files : contents.files) {
    RETURN_IF_ERROR(AddHostFiles(files, tree));
  }
  ASSIGN_OR_RETURN(std::string work, WorkDirectoryBeside(image.out));
  absl::Cleanup remove = [&work] { RemoveAll(work); };
  std::string root = absl::StrCat(work, "/root");
  RETURN_IF_ERROR(MakeDirectory(root));
  RETURN_IF_ERROR(tree.WriteTo(root));
  std::string raw = absl::StrCat(work, "/base.raw");
  RETURN_IF_ERROR(
      Run({image.qemu_img, "convert", "-O", "raw", image.base, raw}, {})
          .status());
  ASSIGN_OR_RETURN(off_t offset, FirstPartition(raw));
  ImageEditor editor(image.debugfs, absl::StrCat(raw, "?offset=", offset),
                     ClockAt(contents.epoch));

  // Not documentation, nor what the package manager and its scripts keep.
  constexpr std::string_view kSkipped[] = {
      "usr/share/doc/",    "usr/share/man/",     "usr/share/info/",
      "usr/share/locale/", "usr/share/lintian/", "var/lib/dpkg/",
      "var/cache/"};
  std::vector<std::string> wanted;
  for (const auto &[path, index] : tree.paths()) {
    std::string directory = absl::StrCat(path, "/");
    if (std::ranges::none_of(kSkipped, [&](std::string_view skipped) {
          return directory.starts_with(skipped);
        })) {
      wanted.push_back(path);
    }
  }
  ASSIGN_OR_RETURN(absl::btree_set<std::string> missing,
                   editor.Missing(wanted));
  std::string commands;
  std::string ownership;
  for (const std::string &path : missing) {
    const RootfsNode &node = tree.NodeAt(tree.paths().at(path));
    ASSIGN_OR_RETURN(std::string quoted, Quoted(absl::StrCat("/", path)));
    if (node.kind == TarKind::kSymlink) {
      ASSIGN_OR_RETURN(std::string target, Quoted(node.target));
      absl::StrAppend(&commands, "symlink ", quoted, " ", target, "\n");
    } else if (node.kind == TarKind::kDirectory) {
      absl::StrAppend(&commands, "mkdir ", quoted, "\n");
    } else {
      absl::StrAppend(&commands, "write \"", root, "/", path, "\" ", quoted,
                      "\n");
    }
    ASSIGN_OR_RETURN(std::string more, OwnershipOf(path, node));
    ownership += more;
  }
  RETURN_IF_ERROR(editor.Change(absl::StrCat(commands, ownership)));
  std::string scratch = absl::StrCat(work, "/append.txt");
  RETURN_IF_ERROR(editor.Append("/etc/passwd", image.passwd_lines, scratch));
  RETURN_IF_ERROR(editor.Append("/etc/group", image.group_lines, scratch));
  return Run({image.qemu_img, "convert", "-c", "-O", "qcow2", raw, image.out},
             {})
      .status();
}

}  // namespace dcfs
