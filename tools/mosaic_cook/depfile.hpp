#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/error.hpp>

namespace mosaic::cook {

/* Returns the prerequisites of every rule in a Make-style depfile as written by slangc, with
 * escapes removed and duplicates dropped. Fails when the text names no prerequisite. */
[[nodiscard]] Result<std::vector<std::string>> ParseDepfile(std::string_view text);

/* Formats one rule "target: deps..." with the escaping Ninja and CMake expect. Separators are
 * written as '/' wherever the platform accepts both. */
[[nodiscard]] std::string FormatDepfile(std::string_view target,
                                        const std::vector<std::string> &deps);

} /* namespace mosaic::cook */
