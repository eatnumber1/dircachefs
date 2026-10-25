// SPDX-License-Identifier: MIT
#include <fcntl.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/status.h"
#include "dcfs/testonly/files.h"
#include "test/qemu/cost_attribution.h"
#include "test/qemu/cost_trace.h"

namespace {

constexpr std::string_view kTracing = "/sys/kernel/tracing";
constexpr std::string_view kInstance =
    "/sys/kernel/tracing/instances/dcfs_cost";

absl::Status Write(std::string_view path, std::string_view text,
                   int flags = O_TRUNC) {
  ASSIGN_OR_RETURN(auto fd, dcfs::backing::Openat(dcfs::DirFd::Cwd(), path,
                                                  O_WRONLY | flags));
  ASSIGN_OR_RETURN(size_t n,
                   dcfs::backing::Write(fd, text.data(), text.size()));
  if (n != text.size()) {
    return dcfs::InternalErrorBuilder() << "short write to " << path;
  }
  return absl::OkStatus();
}

absl::StatusOr<uint64_t> Number(std::string_view text) {
  uint64_t value = 0;
  if (!absl::SimpleAtoi(text, &value)) {
    return dcfs::InvalidArgumentErrorBuilder() << "invalid counter: " << text;
  }
  return value;
}

absl::StatusOr<std::vector<std::string>> Disks(std::string_view coverage,
                                               std::string_view rootfs) {
  ASSIGN_OR_RETURN(auto names, dcfs::testonly::ListDirectory("/sys/block"));
  std::vector<std::string> result;
  for (const auto &name : names) {
    if ((name.starts_with("vd") || name.starts_with("sd") ||
         name.starts_with("loop")) &&
        absl::StrCat("/dev/", name) != coverage &&
        absl::StrCat("/dev/", name) != rootfs) {
      result.push_back(absl::StrCat("/sys/block/", name));
    }
  }
  return result;
}

absl::StatusOr<std::string> Devices(const std::vector<std::string> &disks) {
  std::string result;
  for (const auto &disk : disks) {
    ASSIGN_OR_RETURN(auto dev, dcfs::testonly::ReadFileToString(disk + "/dev"));
    absl::StrAppend(&result, absl::StripAsciiWhitespace(dev), " ");
  }
  return result;
}

absl::StatusOr<uint64_t> CgroupId(std::string_view cgroup) {
  ASSIGN_OR_RETURN(auto st, dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), cgroup));
  return st.st_ino;
}

