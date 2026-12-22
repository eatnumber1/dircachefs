// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include <fcntl.h>
#include <linux/bpf.h>
#include <linux/bpf_common.h>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/escape.h"
#include "dcfs/fd.h"
#include "dcfs/fd_raw.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/status_wire.h"
#include "test/qemu/cost_attribution.h"
#include "test/qemu/cost_bpf.h"

namespace {

constexpr std::string_view kTracing = "/sys/kernel/tracing";
constexpr std::string_view kInstance =
    "/sys/kernel/tracing/instances/dcfs_cost";
constexpr char kSocket[] = "/tmp/cost-attribution.sock";
// The file modes of the files this program writes: owner read and write only,
// and the default directory mode (mkdir(2) with the usual umask applied).
constexpr mode_t kOwnerReadWrite = 0600;
constexpr mode_t kDirectoryMode = 0755;
// Seven maps: the config, the device allow-list, the names, the bio sums, the
// error counter, the per-task stash, and the VFS sums (the meter's own map).
constexpr size_t kMapCount = 7;
using Maps = std::array<dcfs::FileDescriptor, kMapCount>;
// Documentation/trace/kprobetrace.rst (Linux v6.18): r[MAXACTIVE]
// caps simultaneous return probes; 0 leaves the kernel default, max(10,
// 2*NR_CPUS) (Documentation/trace/kprobes.rst, "How Does a Return
// Probe Work?"), which is 10 on the guest's 1-2 vCPUs. The kernel caps
// MAXACTIVE itself: its parser refuses anything above
// KRETPROBE_MAXACTIVE_MAX (kernel/trace/trace_kprobe.c, Linux v6.18,
// rejected at kernel/trace/trace_kprobe.c:trace_kprobe_create_internal), so
// the probe takes that maximum. A burst of blocked vfs_reads, each holding
// its slot until it returns, can exhaust a smaller cap, and every exhausted
// entry is a missed hit that CheckProbeProfile fails the run on.
constexpr int kReturnProbeMaxActive = 4096;
// include/linux/kdev_t.h (Linux v6.18): MINORBITS, the bits of a dev_t that
// hold its minor number; the major number takes the rest.
constexpr int kMinorBits = 20;
constexpr uint32_t kMinorMask = (1U << kMinorBits) - 1;
// histogram.rst section 2's default entry limit, the map capacity when none is
// given.
constexpr uint32_t kDefaultEntries = 2048;
// The arguments of `start DEVICES CGID [BUFFER [ENTRIES]]` in argv, which
// includes the program's name: the counts and positions of each argument.
constexpr size_t kStartMinArgs = 4;
constexpr size_t kStartMaxArgs = 6;
constexpr size_t kDevicesArg = 2;
constexpr size_t kCgroupArg = 3;
constexpr size_t kBufferArg = 4;
constexpr size_t kEntriesArg = 5;
// /proc/kallsyms lines: address, type, name, and an optional module.
constexpr size_t kKallsymsMinFields = 3;
constexpr size_t kKallsymsNameField = 2;
// The widths of the bio fields a flag's bit must fit in: bi_flags is an
// unsigned short and bi_opf a u32 (blk_opf_t) in include/linux/blk_types.h.
constexpr uint32_t kBiFlagsBits = std::numeric_limits<uint16_t>::digits;
constexpr uint32_t kBiOpfBits = std::numeric_limits<uint32_t>::digits;

struct TracingState {
  bool mounted = false;
  bool instance = false;
  std::vector<std::string> probes;
};

void IncludeError(absl::Status &result, const absl::Status &error) {
  if (error.ok()) return;
  if (result.ok()) {
    result = error;
  } else {
    result = absl::StatusBuilder(result)
             << "; cleanup also failed: " << error.ToString();
  }
}

// Documentation/bpf/maps.rst "Usage Notes" and include/uapi/linux/bpf.h's
// command descriptions specify these syscall operations and object lifetime.
absl::StatusOr<int> Bpf(bpf_cmd command, union bpf_attr &attr) {
  int result = static_cast<int>(syscall(SYS_bpf, command, &attr, sizeof(attr)));
  if (result < 0) return dcfs::ErrnoToStatus(errno, "bpf");
  return result;
}

absl::Status Write(std::string_view path, std::string_view text,
                   int flags = O_TRUNC) {
  ASSIGN_OR_RETURN(
      auto fd, dcfs::BackingOpenat(dcfs::DirFd::Cwd(), path, O_WRONLY | flags,
                                   kOwnerReadWrite));
  ASSIGN_OR_RETURN(auto n, dcfs::BackingWrite(fd, text.data(), text.size()),
                   _ << " to " << path << ": " << text);
  if (n != text.size()) {
    return dcfs::InternalErrorBuilder() << "short write " << path;
  }
  return absl::OkStatus();
}

absl::StatusOr<dcfs::FileDescriptor> Map(bpf_map_type type, uint32_t key_size,
                                         uint32_t value_size,
                                         uint32_t entries) {
  union bpf_attr attr = {};
  attr.map_type = type;
  attr.key_size = key_size;
  attr.value_size = value_size;
  attr.max_entries = entries;
  ASSIGN_OR_RETURN(auto fd, Bpf(BPF_MAP_CREATE, attr));
  return dcfs::FdAccess::Wrap(fd);
}

absl::Status Update(const dcfs::FileDescriptor &map, const void *key,
                    const void *value) {
  union bpf_attr attr = {};
  attr.map_fd = dcfs::FdAccess::Get(map);
  attr.key = reinterpret_cast<uintptr_t>(key);
  attr.value = reinterpret_cast<uintptr_t>(value);
  ASSIGN_OR_RETURN(auto result, Bpf(BPF_MAP_UPDATE_ELEM, attr));
  (void)result;
  return absl::OkStatus();
}

absl::Status Lookup(const dcfs::FileDescriptor &map, const void *key,
                    void *value) {
  union bpf_attr attr = {};
  attr.map_fd = dcfs::FdAccess::Get(map);
  attr.key = reinterpret_cast<uintptr_t>(key);
  attr.value = reinterpret_cast<uintptr_t>(value);
  ASSIGN_OR_RETURN(auto result, Bpf(BPF_MAP_LOOKUP_ELEM, attr));
  (void)result;
  return absl::OkStatus();
}

// The address /proc/kallsyms gives the kernel symbol `name`, which is zero
// when kptr_restrict hides it; nullopt when the kernel has no such symbol.
absl::StatusOr<std::optional<uint64_t>> FindSymbol(std::string_view name) {
  ASSIGN_OR_RETURN(auto symbols, dcfs::ReadFileToString("/proc/kallsyms"));
  for (std::string_view line : absl::StrSplit(symbols, '\n')) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, absl::ByAsciiWhitespace(), absl::SkipEmpty());
    uint64_t address = 0;
    if (fields.size() >= kKallsymsMinFields &&
        fields[kKallsymsNameField] == name &&
        absl::SimpleHexAtoi(fields[0], &address)) {
      return address;
    }
  }
  return std::nullopt;
}

