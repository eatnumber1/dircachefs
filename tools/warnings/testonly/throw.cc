// SPDX-License-Identifier: MIT
// A real throw, not a feature macro: the compiler must reject this fixture.
namespace dcfs {
void ThrowFixture() { throw 0; }
}  // namespace dcfs