absl::Status Start(std::string_view devices, uint64_t cgroup) {
  if (devices.empty()) return absl::OkStatus();
  auto existing = dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), kInstance);
  if (existing.ok()) return absl::OkStatus();
  if (!absl::IsNotFound(existing.status())) return existing.status();
  RETURN_IF_ERROR(
      dcfs::backing::Mount("tracefs", kTracing, "tracefs", 0, nullptr));
  ASSIGN_OR_RETURN(auto btf,
                   dcfs::testonly::ReadFileToString("/sys/kernel/btf/vmlinux"));
  ASSIGN_OR_RETURN(auto layout, dcfs::cost::ReadLayout(btf));
  // Documentation/trace/kprobetrace.rst: fetchargs follow pointers using
  // runtime BTF offsets. Probe the io.stat charging function itself, since
  // the ordinary block tracepoint does not expose bio->bi_blkg.
  // Linux v6.18 block/blk-cgroup.c: blk_cgroup_bio_start.
  for (std::string_view key :
       {"file.f_inode", "inode.i_sb", "super_block.s_dev", "inode.i_ino",
        "bio.bi_bdev", "block_device.bd_dev", "bio.bi_iter",
        "bvec_iter.bi_size", "bio.bi_opf", "bio.bi_flags", "bio.bi_blkg",
        "blkcg_gq.blkcg", "blkcg.css", "cgroup_subsys_state.cgroup",
        "cgroup.kn", "kernfs_node.id"}) {
    if (!layout.contains(key)) {
      return dcfs::InvalidArgumentErrorBuilder() << "missing BTF field " << key;
    }
  }
  auto offset = [&](std::string_view key) { return layout.at(key); };
  std::string file = absl::StrCat("+", offset("file.f_inode"), "($arg1)");
  std::string sb = absl::StrCat("+", offset("inode.i_sb"), "(", file, ")");
  std::string cg = absl::StrCat(
      "+", offset("blkcg.css") + offset("cgroup_subsys_state.cgroup"), "(+",
      offset("blkcg_gq.blkcg"), "(+", offset("bio.bi_blkg"), "($arg1)))");
  RETURN_IF_ERROR(Write(
      absl::StrCat(kTracing, "/kprobe_events"),
      absl::StrCat("p:dcfs_cost/file_open security_file_open dev=+",
                   offset("super_block.s_dev"), "(", sb, "):u32 ino=+",
                   offset("inode.i_ino"), "(", file, "):u64 name=$arg1:%pD\n"),
      O_APPEND));
  RETURN_IF_ERROR(
      Write(absl::StrCat(kTracing, "/kprobe_events"),
            absl::StrCat("p:dcfs_cost/bio_queue blk_cgroup_bio_start dev=+",
                         offset("block_device.bd_dev"), "(+",
                         offset("bio.bi_bdev"), "($arg1)):u32 bytes=+",
                         offset("bio.bi_iter") + offset("bvec_iter.bi_size"),
                         "($arg1):u32 op=+", offset("bio.bi_opf"),
                         "($arg1):u32 flags=+", offset("bio.bi_flags"),
                         "($arg1):u16 cgid=+", offset("kernfs_node.id"), "(+",
                         offset("cgroup.kn"), "(", cg, ")):u64\n"),
            O_APPEND));
  RETURN_IF_ERROR(dcfs::backing::Mkdirat(dcfs::DirFd::Cwd(), kInstance, 0755));
  // 8192 KiB per CPU, the size at which the budget's runs reconciled (README,
  // "SQLite WAL-index exclusion"). Whatever a smaller buffer dropped
  // would shorten the traced total against io.stat, so overflow fails closed
  // rather than silently subtracting a partial trace. ftrace.rst documents
  // global clock ordering across CPUs; timestamps order events, not a timing
  // verdict.
  RETURN_IF_ERROR(Write(absl::StrCat(kInstance, "/buffer_size_kb"), "8192"));
  RETURN_IF_ERROR(Write(absl::StrCat(kInstance, "/trace_clock"), "global"));
  std::string filter;
  for (std::string_view dev : absl::StrSplit(devices, ' ', absl::SkipEmpty())) {
    std::vector<std::string_view> parts = absl::StrSplit(dev, ':');
    if (parts.size() != 2) {
      return dcfs::InvalidArgumentErrorBuilder() << "invalid device " << dev;
    }
    ASSIGN_OR_RETURN(auto major, Number(parts[0]));
    ASSIGN_OR_RETURN(auto minor, Number(parts[1]));
    if (!filter.empty()) absl::StrAppend(&filter, " || ");
    // include/linux/kdev_t.h: MINORBITS=20.
    absl::StrAppend(&filter, "dev == ", (major << 20) + minor);
  }
  for (std::string_view event :
       {"dcfs_cost/file_open", "dcfs_cost/bio_queue", "ext4/ext4_writepages",
        "ext4/ext4_writepages_result", "ext4/ext4_evict_inode"}) {
    if (event.starts_with("ext4/")) {
      auto module =
          dcfs::backing::Fstatat(dcfs::DirFd::Cwd(), "/sys/module/ext4");
      if (absl::IsNotFound(module.status())) continue;
      RETURN_IF_ERROR(module.status());
    }
    std::string path = absl::StrCat(kInstance, "/events/", event);
    RETURN_IF_ERROR(
        Write(path + "/filter",
              event == "dcfs_cost/bio_queue"
                  ? absl::StrCat("(", filter, ") && cgid == ", cgroup)
                  : filter));
    RETURN_IF_ERROR(Write(path + "/enable", "1"));
  }
  return absl::OkStatus();
}