absl::StatusOr<uint64_t> Symbol(std::string_view name) {
  ASSIGN_OR_RETURN(auto address, FindSymbol(name));
  if (!address.has_value() || *address == 0) {
    return dcfs::NotFoundErrorBuilder() << "missing kernel symbol " << name;
  }
  return *address;
}

// Whether CONFIG_HUGETLB_PAGE_OPTIMIZE_VMEMMAP is built in: mm/Makefile
// builds mm/hugetlb_vmemmap.o only with it, and that file's
// hugetlb_vmemmap_optimize_folio is not static and mm/hugetlb.c calls it, so
// no compiler inlining removes its symbol (Linux v7.3.9). Without the option
// the header's inline stub stands in and the symbol does not exist.
absl::StatusOr<bool> HugetlbVmemmapOptimized() {
  ASSIGN_OR_RETURN(auto address, FindSymbol("hugetlb_vmemmap_optimize_folio"));
  return address.has_value();
}

// Fills `config`'s offsets, each from the BTF member its name says.
absl::Status ReadOffsets(const dcfs::CostLayout &layout, CostConfig &config) {
  constexpr std::array<std::string_view, kOffsetCount> fields = {
      "file.f_inode",
      "inode.i_sb",
      "super_block.s_dev",
      "inode.i_ino",
      "inode.i_generation",
      "bio.bi_bdev",
      "block_device.bd_dev",
      "bio.bi_iter",
      "bio.bi_opf",
      "bio.bi_flags",
      "bio.bi_blkg",
      "bio.bi_private",
      "bio.bi_end_io",
      "blkcg_gq.blkcg",
      "blkcg.css",
      "cgroup.kn",
      "kernfs_node.id",
      "file.f_path",
      "dentry.d_name",
      "qstr.name",
      "qstr.name",
      "enum.BIO_CGROUP_ACCT",
      "enum.REQ_OP_DISCARD",
      "enum.__REQ_META",
      "ext4_io_end.inode",
      "bio.bi_io_vec",
      "bio_vec.bv_page",
      "page.mapping",
      "address_space.host",
      "inode.i_mode",
      "",
      "super_block.s_magic"};
  for (size_t i = 0; i < fields.size(); ++i) {
    // kPageHead has no one field: the kernel's struct page names it
    // compound_head (6.x) or compound_info (7.x), chosen below.
    if (i == kPageHead) continue;
    if (!layout.contains(fields[i])) {
      return dcfs::InvalidArgumentErrorBuilder()
             << "missing BTF field " << fields[i];
    }
    config.offsets[i] = layout.at(fields[i]);
  }
  return absl::OkStatus();
}

// Sets `config`'s page head word and its encoding for the running kernel.
absl::Status ChoosePageHeadOfThisKernel(const dcfs::CostLayout &layout,
                                        CostConfig &config) {
  ASSIGN_OR_RETURN(bool hugetlb_vmemmap_optimized, HugetlbVmemmapOptimized());
  ASSIGN_OR_RETURN(auto page_head,
                   dcfs::ChoosePageHead(layout, hugetlb_vmemmap_optimized));
  config.offsets[kPageHead] = page_head.offset;
  config.page_head_mask = page_head.mask ? 1 : 0;
  return absl::OkStatus();
}

