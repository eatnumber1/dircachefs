// Known-good input of top_level_namespace.query: namespace dcfs (also
// spelled `dcfs::syscalls` and with namespaces nested in it, which
// nested_dcfs_namespace.query judges), anonymous namespaces at the top level
// and inside dcfs, a namespace alias, an extern "C" block with no namespace
// in it, and the empty `namespace absl {}` that ABSL_FLAG and
// ABSL_DECLARE_FLAG expand to.
#include "absl/flags/declare.h"
#include "absl/flags/flag.h"

namespace dcfs {

int Flat();

namespace syscalls {
int Wrapped();
}  // namespace syscalls

namespace {
[[maybe_unused]] int FileLocal();
}  // namespace

}  // namespace dcfs

namespace dcfs::sqlite3 {
class Connection;
}  // namespace dcfs::sqlite3

namespace {
[[maybe_unused]] int TopLevelLocal();
namespace {
[[maybe_unused]] int Doubly();
}  // namespace
}  // namespace

namespace sys = dcfs::syscalls;
namespace fs_alias = sys;

ABSL_DECLARE_FLAG(int, fixture_declared);
ABSL_FLAG(int, fixture_defined, 0, "a flag of the fixture");

extern "C" {
int c_function(void);
}  // extern "C"
