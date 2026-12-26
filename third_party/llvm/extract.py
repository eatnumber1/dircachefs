# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Unpacks the archives of the pinned C/C++ toolchain (plan step 7.1b).

    extract.py llvm ARCHIVE STRIP_PREFIX OUT_DIR
    extract.py deb DATA_TAR_XZ OUT_DIR [--strip-prefix DIR]

`llvm` unpacks LLVM's release tarball without what no dcfs build step uses.
The Linux x86_64 release is 1.9 GB packed and 12 GB unpacked, most of it the
static libraries of LLVM, clang, MLIR and flang, lldb and the tools of flang,
MLIR and the clang tooling libraries: unpacking all of it took 12 to 17
minutes of every pin change. The members matched by SKIP are not written, and
neither is a link whose target is one of them (`bin/llvm-ml64 -> llvm-ml`
would dangle); a chain of links that still dangles afterwards is an error. Everything the toolchain uses is kept: clang, lld, the llvm-*
binutils, llvm-profdata and llvm-cov, clang-tidy, clang-format and
clang-query, the headers, libc++, libunwind and compiler-rt;
//third_party/llvm:extract_test checks the list against what toolchains_llvm
refers to. The repository rule watches this file, so editing the skip list
refetches the repository.

`deb` unpacks the data.tar.xz of a Debian package. Debian's absolute symlinks
(`/lib64/ld-linux-x86-64.so.2 -> /lib/x86_64-linux-gnu/ld-linux-x86-64.so.2`)
are written as relative links, so that the tree can be moved (the repository
contents cache, vendoring, remote execution). With --strip-prefix only the
files under that directory are unpacked, directly into OUT_DIR.

`usrmerge` adds the `lib` and `lib64` links of a merged-usr tree (Debian 13)
to the sysroot once its packages are unpacked.

LLVM's archive is an .xz of some 480 blocks, each compressed by itself, so
`llvm` decodes several at once (XzBlocks): 1.9 GB through one decoder took 234 s
of every cold start on 4 CPUs (2026-12-26). The bytes written are the same.