absl::StatusOr<dcfs::FileDescriptor> Program(const std::string &path,
                                             const Maps &maps) {
  ASSIGN_OR_RETURN(auto bytes, dcfs::ReadFileToString(path));
  if (bytes.empty() || bytes.size() % sizeof(bpf_insn) != 0) {
    return dcfs::InvalidArgumentErrorBuilder() << "invalid BPF instructions";
  }
  std::vector<bpf_insn> code(bytes.size() / sizeof(bpf_insn));
  std::memcpy(code.data(), bytes.data(), bytes.size());
  for (size_t i = 0; i + 1 < code.size(); ++i) {
    // BPF_LD | BPF_DW | BPF_IMM, the 64-bit immediate load; BPF_IMM is mode
    // 0x00 (include/uapi/linux/bpf_common.h), so it adds no bit.
    if (code[i].code != (BPF_LD | BPF_DW)) continue;
    // The second instruction holds the high 32 bits (include/uapi/linux/
    // bpf.h, "BPF_LD | BPF_DW | BPF_IMM").
    constexpr int kHighHalfShift = std::numeric_limits<uint32_t>::digits;
    uint64_t value =
        static_cast<uint32_t>(code[i].imm) |
        (static_cast<uint64_t>(static_cast<uint32_t>(code[i + 1].imm))
         << kHighHalfShift);
    if (value >= kCostMapConfig && value <= kCostMapVfsSums) {
      code[i].src_reg = BPF_PSEUDO_MAP_FD;
      code[i].imm = dcfs::FdAccess::Get(maps[value - kCostMapConfig]);
      code[i + 1].imm = 0;
    }
    ++i;
  }
  // cost_bpf.c calls bpf_probe_read_kernel and bpf_probe_read_kernel_str,
  // whose protos kernel/trace/bpf_trace.c:bpf_probe_read_kernel_proto and
  // kernel/trace/bpf_trace.c:bpf_probe_read_kernel_str_proto set
  // .gpl_only = true (Linux v6.18, the release tag of the guest's pinned
  // series), so the program loads only under a license string that
  // include/linux/license.h:license_is_gpl_compatible accepts.
  // "Dual MIT/GPL" is one, and it is cost_bpf.c's licence, MIT
  // OR GPL-2.0, which russ ruled on 2026-12-04 in place of PolyForm
  // Noncommercial (row F1380).
  constexpr char kLicense[] = "Dual MIT/GPL";
  union bpf_attr attr = {};
  attr.prog_type = BPF_PROG_TYPE_KPROBE;
  attr.insn_cnt = code.size();
  attr.insns = reinterpret_cast<uintptr_t>(code.data());
  attr.license = reinterpret_cast<uintptr_t>(kLicense);
  auto fd = Bpf(BPF_PROG_LOAD, attr);
  if (!fd.ok()) return fd.status();
  return dcfs::FdAccess::Wrap(*fd);
}

absl::Status Attach(const dcfs::FileDescriptor &program, std::string_view event,
                    std::vector<dcfs::FileDescriptor> &events) {
  ASSIGN_OR_RETURN(auto text,
                   dcfs::ReadFileToString(absl::StrCat(
                       kInstance, "/events/dcfs_cost/", event, "/id")));
  uint64_t id = 0;
  if (!absl::SimpleAtoi(absl::StripAsciiWhitespace(text), &id)) {
    return dcfs::InvalidArgumentErrorBuilder() << "invalid tracepoint id";
  }
  // Linux tools/lib/bpf/libbpf.c bpf_program__attach_perf_event_opts: attach
  // with SET_BPF and ENABLE. No mmap or perf reader participates in counting.
  // One event, not one per CPU: the program is attached to the tracepoint's
  // trace_event_call, which every CPU runs (kernel/trace/trace_event_perf.c
  // perf_trace_run_bpf_submit, kernel/trace/trace_kprobe.c kprobe_perf_func
  // test bpf_prog_array_valid(call) before any CPU's event list), and a
  // second SET_BPF of the same program on the call is EEXIST
  // (kernel/bpf/core.c bpf_prog_array_copy, Linux v6.18): a guest with two
  // CPUs could not start.
  perf_event_attr perf = {};
  perf.type = PERF_TYPE_TRACEPOINT;
  perf.size = sizeof(perf);
  perf.config = id;
  perf.sample_period = 1;
  perf.disabled = 1;
  int raw = static_cast<int>(
      syscall(SYS_perf_event_open, &perf, -1, 0, -1, PERF_FLAG_FD_CLOEXEC));
  if (raw < 0) return dcfs::ErrnoToStatus(errno, "perf_event_open");
  auto fd = dcfs::FdAccess::Wrap(raw);
  if (ioctl(raw, PERF_EVENT_IOC_SET_BPF, dcfs::FdAccess::Get(program)) < 0 ||
      ioctl(raw, PERF_EVENT_IOC_ENABLE, 0) < 0) {
    return dcfs::ErrnoToStatus(errno, "attach BPF perf event");
  }
  events.push_back(std::move(fd));
  return absl::OkStatus();
}

