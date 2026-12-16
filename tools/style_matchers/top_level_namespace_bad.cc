// Known-bad input of top_level_namespace.query.
namespace other {  // HIT
int Value();
}  // namespace other

namespace dcfs_other::inner {  // HIT
int Qualified();
}  // namespace dcfs_other::inner

namespace outer {  // HIT
namespace nested {
int Deep();
}  // namespace nested
namespace {
[[maybe_unused]] int Hidden();
}  // namespace
}  // namespace outer

inline namespace versioned {  // HIT
int V1();
}  // namespace versioned

namespace std {  // HIT
struct ReopenedStd;
}  // namespace std

// Written by hand, not the empty one ABSL_FLAG expands to.
namespace absl {  // HIT
int OurHelper();
}  // namespace absl

extern "C++" {
namespace wrapped {  // HIT
int InALinkageBlock();
}  // namespace wrapped
}  // extern "C++"
