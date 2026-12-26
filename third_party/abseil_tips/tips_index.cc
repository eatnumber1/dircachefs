// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "third_party/abseil_tips/tips_index.h"

#include <string>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/status.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

struct Tip {
  std::string title;
  TipPost post;
  std::string body;
};

}  // namespace

absl::StatusOr<TipsIndex> IndexTips(std::vector<TipPost> posts) {
  static const absl::NoDestructor<RE2> kName(R"(.*-totw-(\d+)\.md)");
  static const absl::NoDestructor<RE2> kFrontMatter(
      R"((?s)---\n(.*?\n)---\n\n?(.*))");
  static const absl::NoDestructor<RE2> kPublished(R"((?m)^published: true$)");
  static const absl::NoDestructor<RE2> kTitle(
      R"re((?m)^title: "[^"\n:]*: (.*)"$)re");
  static const absl::NoDestructor<RE2> kEntity(R"(&#?\w+;)");
  // A name starts with the date, so the later file of a tip comes last.
  absl::c_sort(posts, [](const TipPost &a, const TipPost &b) {
    return a.name < b.name;
  });
  absl::btree_map<int, Tip> tips;
  for (TipPost &post : posts) {
    int number = 0;
    std::string front;
    Tip tip;
    if (!RE2::FullMatch(post.name, *kName, &number) ||
        !RE2::FullMatch(post.text, *kFrontMatter, &front, &tip.body)) {
      return InvalidArgumentErrorBuilder() << post.name << " is not a tip";
    }
    if (!RE2::PartialMatch(front, *kPublished)) continue;
    if (!RE2::PartialMatch(front, *kTitle, &tip.title)) {
      return InvalidArgumentErrorBuilder() << post.name << " has no title";
    }
    RE2::GlobalReplace(&tip.title, "<[^>]+>", "");
    if (RE2::PartialMatch(
            absl::StrReplaceAll(tip.title,
                                {{"&amp;", ""}, {"&lt;", ""}, {"&gt;", ""}}),
            *kEntity)) {
      return UnimplementedErrorBuilder()
             << post.name
             << " has an HTML entity this does not know: " << tip.title;
    }
    absl::StrReplaceAll({{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}},
                        &tip.title);
    tip.post = std::move(post);
    tips.insert_or_assign(number, std::move(tip));
  }
  TipsIndex result;
  for (const auto &[number, tip] : tips) {
    absl::StrAppend(&result.index, number, "\t", tip.title, "\t_posts/",
                    tip.post.name, "\n");
    absl::StrAppend(&result.text, result.text.empty() ? "" : "\n", "# TotW #",
                    number, ": ", tip.title, "\n\n", tip.body);
  }
  return result;
}

}  // namespace dcfs
