// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The FUSE protocol header of each kernel we build agrees with the one
// dcfs compiles against, in what fusewire/fuse_wire.cc depends on
// (fuse_layout_facts.inc). Each failure names the kernel, the struct and
// the field, and prints both values.
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/strings/str_cat.h"
#include "fusewire/fuse_layout_facts.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

constexpr std::string_view kMinor = "FUSE_KERNEL_MINOR_VERSION";

// FUSE_COMPAT_SETXATTR_IN_SIZE: the prefix of fuse_setxattr_in the kernel
// sends unless FUSE_SETXATTR_EXT is granted, which dcfs never does.
constexpr std::string_view kCompatSetxattrSize = "FUSE_COMPAT_SETXATTR_IN_SIZE";

struct Header {
  std::string kernel;
  absl::btree_map<std::string_view, Fact> facts;
};

Header ReadHeader(std::string_view kernel, std::span<const Fact> facts,
                  std::span<const Fact> late) {
  Header header{.kernel = std::string(kernel), .facts = {}};
  for (std::span<const Fact> table : {facts, late}) {
    for (const Fact &fact : table) {
      EXPECT_TRUE(header.facts.emplace(fact.name, fact).second)
          << kernel << ": " << fact.name << " is in the table twice";
    }
  }
  return header;
}

std::string Describe(const Fact &fact) {
  switch (fact.kind) {
    case Fact::Kind::kStruct:
      return absl::StrCat("size ", fact.size);
    case Fact::Kind::kField:
      return absl::StrCat("offset ", fact.offset, ", size ", fact.size,
                          fact.is_signed ? ", signed" : ", unsigned");
    case Fact::Kind::kConstant:
      return absl::StrCat("value ", fact.value);
  }
  return "";
}

bool Same(const Fact &kernel, const Fact &vendored) {
  switch (vendored.kind) {
    case Fact::Kind::kStruct:
      return kernel.size == vendored.size ||
             (vendored.kernel_may_be_larger && kernel.size > vendored.size);
    case Fact::Kind::kField:
      return kernel.offset == vendored.offset && kernel.size == vendored.size &&
             kernel.is_signed == vendored.is_signed;
    case Fact::Kind::kConstant:
      return kernel.value == vendored.value;
  }
  return false;
}

// The kernel speaks no later protocol than the header dcfs speaks.
void CheckMinor(const Header &kernel, const Header &vendored,
                std::vector<std::string> &problems) {
  uint64_t kernel_minor = kernel.facts.at(kMinor).value;
  uint64_t vendored_minor = vendored.facts.at(kMinor).value;
  if (kernel_minor > vendored_minor) {
    problems.push_back(absl::StrCat(
        kernel.kernel, ": protocol minor ", kernel_minor,
        " is later than the vendored header's ", vendored_minor,
        " (third_party/linux_uapi/README.md, \"Updating the pin\")"));
  }
}

// Every fact of dcfs's header is the kernel's too, unless it appeared in a
// later minor than the kernel's.
void CheckAgainstVendored(const Header &kernel, const Header &vendored,
                          std::vector<std::string> &problems) {
  uint64_t kernel_minor = kernel.facts.at(kMinor).value;
  for (const auto &[name, fact] : vendored.facts) {
    // The minors differ by design, and are compared apart.
    if (name == kMinor) continue;
    auto found = kernel.facts.find(name);
    if (found == kernel.facts.end()) {
      if (fact.since_minor <= kernel_minor) {
        problems.push_back(absl::StrCat(
            kernel.kernel, ": ", name, " is missing, and appeared in minor ",
            fact.since_minor, ", not after the kernel's ", kernel_minor));
      }
    } else if (!Same(found->second, fact)) {
      problems.push_back(absl::StrCat(
          kernel.kernel, ": ", name, " is ", Describe(found->second),
          " in the kernel and ", Describe(fact), " in dcfs's header"));
    }
  }
  for (const auto &[name, fact] : kernel.facts) {
    if (!vendored.facts.contains(name)) {
      problems.push_back(
          absl::StrCat(kernel.kernel, ": ", name, " is not in dcfs's table"));
    }
  }
}

// A kernel's struct may be larger than dcfs's, but every field dcfs uses
// must lie inside it (fuse_setxattr_in: inside the compat prefix).
void CheckFieldsInside(const Header &kernel,
                       std::vector<std::string> &problems) {
  for (const auto &[name, fact] : kernel.facts) {
    if (fact.kind != Fact::Kind::kField) continue;
    std::string_view strukt = name.substr(0, name.find('.'));
    auto in = kernel.facts.find(strukt);
    if (in == kernel.facts.end()) {
      problems.push_back(
          absl::StrCat(kernel.kernel, ": ", name, " has no struct entry"));
      continue;
    }
    size_t limit = strukt == "fuse_setxattr_in"
                       ? kernel.facts.at(kCompatSetxattrSize).value
                       : in->second.size;
    if (fact.offset + fact.size > limit) {
      problems.push_back(absl::StrCat(kernel.kernel, ": ", name, " ends at ",
                                      fact.offset + fact.size, ", past the ",
                                      limit, " bytes of its struct"));
    }
  }
}

Header Vendored() {
  return ReadHeader("the vendored header", VendoredFacts(),
                    VendoredLateFacts());
}

// One failure for each difference, so that each prints on a line of its own.
void ExpectAgreement(const Header &kernel) {
  std::vector<std::string> problems;
  Header vendored = Vendored();
  CheckMinor(kernel, vendored, problems);
  CheckAgainstVendored(kernel, vendored, problems);
  CheckFieldsInside(kernel, problems);
  for (const std::string &problem : problems) ADD_FAILURE() << problem;
}

TEST(FuseLayoutTest, Linux612AgreesWithTheVendoredHeader) {
  ExpectAgreement(
      ReadHeader("linux-6.12.122", Kernel6_12Facts(), Kernel6_12LateFacts()));
}

TEST(FuseLayoutTest, Linux618AgreesWithTheVendoredHeader) {
  ExpectAgreement(
      ReadHeader("linux-6.18.68", Kernel6_18Facts(), Kernel6_18LateFacts()));
}

TEST(FuseLayoutTest, TheNewestKernelAgreesWithTheVendoredHeader) {
  ExpectAgreement(
      ReadHeader("linux-7.3.9", KernelLatestFacts(), KernelLatestLateFacts()));
}

TEST(FuseLayoutTest, TheVendoredHeaderAgreesWithItself) {
  ExpectAgreement(ReadHeader("the vendored header (again)", VendoredFacts(),
                             VendoredLateFacts()));
}

}  // namespace
}  // namespace dcfs