Both unpack with the `data` extraction filter (no absolute paths, no links out
of OUT_DIR) and fail when nothing is written.
"""

import argparse
import bisect
import concurrent.futures
import io
import lzma
import os
import re
import sys
import tarfile
import zlib

SKIP = re.compile(
    "|".join([
        # Static libraries of LLVM, clang, MLIR, flang, lld, Polly (the
        # runtime libraries are in lib/<triple>/ and lib/clang/).
        r"lib/[^/]+\.a",
        r"lib/(cmake|python[0-9.]*|objects-RELEASE|libear|libscanbuild)"
        r"(/.*)?",
        r"lib/(liblldb[^/]*|libclang\.so[^/]*|libLTO\.so[^/]*|LLVMPolly\.so"
        r"|libRemarks\.so[^/]*|libmlir_[^/]*)",
        # Headers of the compiler libraries (libc++'s are include/c++).
        r"include/(llvm|llvm-c|clang|clang-c|mlir|mlir-c|flang|lld|lldb"
        r"|polly|clang-tidy|clang-include-fixer)(/.*)?",
        # Tools nothing here runs.
        r"bin/(mlir-[^/]*|flang[^/]*|f18[^/]*|fir-[^/]*|bbc|tco|lldb[^/]*"
        r"|clang-repl|clang-check|clang-doc|clang-change-namespace"
        r"|clang-move|clang-include-fixer|clang-reorder-fields"
        r"|clang-refactor|clang-extdef-mapping|clang-installapi"
        r"|clang-nvlink-wrapper|clang-sycl-linker|clang-linker-wrapper"
        r"|find-all-symbols|c-index-test|modularize|pp-trace|bugpoint"
        r"|opt|llc|lli|llvm-lto[0-9]*|llvm-reduce|llvm-ir2vec"
        r"|llvm-dwarfutil|llvm-c-test|llvm-exegesis|llvm-bolt[^/]*"
        r"|llvm-jitlink|llvm-split|llvm-gsymutil|llvm-cfi-verify"
        r"|llvm-profgen|llvm-mca|llvm-rtdyld|llvm-debuginfo-analyzer"
        r"|llvm-ml|sancov|dsymutil|perf2bolt|merge-fdata)",
    ]))


# Decoders at once, and the largest block decoded whole in memory (LLVM's are
# 24 MiB). At most 2 * MAX_WORKERS + 1 decoded blocks are held. LLVM's archive
# peaked at 0.4 GiB with 4 decoders and at 0.8 GiB with 8 (2026-12-26); many
# builds share a machine, so 4.
MAX_WORKERS = 4
MAX_BLOCK_BYTES = 64 * 2**20


class ExtractError(Exception):
    pass


# The .xz format: https://tukaani.org/xz/xz-file-format.txt. A stream is a
# header (12 bytes), blocks, an index of their sizes and a footer (12 bytes).
_XZ_EDGE = 12


def _read_number(data, at):
    """The multibyte integer (1.2) of `data` at `at`, and where it ends."""
    value = shift = 0
    while True:
        byte = data[at]
        at += 1
        value |= (byte & 0x7F) << shift
        shift += 7
        if not byte & 0x80:
            return value, at


def _write_number(value):
    out = bytearray()
    while value >= 0x80:
        out.append(value & 0x7F | 0x80)
        value >>= 7
    out.append(value)
    return bytes(out)


def _padded(size):
    return (size + 3) & ~3


def _with_crc(data):
    return data + zlib.crc32(data).to_bytes(4, "little")


def xz_index(records):
    """An xz index (4) of `records`, [(unpadded size, uncompressed size)]."""
    index = b"\0" + _write_number(len(records)) + b"".join(
        _write_number(size) for record in records for size in record)
    return _with_crc(index.ljust(_padded(len(index)), b"\0"))


def xz_footer(header, index):
    """The footer (2.1.2) of a stream with this header and index."""
    fields = (len(index) // 4 - 1).to_bytes(4, "little") + header[6:8]
    return zlib.crc32(fields).to_bytes(4, "little") + fields + b"YZ"


def _read_index(file):
    """The stream header and the index records of an .xz file, or None where
    it is not one stream from the first byte to the last."""
    size = file.seek(0, os.SEEK_END)
    if size < 2 * _XZ_EDGE:
        return None
    file.seek(0)
    header = file.read(_XZ_EDGE)
    file.seek(size - _XZ_EDGE)
    footer = file.read(_XZ_EDGE)
    index_size = (int.from_bytes(footer[4:8], "little") + 1) * 4
    index_at = size - _XZ_EDGE - index_size
    if index_at < _XZ_EDGE:
        return None
    file.seek(index_at)
    index = file.read(index_size)
    if (index != _with_crc(index[:-4]) or index[0] != 0
            or footer != xz_footer(header, index)):
        return None
    count, at = _read_number(index, 1)
    records = []
    for _ in range(count):
        unpadded, at = _read_number(index, at)
        uncompressed, at = _read_number(index, at)
        records.append((unpadded, uncompressed))
    if _XZ_EDGE + sum(_padded(r[0]) for r in records) != index_at:
        return None  # another stream comes first
    return header, records


class XzBlocks(io.RawIOBase):
    """The uncompressed bytes of an .xz file, its blocks decoded by `workers`
    threads ahead of the reader (lzma drops the GIL while it decodes).

    A block that a seek passes over is not decoded, unless a worker had begun.
    """

    def __init__(self, file, header, records, workers):
        super().__init__()
        self._file = file
        self._header = header
        self._records = records
        self._workers = workers
        self._offsets = [_XZ_EDGE]  # where each block starts in the file
        self._starts = [0]  # and in the uncompressed bytes
        for unpadded, uncompressed in records:
            self._offsets.append(self._offsets[-1] + _padded(unpadded))
            self._starts.append(self._starts[-1] + uncompressed)
        self._at = 0
        self._decoded = {}  # block number: the future of its bytes
        self._pool = concurrent.futures.ThreadPoolExecutor(workers)

    def _decode(self, number):
        """The bytes of a block, which lzma decodes and checks as a stream
        that has only this block."""
        unpadded, uncompressed = self._records[number]
        block = os.pread(self._file.fileno(), _padded(unpadded),
                         self._offsets[number])
        index = xz_index([(unpadded, uncompressed)])
        return lzma.decompress(
            self._header + block + index + xz_footer(self._header, index),
            format=lzma.FORMAT_XZ)

    def _block(self, number):
        # The block before stays: tarfile steps back one byte at each member.
        wanted = range(max(number - 1, 0),
                       min(number + 2 * self._workers, len(self._records)))
        for other in [n for n in self._decoded if n not in wanted]:
            self._decoded.pop(other).cancel()
        for other in wanted:
            if other >= number and other not in self._decoded:
                self._decoded[other] = self._pool.submit(self._decode, other)
        return self._decoded[number].result()

    def readable(self):
        return True

    def seekable(self):
        return True

    def tell(self):
        return self._at

    def seek(self, offset, whence=os.SEEK_SET):
        base = {os.SEEK_SET: 0, os.SEEK_CUR: self._at,
                os.SEEK_END: self._starts[-1]}[whence]
        self._at = base + offset
        return self._at

    def readinto(self, buffer):
        if self._at >= self._starts[-1]:
            return 0
        number = bisect.bisect_right(self._starts, self._at) - 1
        begin = self._at - self._starts[number]
        part = memoryview(self._block(number))[begin:begin + len(buffer)]
        buffer[:len(part)] = part
        self._at += len(part)
        return len(part)

    def close(self):
        self._pool.shutdown(cancel_futures=True)
        self._decoded.clear()
        super().close()


def open_xz(file):
    """The uncompressed bytes of the .xz `file`: through XzBlocks, or through
    one decoder where a block is too large to hold in memory or the file is
    not one stream."""
    found = _read_index(file)
    if found is None or max(
            (r[1] for r in found[1]), default=0) > MAX_BLOCK_BYTES:
        file.seek(0)
        return lzma.open(file)
    workers = min(len(os.sched_getaffinity(0)), MAX_WORKERS)
    return io.BufferedReader(XzBlocks(file, *found, workers), 2**20)


def _normal(name):
    return os.path.normpath(name).lstrip("/") if name else ""


def _link_target(name, linkname):
    """The archive path a symlink at `name` with target `linkname` names."""
    return _normal(os.path.join(os.path.dirname(name), linkname))


def _dangling_links(out):
    """The symlinks under `out` whose target does not exist."""
    found = []
    for root, dirs, files in os.walk(out):
        for entry in dirs + files:
            path = os.path.join(root, entry)
            if os.path.islink(path) and not os.path.exists(path):
                found.append(os.path.relpath(path, out))
    return sorted(found)


def extract_llvm(archive, prefix, out):
    prefix = prefix.rstrip("/") + "/"
    kept = skipped = 0
    with open(archive, "rb") as file, open_xz(file) as data, \
            tarfile.open(fileobj=data, mode="r:", copybufsize=2**20) as tar:
        for member in tar:
            if not member.name.startswith(prefix):
                continue
            member.name = _normal(member.name[len(prefix):])
            if not member.name:
                continue
            if member.islnk():
                if not member.linkname.startswith(prefix):
                    raise ExtractError(
                        f"{archive}: {member.name} is a hard link to"
                        f" {member.linkname}, outside {prefix!r}")
                target = _normal(member.linkname[len(prefix):])
                member.linkname = target
            elif member.issym():
                target = _link_target(member.name, member.linkname)
            else:
                target = None
            if SKIP.fullmatch(member.name) or (
                    target is not None and SKIP.fullmatch(target)):
                skipped += member.size
                continue
            kept += 1
            tar.extract(member, out, filter="data")
    if not kept:
        raise ExtractError(
            f"{archive}: no member under {prefix!r} was written (wrong strip"
            " prefix?)")
    # A link to a link to a skipped file passes the check above.
    dangling = _dangling_links(out)
    if dangling:
        raise ExtractError(
            "links to files the skip list leaves out: " + ", ".join(dangling))
    return kept, skipped


def extract_deb(data, out, strip_prefix=""):
    strip = _normal(strip_prefix)
    written = 0
    with tarfile.open(data, mode="r|xz") as tar:
        for member in tar:
            name = _normal(member.name)
            if strip:
                if not name.startswith(strip + "/"):
                    continue
                name = name[len(strip) + 1:]
            if not name:
                continue
            member.name = name
            if member.issym() and member.linkname.startswith("/"):
                if strip:
                    raise ExtractError(
                        f"{data}: {name} is an absolute link, which cannot"
                        " be relative once the directory is flattened")
                member.linkname = os.path.relpath(
                    member.linkname.lstrip("/"), os.path.dirname(name) or ".")
            elif member.islnk():
                member.linkname = _normal(member.linkname)
                if strip:
                    member.linkname = member.linkname[len(strip) + 1:]
            written += 1
            tar.extract(member, out, filter="data")
    if not written:
        raise ExtractError(f"{data}: nothing was unpacked (wrong prefix?)")
    for root, dirs, files in os.walk(out):
        for entry in dirs + files:
            path = os.path.join(root, entry)
            if os.path.islink(path) and os.readlink(path).startswith("/"):
                raise ExtractError(f"{path}: an absolute link is left")
    return written


def usrmerge(out):
    """Links lib and lib64 to usr/lib and usr/lib64 where OUT has no such
    directory: Debian 13's packages are merged-usr (libc.so's linker script
    names /lib/x86_64-linux-gnu/libc.so.6 and /lib64/ld-linux-x86-64.so.2),
    and the sysroot has no /lib of its own to hold the links."""
    for name in ("lib", "lib64"):
        path = os.path.join(out, name)
        if os.path.isdir(os.path.join(out, "usr", name)) \
                and not os.path.lexists(path):
            os.symlink("usr/" + name, path)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = parser.add_subparsers(dest="mode", required=True)
    llvm = sub.add_parser("llvm")
    llvm.add_argument("archive")
    llvm.add_argument("strip_prefix")
    llvm.add_argument("out")
    deb = sub.add_parser("deb")
    deb.add_argument("archive")
    deb.add_argument("out")
    deb.add_argument("--strip-prefix", default="")
    merge = sub.add_parser("usrmerge")
    merge.add_argument("out")
    args = parser.parse_args(argv)
    try:
        if args.mode == "llvm":
            kept, skipped = extract_llvm(args.archive, args.strip_prefix,
                                         args.out)
            print(f"extract.py: {kept} members written, {skipped >> 20} MiB"
                  " skipped")
        elif args.mode == "usrmerge":
            usrmerge(args.out)
        else:
            extract_deb(args.archive, args.out, args.strip_prefix)
    except ExtractError as e:
        print(f"extract.py: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