// Creates the maps of a collector: the config's, the device allow-list, the
// names, the bio sums, the error counter, the per-task stash and the VFS sums.
absl::Status CreateMaps(const CostConfig &config, uint32_t entries,
                        Maps &maps) {
  ASSIGN_OR_RETURN(
      maps[0], Map(BPF_MAP_TYPE_ARRAY, sizeof(uint32_t), sizeof(config), 1));
  ASSIGN_OR_RETURN(maps[1], Map(BPF_MAP_TYPE_HASH, sizeof(uint32_t),
                                sizeof(uint64_t), entries));
  ASSIGN_OR_RETURN(maps[2], Map(BPF_MAP_TYPE_HASH, sizeof(CostKey),
                                sizeof(CostName), entries));
  ASSIGN_OR_RETURN(maps[3], Map(BPF_MAP_TYPE_HASH, sizeof(CostKey),
                                sizeof(CostSum), entries));
  ASSIGN_OR_RETURN(
      maps[4], Map(BPF_MAP_TYPE_ARRAY, sizeof(uint32_t), sizeof(uint64_t), 1));
  ASSIGN_OR_RETURN(maps[5], Map(BPF_MAP_TYPE_HASH, sizeof(uint64_t),
                                sizeof(CostTask), entries));
  // The VFS meter's sums get their own map so a full bio map cannot crowd out
  // a VFS row and vice versa; both are bounded by the same entries capacity.
  ASSIGN_OR_RETURN(maps[6], Map(BPF_MAP_TYPE_HASH, sizeof(CostKey),
                                sizeof(CostSum), entries));
  return absl::OkStatus();
}

absl::Status AllowDevices(std::string_view devices, const Maps &maps) {
  for (std::string_view dev : absl::StrSplit(devices, ' ', absl::SkipEmpty())) {
    std::vector<std::string_view> parts = absl::StrSplit(dev, ':');
    uint32_t major = 0;
    uint32_t minor = 0;
    if (parts.size() != 2 || !absl::SimpleAtoi(parts[0], &major) ||
        !absl::SimpleAtoi(parts[1], &minor)) {
      return dcfs::InvalidArgumentErrorBuilder() << "invalid device " << dev;
    }
    uint32_t encoded = (major << kMinorBits) + minor;
    uint64_t one = 1;
    RETURN_IF_ERROR(Update(maps[1], &encoded, &one));
  }
  return absl::OkStatus();
}

// The kprobes and return probes of the VFS meter's and bio's functions.
absl::Status AddKprobes(TracingState &state) {
  for (std::string_view definition :
       {"file_open security_file_open", "bio_queue blk_cgroup_bio_start",
        "vfs_read_entry vfs_read", "vfs_write_entry vfs_write",
        "vfs_readv_entry vfs_readv", "vfs_writev_entry vfs_writev"}) {
    // Documentation/trace/ftrace.rst, "error_log": why the kernel refused a
    // probe definition.
    RETURN_IF_ERROR(Write(absl::StrCat(kTracing, "/kprobe_events"),
                          absl::StrCat("p:dcfs_cost/", definition), O_APPEND))
        << " error_log: "
        << dcfs::ReadFileToString(absl::StrCat(kTracing, "/error_log"))
               .value_or("(none)");
    state.probes.emplace_back(definition.substr(0, definition.find(' ')));
  }
  for (std::string_view definition :
       {"vfs_read_return vfs_read", "vfs_write_return vfs_write",
        "vfs_readv_return vfs_readv", "vfs_writev_return vfs_writev"}) {
    RETURN_IF_ERROR(Write(
        absl::StrCat(kTracing, "/kprobe_events"),
        absl::StrCat("r", kReturnProbeMaxActive, ":dcfs_cost/", definition),
        O_APPEND));
    state.probes.emplace_back(definition.substr(0, definition.find(' ')));
  }
  return absl::OkStatus();
}

