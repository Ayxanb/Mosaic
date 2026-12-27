#pragma once

#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>

namespace mosaic::editor {

/// How well `query` matches `text`: its characters must appear in order, in any case. Higher is
/// better; runs, starts of words and an early first match score more. Empty when it does not match,
/// 0 for an empty query. Compares ASCII letters without case and other bytes exactly. Allocates
/// nothing.
[[nodiscard]] std::optional<i32> FuzzyScore(std::string_view query, std::string_view text) noexcept;

/// Fills `order` with the indices of the texts that `query` matches, best FuzzyScore first and in
/// their own order among equals. Spaces in the query are skipped, so that words find the parts of a
/// path. An empty query keeps every text. Scores on the job system.
void RankByQuery(std::string_view query, std::span<const std::string_view> texts,
                 std::vector<u32> &order);

} // namespace mosaic::editor
