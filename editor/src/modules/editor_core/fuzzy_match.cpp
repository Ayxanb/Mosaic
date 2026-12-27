#include "modules/editor_core/fuzzy_match.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <string>
#include <utility>

#include <mosaic/core/jobsystem.hpp>

namespace mosaic::editor {

namespace {

constexpr u32 kTextsPerJob = 1024u;
constexpr i32 kMatch = 1;
constexpr i32 kRun = 12; // more than a word start, so that typed text beats scattered initials
constexpr i32 kWordStart = 10;
constexpr i32 kEarly = 8;

constexpr std::array<u8, 256> kLower = [] {
  std::array<u8, 256> table{};
  for (size_t i = 0u; i < table.size(); ++i)
    table[i] = static_cast<u8>(i >= 'A' && i <= 'Z' ? i - 'A' + 'a' : i);
  return table;
}();

[[nodiscard]] constexpr u8 Lower(char c) noexcept { return kLower[static_cast<u8>(c)]; }

[[nodiscard]] constexpr bool IsLetterOrDigit(char c) noexcept {
  const u8 lower = Lower(c);
  // Bytes of a multibyte character count as letters, so that they do not split a word.
  return (lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9') || lower >= 0x80u;
}

[[nodiscard]] bool StartsWord(std::string_view text, size_t i) noexcept {
  if (!IsLetterOrDigit(text[i]))
    return false;
  if (i == 0u || !IsLetterOrDigit(text[i - 1u]))
    return true;
  const bool upper = text[i] >= 'A' && text[i] <= 'Z';
  return upper && text[i - 1u] >= 'a' && text[i - 1u] <= 'z';
}

[[nodiscard]] bool InOrder(std::string_view query, std::string_view text) noexcept {
  size_t found = 0u;
  for (size_t i = 0u; i < text.size() && found < query.size(); ++i) {
    if (Lower(text[i]) == Lower(query[found]))
      ++found;
  }
  return found == query.size();
}

// FuzzyScore with the query prepared once, for searching many texts.
class FuzzyQuery {
public:
  // `query` must outlive the object.
  explicit FuzzyQuery(std::string_view query) noexcept;

  [[nodiscard]] std::optional<i32> Score(std::string_view text) const noexcept;

private:
  // Only the first characters of a longer query are scored; all of them must still match.
  static constexpr size_t kScored = 64u;

  std::string_view query_;
  std::array<u64, 256> places_{}; // Per text byte, the scored query positions it can take.
};

FuzzyQuery::FuzzyQuery(std::string_view query) noexcept : query_(query) {
  // Both cases of a letter get the same entry, so that a text byte needs no lowering.
  for (size_t j = 0u; j < std::min(query.size(), kScored); ++j) {
    const u8 lower = Lower(query[j]);
    places_[lower] |= u64{1} << j;
    if (lower >= 'a' && lower <= 'z')
      places_[static_cast<u8>(lower - 'a' + 'A')] |= u64{1} << j;
  }
}

// The best placement over all the ways the query fits. For each query length so far: `run` holds
// the best score whose last character sits on the previous text byte, `best` anywhere before. The
// bit masks say which entries exist, so that most bytes of a text cost one table lookup.
std::optional<i32> FuzzyQuery::Score(std::string_view text) const noexcept {
  if (query_.empty())
    return 0;
  const size_t length = std::min(query_.size(), kScored);
  std::array<i32, kScored> run;  // NOLINT: entries are read only where the masks have a bit
  std::array<i32, kScored> best; // NOLINT
  u64 running = 0u;
  u64 reached = 0u;
  for (size_t i = 0u; i < text.size(); ++i) {
    // A position can be taken once the one before it has been.
    u64 open = places_[static_cast<u8>(text[i])] & ((reached << 1u) | 1u);
    if (open == 0u) {
      running = 0u;
      continue;
    }
    const i32 bonus = kMatch + (StartsWord(text, i) ? kWordStart : 0);
    const u64 ran = running;
    const u64 had = reached;
    running = open;
    reached |= open;
    // Downwards, so that the entries below still speak of the bytes before this one.
    while (open != 0u) {
      const size_t j = 63u - static_cast<size_t>(std::countl_zero(open));
      const u64 bit = u64{1} << j;
      open &= ~bit;
      i32 score = 0;
      if (j == 0u) {
        score = bonus + std::max(0, kEarly - static_cast<i32>(std::min<size_t>(i, kEarly)));
      } else {
        score = best[j - 1u] + bonus;
        if ((ran & (bit >> 1u)) != 0u)
          score = std::max(score, run[j - 1u] + bonus + kRun);
      }
      run[j] = score;
      best[j] = (had & bit) != 0u ? std::max(best[j], score) : score;
    }
  }
  if ((reached & (u64{1} << (length - 1u))) == 0u ||
      (query_.size() > kScored && !InOrder(query_, text)))
    return std::nullopt;
  return best[length - 1u];
}

} // namespace

std::optional<i32> FuzzyScore(std::string_view query, std::string_view text) noexcept {
  return FuzzyQuery(query).Score(text);
}

void RankByQuery(std::string_view query, std::span<const std::string_view> texts,
                 std::vector<u32> &order) {
  std::string typed(query);
  std::erase(typed, ' ');
  const FuzzyQuery fuzzy(typed);
  const u32 count = static_cast<u32>(texts.size());
  std::vector<i32> scores(count); // -1 for no match
  jobsystem::ParallelForRange(
      count, kTextsPerJob,
      [&](u32 begin, u32 end) {
        for (u32 i = begin; i < end; ++i)
          scores[i] = fuzzy.Score(texts[i]).value_or(-1);
      },
      jobsystem::Priority::High);
  std::vector<std::pair<u32, u32>> matches; // score and index
  matches.reserve(count);
  u32 highest = 0u;
  for (u32 i = 0u; i < count; ++i) {
    if (scores[i] < 0)
      continue;
    matches.emplace_back(static_cast<u32>(scores[i]), i);
    highest = std::max(highest, matches.back().first);
  }
  // Scores are small numbers, so counting them is a stable sort that stays fast on a long list.
  std::vector<u32> place(highest + 1u, 0u);
  for (const auto &[score, index] : matches)
    ++place[score];
  u32 next = 0u;
  for (size_t score = place.size(); score-- > 0u;)
    next += std::exchange(place[score], next);
  order.resize(matches.size());
  for (const auto &[score, index] : matches)
    order[place[score]++] = index;
}

} // namespace mosaic::editor