absl::Status Start(std::string_view devices, std::string_view cgroup,
                   std::string_view buffer_size, std::string_view directory,
                   Maps &maps, std::vector<dcfs::FileDescriptor> &events,
                   std::vector<dcfs::FileDescriptor> &programs,
                   TracingState &state, uint32_t entries) {
  RETURN_IF_ERROR(
      dcfs::BackingMount("tracefs", kTracing, "tracefs", 0, nullptr));
  state.mounted = true;
  // The guest kernels are built with everything in (CONFIG_EXT4_FS=y), so
  // ext4_io_end is in vmlinux's BTF: no module has a split BTF to read
  // (Documentation/bpf/btf.rst, "kernel module BTF").
  ASSIGN_OR_RETURN(auto btf, dcfs::ReadFileToString("/sys/kernel/btf/vmlinux"));
  ASSIGN_OR_RETURN(auto layout, dcfs::ReadLayout(btf));
  CostConfig config = {};
  if (!absl::SimpleAtoi(cgroup, &config.cgroup)) {
    return dcfs::InvalidArgumentErrorBuilder() << "invalid cgroup id";
  }
  ASSIGN_OR_RETURN(config.ext4_end_io, Symbol("ext4_end_bio"));
  RETURN_IF_ERROR(ReadOffsets(layout, config));
  for (std::string_view field :
       {"bvec_iter.bi_size", "cgroup_subsys_state.cgroup", "path.dentry"}) {
    if (!layout.contains(field)) {
      return dcfs::InvalidArgumentErrorBuilder()
             << "missing BTF field " << field;
    }
  }
  RETURN_IF_ERROR(ChoosePageHeadOfThisKernel(layout, config));
  config.offsets[kBioSize] += layout.at("bvec_iter.bi_size");
  config.offsets[kBlkcgCgroup] += layout.at("cgroup_subsys_state.cgroup");
  config.offsets[kFileDentry] += layout.at("path.dentry");
  // include/linux/dcache.h: little-endian qstr is hash:u32, len:u32, name:*.
  config.offsets[kNameLength] -= sizeof(uint32_t);
  if (config.offsets[kAccountedBit] >= kBiFlagsBits ||
      config.offsets[kMetadataBit] >= kBiOpfBits) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "BTF bio flag outside its field";
  }
  // histogram.rst section 2's default entry limit, now used as a memory cap,
  // not a losslessness assumption: non-LRU BPF maps report every failed
  // insertion to a kernel-owned error counter (map_hash.rst
  // "bpf_map_update_elem").
  RETURN_IF_ERROR(CreateMaps(config, entries, maps));
  uint32_t zero = 0;
  RETURN_IF_ERROR(Update(maps[0], &zero, &config));
  RETURN_IF_ERROR(AllowDevices(devices, maps));
  RETURN_IF_ERROR(AddKprobes(state));
  RETURN_IF_ERROR(
      dcfs::BackingMkdirat(dcfs::DirFd::Cwd(), kInstance, kDirectoryMode));
  state.instance = true;
  if (!buffer_size.empty()) {
    RETURN_IF_ERROR(
        Write(absl::StrCat(kInstance, "/buffer_size_kb"), buffer_size));
  }
  for (std::string_view event : {"file_open", "bio_queue"}) {
    ASSIGN_OR_RETURN(
        auto program,
        Program(absl::StrCat(directory, "/cost_bpf_", event, ".bin"), maps));
    RETURN_IF_ERROR(Attach(program, event, events));
    programs.push_back(std::move(program));
  }
  // One program per section, attached to every event it serves: the entry
  // probe to all four funnels, each return probe to its read or write pair.
  ASSIGN_OR_RETURN(
      auto vfs_entry,
      Program(absl::StrCat(directory, "/cost_bpf_vfs_entry.bin"), maps));
  for (std::string_view event : {"vfs_read_entry", "vfs_write_entry",
                                 "vfs_readv_entry", "vfs_writev_entry"}) {
    RETURN_IF_ERROR(Attach(vfs_entry, event, events));
  }
  programs.push_back(std::move(vfs_entry));
  ASSIGN_OR_RETURN(
      auto vfs_read_return,
      Program(absl::StrCat(directory, "/cost_bpf_vfs_read_return.bin"), maps));
  for (std::string_view event : {"vfs_read_return", "vfs_readv_return"}) {
    RETURN_IF_ERROR(Attach(vfs_read_return, event, events));
  }
  programs.push_back(std::move(vfs_read_return));
  ASSIGN_OR_RETURN(
      auto vfs_write_return,
      Program(absl::StrCat(directory, "/cost_bpf_vfs_write_return.bin"), maps));
  for (std::string_view event : {"vfs_write_return", "vfs_writev_return"}) {
    RETURN_IF_ERROR(Attach(vfs_write_return, event, events));
  }
  programs.push_back(std::move(vfs_write_return));
  return absl::OkStatus();
}

// The per-file label both meters share: the bio attribution's (dev, inode,
// generation) identity plus the file_open probe's diagnostic basename.
struct NamedFile {
  std::string label;
  bool shm = false;
};

absl::StatusOr<NamedFile> NameFile(const dcfs::FileDescriptor &names,
                                   const CostKey &key) {
  NamedFile result;
  CostName named = {};
  CostKey name_key = key;
  name_key.read = 0;
  name_key.vfs = 0;
  absl::Status found = Lookup(names, &name_key, &named);
  if (!found.ok() && !absl::IsNotFound(found)) return found;
  result.shm = found.ok() && (named.shm != 0u);
  // include/linux/kdev_t.h (Linux v6.18), MAJOR and MINOR: dev_t is
  // major:u12, minor:u20.
  result.label =
      absl::StrCat(key.dev >> kMinorBits, ":", key.dev & kMinorMask, "/",
                   key.inode, "/", key.generation, "/",
                   found.ok() ? dcfs::EscapeBytes(named.name) : "<unknown>");
  return result;
}

