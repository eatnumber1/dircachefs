// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// One finding of -Weverything (-Wmissing-prototypes), which is an error here:
// the compiler must reject this fixture (:warnings_on_test), or the flags are
// not on.
namespace dcfs {
int Finding() { return 0; }
}  // namespace dcfs
