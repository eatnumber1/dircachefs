// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The generated sources of SQLite's test fixture, by the steps of the tree's
// own main.mk (the rules named below), without make (README.md):
//
//   gen_sources OUT_DIR SOURCE... -- GENERATED...
//
// is run by the genrule of BUILD.sqlite_src with TOP (the tree), TCLSH,
// TCL_LIBRARY, LEMON, MKSOURCEID and MKKEYWORDHASH, all absolute paths. SOURCE
// is relative to the tree, GENERATED names what the steps make.
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/environment.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace {

// What autosetup's configure writes for Linux with glibc (the HAVE_ macros
// os_unix.c, date.c and func.c test); main.mk's SRC lists sqlite_cfg.h.
constexpr std::string_view kSqliteCfgH =
    "#define HAVE_FDATASYNC 1\n"
    "#define HAVE_GMTIME_R 1\n"
    "#define HAVE_ISNAN 1\n"
    "#define HAVE_LOCALTIME_R 1\n"
    "#define HAVE_LSTAT 1\n"
    "#define HAVE_MALLOC_USABLE_SIZE 1\n"
    "#define HAVE_POSIX_FALLOCATE 1\n"
    "#define HAVE_STRCHRNUL 1\n"
    "#define HAVE_USLEEP 1\n"
    "#define HAVE_UTIME 1\n";

class Generator {
 public:
  // Reads the variables; the steps run in the directory `work`, as make runs
  // them in its build directory.
  Generator(absl::flat_hash_map<std::string, std::string> variables,
            std::string work)
      : variables_(std::move(variables)), work_(std::move(work)) {}

  absl::Status Generate(std::span<const std::string> sources,
                        std::span<const std::string> generated,
                        std::string_view out) {
    RETURN_IF_ERROR(Prepare());
    RETURN_IF_ERROR(MakeParserAndHeaders());
    RETURN_IF_ERROR(MakeFts5());
    RETURN_IF_ERROR(MakeTargetSource(sources, generated));
    // main.mk: sqlite3.c (AMALGAMATION_GEN_FLAGS = --linemacros=0).
    RETURN_IF_ERROR(Tcl("tool/mksqlite3c.tcl", {"--linemacros=0"}).status());
    RETURN_IF_ERROR(Copy(Work("tsrc/sqlite3ext.h"), Work("sqlite3ext.h")));
    for (std::string_view name :
         {"sqlite3.c", "sqlite3.h", "sqlite3ext.h", "tclsqlite-ex.c",
          "opcodes.h", "parse.h", "keywordhash.h", "pragma.h", "fts5.h",
          "sqlite_cfg.h"}) {
      RETURN_IF_ERROR(Copy(Work(name), absl::StrCat(out, "/", name)));
    }
    return absl::OkStatus();
  }

 private:
  std::string Top(std::string_view name) const {
    return absl::StrCat(variables_.at("TOP"), "/", name);
  }
  std::string Work(std::string_view name) const {
    return absl::StrCat(work_, "/", name);
  }

  static absl::Status Copy(std::string_view from, std::string_view to) {
    ASSIGN_OR_RETURN(std::string text, dcfs::ReadFileToString(from));
    return dcfs::WriteStringToFile(to, text);
  }

  // What the program argv[0] prints when it reads `input`, in the work
  // directory.
  absl::StatusOr<std::string> Run(const std::vector<std::string> &argv,
                                  std::string_view input = {}) const {
    ASSIGN_OR_RETURN(dcfs::ProgramRun run,
                     dcfs::RunProgram(argv[0], argv, dcfs::Capture::kStdout,
                                      {.directory = work_, .input = input}));
    if (run.wait_status != 0) {
      return dcfs::InternalErrorBuilder()
             << absl::StrJoin(argv, " ") << ": wait status " << run.wait_status
             << "\n"
             << run.output;
    }
    return std::move(run.output);
  }

  // Runs the Tcl script `script` of the tree.
  absl::StatusOr<std::string> Tcl(
      std::string_view script,
      std::initializer_list<std::string> arguments = {},
      std::string_view input = {}) const {
    std::vector<std::string> argv = {variables_.at("TCLSH"), Top(script)};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    return Run(argv, input);
  }

  absl::Status Prepare() {
    // lemon reads lempar.c beside the grammar, and mksqlite3h.tcl runs the
    // mksourceid of the directory it is in.
    RETURN_IF_ERROR(Copy(Top("tool/lempar.c"), Work("lempar.c")));
    RETURN_IF_ERROR(dcfs::syscalls::symlink(variables_.at("MKSOURCEID"),
                                            Work("mksourceid")));
    RETURN_IF_ERROR(dcfs::WriteStringToFile(Work("sqlite_cfg.h"), kSqliteCfgH));
    return Tcl("tool/mksqlite3h.tcl", {variables_.at("TOP"), "-o", "sqlite3.h"})
        .status();
  }

  // main.mk: parse.c, opcodes.h, opcodes.c, pragma.h, keywordhash.h, ctime.c,
  // shell.c and tclsqlite-ex.c.
  absl::Status MakeParserAndHeaders() {
    RETURN_IF_ERROR(Copy(Top("src/parse.y"), Work("parse.y")));
    RETURN_IF_ERROR(Run({variables_.at("LEMON"), "-S", "parse.y"}).status());
    ASSIGN_OR_RETURN(std::string parse_h,
                     dcfs::ReadFileToString(Work("parse.h")));
    ASSIGN_OR_RETURN(std::string vdbe_c,
                     dcfs::ReadFileToString(Top("src/vdbe.c")));
    ASSIGN_OR_RETURN(std::string opcodes_h, Tcl("tool/mkopcodeh.tcl", {},
                                                absl::StrCat(parse_h, vdbe_c)));
    RETURN_IF_ERROR(dcfs::WriteStringToFile(Work("opcodes.h"), opcodes_h));
    ASSIGN_OR_RETURN(std::string opcodes_c,
                     Tcl("tool/mkopcodec.tcl", {"opcodes.h"}));
    RETURN_IF_ERROR(dcfs::WriteStringToFile(Work("opcodes.c"), opcodes_c));
    RETURN_IF_ERROR(Tcl("tool/mkpragmatab.tcl").status());
    ASSIGN_OR_RETURN(std::string keywords,
                     Run({variables_.at("MKKEYWORDHASH")}));
    RETURN_IF_ERROR(dcfs::WriteStringToFile(Work("keywordhash.h"), keywords));
    RETURN_IF_ERROR(Tcl("tool/mkctimec.tcl").status());
    RETURN_IF_ERROR(Tcl("tool/mkshellc.tcl", {"shell.c"}).status());
    return Tcl("tool/mkcombo.tcl",
               {Top("ext/qrf/qrf.h"), Top("ext/qrf/qrf.c"),
                Top("src/tclsqlite.c"), "-o", "tclsqlite-ex.c"})
        .status();
  }

  // main.mk: fts5.c.
  absl::Status MakeFts5() {
    RETURN_IF_ERROR(Copy(Top("ext/fts5/fts5parse.y"), Work("fts5parse.y")));
    RETURN_IF_ERROR(
        Run({variables_.at("LEMON"), "-S", "fts5parse.y"}).status());
    RETURN_IF_ERROR(Tcl("ext/fts5/tool/mkfts5c.tcl").status());
    return Copy(Top("ext/fts5/fts5.h"), Work("fts5.h"));
  }

  // main.mk: .target_source, the directory the amalgamation is made from. It
  // has no use for sqlite.h.in and parse.y, which SRC lists.
  absl::Status MakeTargetSource(std::span<const std::string> sources,
                                std::span<const std::string> generated) {
    RETURN_IF_ERROR(dcfs::MakeDirectory(Work("tsrc")));
    for (const std::string &source : sources) {
      std::string_view name =
          std::string_view(source).substr(source.rfind('/') + 1);
      if (name == "sqlite.h.in" || name == "parse.y") continue;
      RETURN_IF_ERROR(Copy(Top(source), Work(absl::StrCat("tsrc/", name))));
    }
    for (const std::string &name : generated) {
      RETURN_IF_ERROR(Copy(Work(name), Work(absl::StrCat("tsrc/", name))));
    }
    ASSIGN_OR_RETURN(std::string vdbe,
                     dcfs::ReadFileToString(Work("tsrc/vdbe.c")));
    ASSIGN_OR_RETURN(std::string compressed,
                     Tcl("tool/vdbe-compress.tcl", {}, vdbe));
    RETURN_IF_ERROR(dcfs::WriteStringToFile(Work("tsrc/vdbe.c"), compressed));
    for (std::string_view name : {"fts5.c", "fts5.h"}) {
      RETURN_IF_ERROR(Copy(Work(name), Work(absl::StrCat("tsrc/", name))));
    }
    return absl::OkStatus();
  }

  absl::flat_hash_map<std::string, std::string> variables_;
  std::string work_;
};

absl::Status Main(std::span<const std::string> args) {
  auto separator = absl::c_find(args, "--");
  if (args.empty() || separator == args.end()) {
    return dcfs::InvalidArgumentErrorBuilder()
           << "usage: gen_sources OUT_DIR SOURCE... -- GENERATED...";
  }
  size_t sources = static_cast<size_t>(separator - args.begin()) - 1;
  ASSIGN_OR_RETURN((absl::flat_hash_map<std::string, std::string> variables),
                   dcfs::ReadEnvironment());
  for (std::string_view name : {"TOP", "TCLSH", "TCL_LIBRARY", "LEMON",
                                "MKSOURCEID", "MKKEYWORDHASH"}) {
    if (!variables[name].starts_with('/')) {
      return dcfs::InvalidArgumentErrorBuilder()
             << name << " is not an absolute path";
    }
  }
  std::string temporary = variables["TMPDIR"];
  ASSIGN_OR_RETURN(std::string work,
                   dcfs::MakeTempDirectory(
                       temporary.empty() ? "/tmp" : temporary, "gen_sources."));
  absl::Status status = Generator(std::move(variables), work)
                            .Generate(args.subspan(1, sources),
                                      args.subspan(sources + 2), args[0]);
  dcfs::RemoveAll(work);
  return status;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char *absl_nonnull *absl_nonnull argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *absl_nonnull> argv_span =
      dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string> args(argv_span.begin() + 1, argv_span.end());
  if (absl::Status status = Main(args); !status.ok()) {
    absl::FPrintF(stderr, "gen_sources: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