absl::Status Finish(Maps &maps, std::vector<dcfs::FileDescriptor> &events,
                    const std::vector<dcfs::FileDescriptor> &programs) {
  dcfs::syscalls::sync();
  // perf_event_open(2), PERF_EVENT_IOC_DISABLE: stop events synchronously
  // before reading the maps. A closed pinned link alone can defer release.
  for (auto &event : events) {
    if (ioctl(dcfs::FdAccess::Get(event), PERF_EVENT_IOC_DISABLE, 0) < 0) {
      return dcfs::ErrnoToStatus(errno, "disable BPF perf event");
    }
    RETURN_IF_ERROR(event.Close());
  }
  // bpf.h BPF_OBJ_GET_INFO_BY_FD, bpf_prog_info.recursion_misses counts
  // executions suppressed by BPF's own recursion guard, separately from
  // the kprobe missed-hit counter and our map/read error counter.
  for (const auto &program : programs) {
    bpf_prog_info info = {};
    union bpf_attr attr = {};
    attr.info.bpf_fd = dcfs::FdAccess::Get(program);
    attr.info.info_len = sizeof(info);
    attr.info.info = reinterpret_cast<uintptr_t>(&info);
    ASSIGN_OR_RETURN(auto queried, Bpf(BPF_OBJ_GET_INFO_BY_FD, attr));
    (void)queried;
    RETURN_IF_ERROR(dcfs::CheckAggregationErrors(info.recursion_misses));
  }
  uint32_t zero = 0;
  uint64_t lost = 0;
  RETURN_IF_ERROR(Lookup(maps[4], &zero, &lost));
  RETURN_IF_ERROR(dcfs::CheckAggregationErrors(lost));
  ASSIGN_OR_RETURN(auto profile, dcfs::ReadFileToString(absl::StrCat(
                                     kTracing, "/kprobe_profile")));
  RETURN_IF_ERROR(dcfs::CheckProbeProfile(profile));
  dcfs::Attribution result;
  CostSum raw_reads = {};
  CostSum file_reads = {};
  std::string writes;
  std::string vfs_rows;
  dcfs::VfsCounts vfs;
  // The bio rows and the VFS meter's rows live in separate maps (maps[3] and
  // maps[6]); each is the same GET_NEXT_KEY scan.
  auto walk = [&](const dcfs::FileDescriptor &map,
                  const auto &handle) -> absl::Status {
    CostKey previous = {};
    bool first = true;
    while (true) {
      CostKey next = {};
      union bpf_attr attr = {};
      attr.map_fd = dcfs::FdAccess::Get(map);
      attr.key = first ? 0 : reinterpret_cast<uintptr_t>(&previous);
      attr.next_key = reinterpret_cast<uintptr_t>(&next);
      auto status = Bpf(BPF_MAP_GET_NEXT_KEY, attr);
      if (!status.ok() && dcfs::StatusToErrno(status.status()) == ENOENT) break;
      RETURN_IF_ERROR(status.status());
      CostSum sum = {};
      RETURN_IF_ERROR(Lookup(map, &next, &sum));
      RETURN_IF_ERROR(handle(next, sum));
      previous = next;
      first = false;
    }
    return absl::OkStatus();
  };
  // maps[3] holds only bio rows: the meter's rows carry vfs=1 and go to
  // maps[6], so a full bio map cannot crowd out a VFS row and vice versa.
  RETURN_IF_ERROR(walk(
      maps[3], [&](const CostKey &next, const CostSum &sum) -> absl::Status {
        uint64_t bytes = sum.bytes;
        if (next.inode == 0) {
          if (next.read) {
            raw_reads.bytes += bytes;
            raw_reads.count += sum.count;
          } else {
            result.raw_bytes += bytes;
          }
        } else {
          ASSIGN_OR_RETURN(auto named, NameFile(maps[2], next));
          if (next.read) {
            // Inode identity survives rename and disconnected handle opens. The
            // basename is diagnostic only, never a path used to reopen the
            // file.
            dcfs::AddReadBio(result, named.label, bytes, sum.count);
            file_reads.bytes += bytes;
            file_reads.count += sum.count;
          } else {
            absl::StrAppend(&writes, "COST-FILE-WRITE file=", named.label,
                            " bytes=", bytes, " count=", sum.count, "\n");
            if (named.shm) result.excluded_bytes += bytes;
            absl::StrAppend(
                &result.ledger, next.dev >> kMinorBits, ":",
                next.dev & kMinorMask, "\t", next.inode, "\t", next.generation,
                "\t", named.shm ? "-shm" : "<counted>", "\t", bytes, "\n");
          }
        }
        return absl::OkStatus();
      }));
  // maps[6]: the meter's total row (no inode) feeds the report header, each
  // stashed identity one COST-FILE-VFS row.
  RETURN_IF_ERROR(walk(
      maps[6], [&](const CostKey &next, const CostSum &sum) -> absl::Status {
        uint64_t bytes = sum.bytes;
        if (next.inode == 0) {
          if (next.read) {
            vfs.reads += sum.count;
            vfs.read_bytes += bytes;
          } else {
            vfs.writes += sum.count;
            vfs.write_bytes += bytes;
          }
        } else {
          ASSIGN_OR_RETURN(auto named, NameFile(maps[2], next));
          absl::StrAppend(&vfs_rows, "COST-FILE-VFS-",
                          next.read ? "READ" : "WRITE", " file=", named.label,
                          " bytes=", bytes, " count=", sum.count, "\n");
        }
        return absl::OkStatus();
      }));
  dcfs::AddReadBio(result, "", raw_reads.bytes - file_reads.bytes,
                   raw_reads.count - file_reads.count);
  std::string reads = absl::StrCat("raw_read_bytes=", raw_reads.bytes,
                                   " raw_reads=", raw_reads.count, "\n");
  for (const auto &[file, sum] : result.reads) {
    absl::StrAppend(&reads, "COST-FILE-READ file=", file, " bytes=", sum.bytes,
                    " count=", sum.count, "\n");
  }
  std::string vfs_file =
      absl::StrCat("vfs_reads=", vfs.reads, " vfs_read_bytes=", vfs.read_bytes,
                   " vfs_writes=", vfs.writes,
                   " vfs_write_bytes=", vfs.write_bytes, "\n", vfs_rows);
  RETURN_IF_ERROR(Write("/tmp/cost-file-reads", reads, O_CREAT | O_TRUNC));
  RETURN_IF_ERROR(Write("/tmp/cost-file-details", writes, O_CREAT | O_TRUNC));
  RETURN_IF_ERROR(Write("/tmp/cost-file-vfs", vfs_file, O_CREAT | O_TRUNC));
  RETURN_IF_ERROR(Write("/tmp/cost-file-writes",
                        absl::StrCat("raw_bytes=", result.raw_bytes,
                                     "\nexcluded_bytes=", result.excluded_bytes,
                                     "\n", result.ledger),
                        O_CREAT | O_TRUNC));
  return absl::OkStatus();
}

