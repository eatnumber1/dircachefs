// Known-good input of nested_dcfs_namespace.query: flat dcfs, its two
// sub-namespaces, anonymous namespaces (inside dcfs and inside a
// sub-namespace) and a namespace outside dcfs.
namespace dcfs {

int Flat();

namespace syscalls {
int Wrapped();
namespace {
[[maybe_unused]] int Local();
}  // namespace
}  // namespace syscalls

namespace sqlite3 {
class Connection;
}  // namespace sqlite3

namespace {
[[maybe_unused]] int FileLocal();
}  // namespace

}  // namespace dcfs

namespace dcfs_other::inner {
int Outside();
}  // namespace dcfs_other::inner
