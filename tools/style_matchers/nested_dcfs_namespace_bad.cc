// Known-bad input of nested_dcfs_namespace.query.
namespace dcfs::foo {  // HIT
int Value();
}  // namespace dcfs::foo

namespace dcfs {
namespace bar {  // HIT
int Other();
}  // namespace bar

namespace syscalls {
namespace deeper {  // HIT
int Third();
}  // namespace deeper
}  // namespace syscalls

namespace outer {  // HIT
namespace {
[[maybe_unused]] int Hidden();
}  // namespace
}  // namespace outer

inline namespace versioned {  // HIT
int V1();
}  // namespace versioned
}  // namespace dcfs

namespace bedrock::inner {  // HIT
int Fourth();
}  // namespace bedrock::inner