absl::Status CleanupTracing(const TracingState &state,
                            std::vector<dcfs::FileDescriptor> &events) {
  // Undo only successfully acquired resources, including partial Start.
  // Close all perf FDs first so kprobe removal cannot see attached programs.
  // A cleanup failure must not prevent attempts to release other resources.
  absl::Status result = absl::OkStatus();
  for (auto &event : events) {
    if (event.valid()) IncludeError(result, event.Close());
  }
  if (state.instance) {
    IncludeError(result, dcfs::BackingUnlinkat(dcfs::DirFd::Cwd(), kInstance,
                                               AT_REMOVEDIR));
  }
  for (const auto &event : state.probes) {
    IncludeError(result, Write(absl::StrCat(kTracing, "/kprobe_events"),
                               absl::StrCat("-:dcfs_cost/", event), O_APPEND));
  }
  if (state.mounted) {
    IncludeError(result, dcfs::BackingUmount2(kTracing, 0));
  }
  return result;
}

absl::Status Signal(const dcfs::FileDescriptor &fd,
                    const absl::Status &status) {
  // status_wire.h preserves code and errno payload across the control socket.
  // Separate seqpackets frame the length and the serialized status, with no
  // partial-stream reads or retry loop. OK serializes to an empty payload.
  std::string text = dcfs::SerializeStatus(status);
  uint64_t size = text.size();
  ASSIGN_OR_RETURN(auto n, dcfs::BackingWrite(fd, &size, sizeof(size)));
  if (n != sizeof(size)) {
    return dcfs::InternalErrorBuilder() << "short collector signal";
  }
  if (!text.empty()) {
    ASSIGN_OR_RETURN(auto written,
                     dcfs::BackingWrite(fd, text.data(), text.size()));
    if (written != text.size()) {
      return dcfs::InternalErrorBuilder() << "short collector status";
    }
  }
  return absl::OkStatus();
}

absl::Status Await(const dcfs::FileDescriptor &fd) {
  uint64_t size = 0;
  ASSIGN_OR_RETURN(auto n, dcfs::BackingRead(fd, &size, sizeof(size)));
  if (n != sizeof(size)) {
    return dcfs::InternalErrorBuilder() << "missing collector signal";
  }
  std::string text(size, '\0');
  if (size != 0) {
    ASSIGN_OR_RETURN(auto read,
                     dcfs::BackingRead(fd, text.data(), text.size()));
    if (read != size) {
      return dcfs::InternalErrorBuilder() << "short collector status";
    }
  }
  ASSIGN_OR_RETURN(auto status, dcfs::ParseStatus(text));
  return status;
}

// What a collector holds from its start until its finish.
struct Session {
  Maps maps;
  TracingState state;
  std::vector<dcfs::FileDescriptor> events;
  std::vector<dcfs::FileDescriptor> programs;
  dcfs::FileDescriptor client;
  bool readiness_attempted = false;
};

// Starts the collector, signals readiness, and finishes when a client
// connects on `listener`.
absl::Status Collect(int listener, dcfs::FileDescriptor &parent,
                     dcfs::FileDescriptor &ready, std::string_view devices,
                     std::string_view cgroup, std::string_view buffer,
                     std::string_view directory, uint32_t entries,
                     Session &session) {
  RETURN_IF_ERROR(parent.Close());
  // A shell command substitution needs EOF on stdout after readiness;
  // retaining that pipe in the resident child would block its caller.
  if (close(STDOUT_FILENO) < 0) {
    return dcfs::ErrnoToStatus(errno, "close collector stdout");
  }
  RETURN_IF_ERROR(Start(devices, cgroup, buffer, directory, session.maps,
                        session.events, session.programs, session.state,
                        entries));
  session.readiness_attempted = true;
  RETURN_IF_ERROR(Signal(ready, absl::OkStatus()));
  RETURN_IF_ERROR(ready.Close());
  int accepted = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
  if (accepted < 0) {
    return dcfs::ErrnoToStatus(errno, "accept collector finish");
  }
  session.client = dcfs::FdAccess::Wrap(accepted);
  return Finish(session.maps, session.events, session.programs);
}