// Documentation/admin-guide/iostats.rst: completed plus merged reads/writes,
// sectors read/written and flushes. Timings and discards are not counters.
using DiskCounts = std::array<uint64_t, 5>;

absl::StatusOr<DiskCounts> Counts(const std::vector<std::string> &disks) {
  DiskCounts result{};
  for (const auto &disk : disks) {
    ASSIGN_OR_RETURN(auto text,
                     dcfs::testonly::ReadFileToString(disk + "/stat"));
    std::vector<std::string_view> fields =
        absl::StrSplit(text, absl::ByAsciiWhitespace(), absl::SkipEmpty());
    // The flush counter is field 16 in iostats.rst.
    if (fields.size() < 16) {
      return dcfs::InvalidArgumentErrorBuilder() << "short disk stat";
    }
    for (auto [field, counter] :
         {std::pair{0, 0}, {1, 0}, {4, 1}, {5, 1}, {2, 2}, {6, 3}, {15, 4}}) {
      ASSIGN_OR_RETURN(auto value, Number(fields[field]));
      result[counter] += value;
    }
  }
  return result;
}

absl::StatusOr<absl::flat_hash_map<std::string, uint64_t>> Counters(
    std::string_view cgroup, std::string_view devices) {
  ASSIGN_OR_RETURN(auto text, dcfs::testonly::ReadFileToString(
                                  absl::StrCat(cgroup, "/io.stat")));
  absl::flat_hash_set<std::string_view> wanted =
      absl::StrSplit(devices, ' ', absl::SkipEmpty());
  absl::flat_hash_map<std::string, uint64_t> result;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (words.empty() || !wanted.contains(words[0])) continue;
    for (size_t i = 1; i < words.size(); ++i) {
      std::vector<std::string_view> kv = absl::StrSplit(words[i], '=');
      if (kv.size() != 2) {
        return dcfs::InvalidArgumentErrorBuilder() << "invalid io.stat field";
      }
      ASSIGN_OR_RETURN(auto value, Number(kv[1]));
      result[std::string(kv[0])] += value;
    }
  }
  return result;
}

absl::StatusOr<std::string> ReadTrace(std::string_view root) {
  ASSIGN_OR_RETURN(std::string header_text,
                   dcfs::testonly::ReadFileToString(
                       "/sys/kernel/tracing/events/header_page"));
  ASSIGN_OR_RETURN(auto header, dcfs::cost::ReadTraceFormat(header_text));
  auto data = header.fields.find("data");
  if (data == header.fields.end()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "missing trace page data field";
  }
  size_t page_size = data->second.offset + data->second.size;
  absl::flat_hash_map<uint32_t, dcfs::cost::TraceFormat> formats;
  for (std::string_view event :
       {"dcfs_cost/file_open", "dcfs_cost/bio_queue", "ext4/ext4_writepages",
        "ext4/ext4_writepages_result", "ext4/ext4_evict_inode"}) {
    auto text = dcfs::testonly::ReadFileToString(
        absl::StrCat(root, "/events/", event, "/format"));
    if (absl::IsNotFound(text.status()) && absl::StartsWith(event, "ext4/"))
      continue;
    RETURN_IF_ERROR(text.status());
    ASSIGN_OR_RETURN(auto format, dcfs::cost::ReadTraceFormat(*text));
    formats[format.id] = std::move(format);
  }
  ASSIGN_OR_RETURN(
      auto cpus, dcfs::testonly::ListDirectory(absl::StrCat(root, "/per_cpu")));
  std::vector<dcfs::cost::RawEvent> events;
  for (const auto &cpu : cpus) {
    ASSIGN_OR_RETURN(
        auto fd, dcfs::backing::Openat(
                     dcfs::DirFd::Cwd(),
                     absl::StrCat(root, "/per_cpu/", cpu, "/trace_pipe_raw"),
                     O_RDONLY | O_NONBLOCK));
    std::string page(page_size, '\0');
    while (true) {
      auto read = dcfs::backing::Read(fd, page.data(), page.size());
      // O_NONBLOCK returns EAGAIN once this frozen buffer is drained; no retry.
      if (!read.ok() && dcfs::StatusToErrno(read.status()) == EAGAIN) break;
      RETURN_IF_ERROR(read.status());
      if (*read == 0) break;
      ASSIGN_OR_RETURN(auto batch,
                       dcfs::cost::ReadTracePage(
                           std::string_view(page).substr(0, *read), header));
      for (auto &event : batch) events.push_back(std::move(event));
    }
  }
  return dcfs::cost::CanonicalTrace(std::move(events), formats);
}

