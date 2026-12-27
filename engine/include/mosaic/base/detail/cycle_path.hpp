#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include <mosaic/base/defines.hpp>

namespace mosaic::detail {

/// Appends one cycle of a directed graph to message as "a -> b -> a", searching depth first from
/// each node of starts in order. next(u) is a range of successors and name(u) the text of a node.
template <typename Starts, typename Next, typename Name>
[[nodiscard]] std::string DescribeCycle(std::string message, std::size_t node_count,
                                        const Starts &starts, const Next &next, const Name &name) {
  std::vector<u8> color(node_count, 0); // 0 unvisited, 1 on the path, 2 done
  std::vector<std::size_t> path;
  const auto visit = [&](const auto &self, std::size_t u) -> bool {
    color[u] = 1;
    path.push_back(u);
    for (const std::size_t v : next(u)) {
      if (color[v] == 1) {
        for (auto it = std::ranges::find(path, v); it != path.end(); ++it) {
          message += name(*it);
          message += " -> ";
        }
        message += name(v);
        return true;
      }
      if (color[v] == 0 && self(self, v)) {
        return true;
      }
    }
    path.pop_back();
    color[u] = 2;
    return false;
  };
  for (const std::size_t start : starts) {
    if (color[start] == 0 && visit(visit, start)) {
      break;
    }
  }
  return message;
}

} // namespace mosaic::detail