absl::Status Serve(int listener, dcfs::FileDescriptor &parent,
                   dcfs::FileDescriptor &ready, std::string_view devices,
                   std::string_view cgroup, std::string_view buffer,
                   std::string_view directory, uint32_t entries) {
  Session session;
  absl::Status result = Collect(listener, parent, ready, devices, cgroup,
                                buffer, directory, entries, session);
  IncludeError(result, CleanupTracing(session.state, session.events));
  IncludeError(result, dcfs::BackingUnlinkat(dcfs::DirFd::Cwd(), kSocket, 0));
  // Failed setup is reported only after the entire window is gone. The next
  // start cannot mistake its socket or trace resources for a live collector.
  if (!session.readiness_attempted) {
    IncludeError(result, Signal(ready, result));
  } else if (session.client.valid()) {
    IncludeError(result, Signal(session.client, result));
  }
  return result;
}

// `start DEVICES CGID [BUFFER [ENTRIES]]`: binds the socket, forks the
// collector, and waits for its readiness.
absl::Status StartCollector(const std::vector<std::string_view> &args, int raw,
                            const sockaddr_un &address) {
  // The capacity bounds BPF map memory. histogram.rst section 2 supplies the
  // default 2048 entries; a smaller bound can fail closed on map exhaustion.
  uint32_t entries = kDefaultEntries;
  if (args.size() == kStartMaxArgs &&
      (!absl::SimpleAtoi(args[kEntriesArg], &entries) || entries == 0)) {
    return dcfs::InvalidArgumentErrorBuilder() << "invalid map capacity";
  }
  auto existing = dcfs::BackingFstatat(dcfs::DirFd::Cwd(), kSocket);
  if (existing.ok()) {
    return dcfs::AlreadyExistsErrorBuilder()
           << "collector socket already exists: " << kSocket;
  }
  if (!absl::IsNotFound(existing.status())) return existing.status();
  if (bind(raw, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) <
      0) {
    return dcfs::ErrnoToStatus(errno, "listen for collector finish");
  }
  auto setup_error = [&](int error, std::string_view operation) {
    absl::Status result = dcfs::ErrnoToStatus(error, operation);
    IncludeError(result, dcfs::BackingUnlinkat(dcfs::DirFd::Cwd(), kSocket, 0));
    return result;
  };
  if (listen(raw, 1) < 0) {
    return setup_error(errno, "listen for collector finish");
  }
  int pair[2];
  if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) < 0) {
    return setup_error(errno, "collector readiness socketpair");
  }
  auto parent = dcfs::FdAccess::Wrap(pair[0]);
  auto child = dcfs::FdAccess::Wrap(pair[1]);
  pid_t pid = fork();
  if (pid < 0) return setup_error(errno, "fork collector");
  if (pid != 0) {
    RETURN_IF_ERROR(child.Close());
    auto status = Await(parent);
    // waitpid(2): reap a failed collector before another start can allocate
    // its replacement. A successful collector instead lives until finish.
    if (!status.ok() && waitpid(pid, nullptr, 0) < 0) {
      return absl::StatusBuilder(status)
             << "; "
             << dcfs::ErrnoToStatus(errno, "reap failed collector").ToString();
    }
    return status;
  }
  std::string_view executable = args[0];
  return Serve(raw, parent, child, args[kDevicesArg], args[kCgroupArg],
               args.size() > kBufferArg ? args[kBufferArg] : "",
               executable.substr(0, executable.rfind('/')), entries);
}

absl::Status Run(const std::vector<std::string_view> &args) {
  // socket(2), unix(7): a one-shot blocking control connection, not a reader
  // of trace events. The resident child owns perf FDs so finish can disable
  // them synchronously; it does no work while the kernel aggregates.
  int raw = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
  if (raw < 0) return dcfs::ErrnoToStatus(errno, "collector socket");
  auto control = dcfs::FdAccess::Wrap(raw);
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  std::memcpy(address.sun_path, kSocket, sizeof(kSocket));
  if (args.size() >= kStartMinArgs && args.size() <= kStartMaxArgs &&
      args[1] == "start") {
    return StartCollector(args, raw, address);
  }
  if (args.size() >= 2 && args[1] == "finish") {
    if (connect(raw, reinterpret_cast<const sockaddr *>(&address),
                sizeof(address)) < 0) {
      return dcfs::ErrnoToStatus(errno, "connect collector finish");
    }
    return Await(control);
  }
  return dcfs::InvalidArgumentErrorBuilder()
         << "expected start DEVICES CGID or finish";
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only allocation failure can
// escape.
int main(int argc, char **argv) {
  std::vector<std::string_view> args(argv, argv + argc);
  absl::Status status = Run(args);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "cost attribution: %s\n", status.ToString());
  return 1;
}