absl::Status Run(int argc, char **argv) {
  if (argc >= 5 && (std::string_view(argv[1]) == "counts" ||
                    std::string_view(argv[1]) == "report")) {
    std::string_view cgroup = argv[2];
    ASSIGN_OR_RETURN(auto disks, Disks(argv[3], argv[4]));
    ASSIGN_OR_RETURN(auto devices, Devices(disks));
    ASSIGN_OR_RETURN(auto cgid, CgroupId(cgroup));
    if (std::string_view(argv[1]) == "counts" && argc == 5) {
      RETURN_IF_ERROR(Start(devices, cgid));
      ASSIGN_OR_RETURN(auto counts, Counts(disks));
      absl::PrintF("%u %u %u %u %u\n", counts[0], counts[1], counts[2],
                   counts[3], counts[4]);
      return absl::OkStatus();
    }
    if (argc != 6) {
      return dcfs::InvalidArgumentErrorBuilder() << "report needs baseline";
    }
    dcfs::syscalls::sync();
    ASSIGN_OR_RETURN(auto io, Counters(cgroup, devices));
    dcfs::cost::Attribution result;
    if (!devices.empty()) {
      RETURN_IF_ERROR(Write(absl::StrCat(kInstance, "/tracing_on"), "0"));
      ASSIGN_OR_RETURN(auto cpus, dcfs::testonly::ListDirectory(
                                      absl::StrCat(kInstance, "/per_cpu")));
      for (const auto &cpu : cpus) {
        ASSIGN_OR_RETURN(auto stats,
                         dcfs::testonly::ReadFileToString(absl::StrCat(
                             kInstance, "/per_cpu/", cpu, "/stats")));
        RETURN_IF_ERROR(dcfs::cost::CheckTraceStats(stats));
      }
      ASSIGN_OR_RETURN(auto profile,
                       dcfs::testonly::ReadFileToString(
                           absl::StrCat(kTracing, "/kprobe_profile")));
      RETURN_IF_ERROR(dcfs::cost::CheckProbeProfile(profile));
      ASSIGN_OR_RETURN(auto btf, dcfs::testonly::ReadFileToString(
                                     "/sys/kernel/btf/vmlinux"));
      ASSIGN_OR_RETURN(auto layout, dcfs::cost::ReadLayout(btf));
      ASSIGN_OR_RETURN(auto trace, ReadTrace(kInstance));
      ASSIGN_OR_RETURN(
          result, dcfs::cost::AttributeWrites(trace, devices, cgid, layout));
    }
    RETURN_IF_ERROR(dcfs::cost::ReconcileWrites(result, io["wbytes"]));
    ASSIGN_OR_RETURN(
        auto ledger,
        dcfs::backing::Openat(dcfs::DirFd::Cwd(), "/tmp/cost-file-writes",
                              O_WRONLY | O_CREAT | O_TRUNC, 0600));
    std::string text = absl::StrCat(result.raw_bytes, " ",
                                    result.excluded_bytes, "\n", result.ledger);
    ASSIGN_OR_RETURN(auto written,
                     dcfs::backing::Write(ledger, text.data(), text.size()));
    if (written != text.size()) {
      return dcfs::InternalErrorBuilder() << "short attribution ledger write";
    }
    absl::FPrintF(
        stderr,
        "COST-ATTRIBUTION raw_write_bytes=%u sqlite_wal_index_bytes=%u\n",
        result.raw_bytes, result.excluded_bytes);
    ASSIGN_OR_RETURN(auto counts, Counts(disks));
    std::vector<std::string_view> before =
        absl::StrSplit(argv[5], ' ', absl::SkipEmpty());
    if (before.size() != counts.size()) {
      return dcfs::InvalidArgumentErrorBuilder() << "invalid disk baseline";
    }
    for (size_t i = 0; i < counts.size(); ++i) {
      ASSIGN_OR_RETURN(auto value, Number(before[i]));
      counts[i] -= value;
    }
    ASSIGN_OR_RETURN(auto cpu, dcfs::testonly::ReadFileToString(
                                   absl::StrCat(cgroup, "/cpu.stat")));
    uint64_t usage = 0;
    bool found_usage = false;
    for (std::string_view line : absl::StrSplit(cpu, '\n')) {
      if (absl::ConsumePrefix(&line, "usage_usec ")) {
        ASSIGN_OR_RETURN(usage, Number(line));
        found_usage = true;
      }
    }
    if (!found_usage) {
      return dcfs::InvalidArgumentErrorBuilder() << "missing usage_usec";
    }
    absl::PrintF(
        "COST cpu_us=%u reads=%u writes=%u sectors_read=%u sectors_written=%u "
        "flushes=%u dcfs_reads=%u dcfs_writes=%u dcfs_read_bytes=%u "
        "dcfs_write_bytes=%u\n",
        usage, counts[0], counts[1], counts[2], counts[3], counts[4],
        io["rios"], io["wios"], io["rbytes"],
        io["wbytes"] - result.excluded_bytes);
    return absl::OkStatus();
  }
  if (argc == 3 && std::string_view(argv[1]) == "layout") {
    ASSIGN_OR_RETURN(std::string btf,
                     dcfs::testonly::ReadFileToString(argv[2]));
    ASSIGN_OR_RETURN(auto layout, dcfs::cost::ReadLayout(btf));
    for (const auto &[key, value] : layout) absl::PrintF("%s %u\n", key, value);
    return absl::OkStatus();
  }
  if (argc == 6 && std::string_view(argv[1]) == "writes") {
    ASSIGN_OR_RETURN(std::string btf,
                     dcfs::testonly::ReadFileToString(argv[2]));
    ASSIGN_OR_RETURN(auto layout, dcfs::cost::ReadLayout(btf));
    ASSIGN_OR_RETURN(std::string trace, ReadTrace(argv[3]));
    uint64_t cgroup = 0;
    if (!absl::SimpleAtoi(argv[5], &cgroup)) {
      return dcfs::InvalidArgumentErrorBuilder() << "invalid cgroup ID";
    }
    ASSIGN_OR_RETURN(auto result, dcfs::cost::AttributeWrites(trace, argv[4],
                                                              cgroup, layout));
    absl::PrintF("%u %u\n%s", result.raw_bytes, result.excluded_bytes,
                 result.ledger);
    return absl::OkStatus();
  }
  return dcfs::InvalidArgumentErrorBuilder()
         << "usage: cost_attribution layout BTF | writes BTF TRACE DEVICES "
            "CGID";
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): only allocation failure can
// escape.
int main(int argc, char **argv) {
  absl::Status status = Run(argc, argv);
  if (status.ok()) return 0;
  absl::FPrintF(stderr, "cost attribution: %s\n", status.ToString());
  return 1;
}
