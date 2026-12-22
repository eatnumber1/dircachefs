// Known-bad input of banned_std.query.
#include <chrono>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

std::function<void()> bad_callback;  // HIT
std::unordered_map<int, int> bad_table;  // HIT
std::unordered_set<int> bad_members;  // HIT
std::chrono::seconds bad_wait(1);  // HIT

auto BadNow() { return std::chrono::steady_clock::now(); }  // HIT

std::map<int, int> bad_ordered_table;  // HIT
std::set<int> bad_ordered_members;  // HIT
std::multimap<int, int> bad_ordered_multitable;  // HIT
std::multiset<int> bad_ordered_multimembers;  // HIT

std::string BadText(int n) { return std::to_string(n); }  // HIT

int BadParse(const std::string &text) { return std::stoi(text); }  // HIT
long BadParseLong(const std::string &text) { return std::stol(text); }  // HIT
unsigned long BadParseUnsigned(const std::string &text) { return std::stoul(text); }  // HIT
long long BadParseLongLong(const std::string &text) { return std::stoll(text); }  // HIT
unsigned long long BadParseUnsignedLongLong(const std::string &text) { return std::stoull(text); }  // HIT
float BadParseFloat(const std::string &text) { return std::stof(text); }  // HIT
double BadParseDouble(const std::string &text) { return std::stod(text); }  // HIT
long double BadParseLongDouble(const std::string &text) { return std::stold(text); }  // HIT

int BadAdd(int a, int b) { return a + b; }
auto bad_bound = std::bind(BadAdd, 1, std::placeholders::_1);  // HIT

// A name spelled in a template argument, an alias or a return type is a use
// of the type where it is spelled: the matcher reports that line.
std::vector<std::map<int, int>> bad_nested;  // HIT
using BadAlias = std::map<int, int>;  // HIT
std::map<int, int> BadMake() { return {}; }  // HIT

// The same without template arguments, which the compiler deduces.
std::set bad_deduced_members{1, 2};  // HIT
std::map bad_deduced_table = BadMake();  // HIT
std::function bad_deduced_callback = BadAdd;  // HIT
int BadDeducedTemporary() { return static_cast<int>(std::set{1, 2}.size()); }  // HIT
int BadDeducedCast() { return static_cast<int>(std::set{1}.size()); }  // HIT
int BadDeducedNew() { return static_cast<int>((new std::set{1, 2})->size()); }  // HIT
int BadDeducedLocal() { const std::set m = bad_deduced_members; return static_cast<int>(m.size()); }  // HIT

// What it does not report: a use through the alias or through `auto` names no
// banned type there, so the line that spells the type (above) is the report.
// A hit on each of these would be a second report for the one spelling.
BadAlias bad_through_alias;
auto bad_through_auto = BadMake();
