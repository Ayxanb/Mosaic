#include <mosaic/assets/pack_manifest.hpp>
#include <mosaic/base/detail/cycle_path.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <iterator>
#include <limits>
#include <queue>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include <mosaic_internal/bounded_json.hpp>
#include "virtual_path_internal.hpp"

namespace mosaic {

namespace {

[[nodiscard]] std::string_view Trim(std::string_view sv) noexcept {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
    sv.remove_suffix(1);
  }
  return sv;
}

[[nodiscard]] Result<SemVerRange> ParseSemVerRangeString(std::string_view raw) {
  const std::string_view text = Trim(raw);
  if (text.empty()) {
    return std::unexpected(Error{ErrorCategory::ParseFailure, "SemVerRange string is empty"});
  }

  /* Format: "[min, max_exclusive)" */
  if (text.front() == '[' && text.back() == ')') {
    const std::string_view inner = text.substr(1, text.size() - 2);
    const std::size_t comma = inner.find(',');
    if (comma == std::string_view::npos) {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure,
                "Invalid bracket SemVerRange (missing ','): '" + std::string(text) + "'"});
    }
    const auto min_v = ParseSemVer(Trim(inner.substr(0, comma)));
    if (!min_v)
      return std::unexpected(min_v.error());
    const auto max_v = ParseSemVer(Trim(inner.substr(comma + 1)));
    if (!max_v)
      return std::unexpected(max_v.error());
    if (*min_v >= *max_v) {
      return std::unexpected(Error{ErrorCategory::ParseFailure,
                                   "SemVerRange min must be strictly less than max_exclusive: '" +
                                       std::string(text) + "'"});
    }
    return SemVerRange{*min_v, *max_v};
  }

  /* Caret format: "^MAJOR.MINOR.PATCH" */
  if (text.front() == '^') {
    const auto base = ParseSemVer(Trim(text.substr(1)));
    if (!base)
      return std::unexpected(base.error());

    SemVer upper{65535, 65535, 65535};
    if (base->major > 0) {
      if (base->major < std::numeric_limits<u16>::max()) {
        upper = SemVer{static_cast<u16>(base->major + 1), 0, 0};
      }
    } else if (base->minor > 0) {
      if (base->minor < std::numeric_limits<u16>::max()) {
        upper = SemVer{0, static_cast<u16>(base->minor + 1), 0};
      }
    } else {
      if (base->patch < std::numeric_limits<u16>::max()) {
        upper = SemVer{0, 0, static_cast<u16>(base->patch + 1)};
      }
    }
    return SemVerRange{*base, upper};
  }

  /* Comparator format: ">=X.Y.Z" or ">=X.Y.Z <A.B.C" */
  if (text.starts_with(">=")) {
    SemVerRange range{};
    std::size_t pos = 0;
    while (pos < text.size()) {
      while (pos < text.size() && std::isspace(static_cast<unsigned char>(text[pos]))) {
        ++pos;
      }
      if (pos >= text.size())
        break;
      std::size_t next = pos;
      while (next < text.size() && !std::isspace(static_cast<unsigned char>(text[next]))) {
        ++next;
      }
      const std::string_view token = text.substr(pos, next - pos);
      if (token.starts_with(">=")) {
        const auto v = ParseSemVer(token.substr(2));
        if (!v)
          return std::unexpected(v.error());
        range.min = *v;
      } else if (token.starts_with("<") && !token.starts_with("<=")) {
        const auto v = ParseSemVer(token.substr(1));
        if (!v)
          return std::unexpected(v.error());
        range.max_exclusive = *v;
      } else {
        return std::unexpected(
            Error{ErrorCategory::ParseFailure,
                  "Unsupported SemVerRange comparator: '" + std::string(token) + "'"});
      }
      pos = next;
    }
    if (range.min >= range.max_exclusive) {
      return std::unexpected(Error{ErrorCategory::ParseFailure,
                                   "SemVerRange min must be strictly less than max_exclusive: '" +
                                       std::string(text) + "'"});
    }
    return range;
  }

  /* Exact SemVer string: "X.Y.Z" -> [X.Y.Z, X.Y.(Z+1)) */
  const auto exact = ParseSemVer(text);
  if (!exact)
    return std::unexpected(exact.error());
  SemVer upper = *exact;
  if (upper.patch < std::numeric_limits<u16>::max()) {
    ++upper.patch;
  } else if (upper.minor < std::numeric_limits<u16>::max()) {
    upper.patch = 0;
    ++upper.minor;
  } else if (upper.major < std::numeric_limits<u16>::max()) {
    upper.patch = 0;
    upper.minor = 0;
    ++upper.major;
  } else {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure,
              "Exact SemVer cannot form half-open upper bound: '" + std::string(text) + "'"});
  }
  return SemVerRange{*exact, upper};
}

[[nodiscard]] Result<SemVerRange> ParseSemVerRangeJson(const nlohmann::json &j,
                                                       std::string_view field_name) {
  if (j.is_string()) {
    return ParseSemVerRangeString(j.get_ref<const std::string &>());
  }
  if (j.is_object()) {
    SemVerRange range{};
    if (j.contains("min")) {
      if (!j["min"].is_string()) {
        return std::unexpected(
            Error{ErrorCategory::ParseFailure, std::string(field_name) + ".min must be a string"});
      }
      const auto v = ParseSemVer(j["min"].get_ref<const std::string &>());
      if (!v)
        return std::unexpected(v.error());
      range.min = *v;
    }
    if (j.contains("max_exclusive")) {
      if (!j["max_exclusive"].is_string()) {
        return std::unexpected(Error{ErrorCategory::ParseFailure,
                                     std::string(field_name) + ".max_exclusive must be a string"});
      }
      const auto v = ParseSemVer(j["max_exclusive"].get_ref<const std::string &>());
      if (!v)
        return std::unexpected(v.error());
      range.max_exclusive = *v;
    }
    if (range.min >= range.max_exclusive) {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure,
                std::string(field_name) + " min must be strictly less than max_exclusive"});
    }
    return range;
  }
  return std::unexpected(
      Error{ErrorCategory::ParseFailure,
            std::string(field_name) + " must be a SemVerRange string or object"});
}

[[nodiscard]] Result<std::string> NormalizeMountPrefix(std::string_view prefix) {
  mosaic::detail::VirtualPathOptions opts{};
  opts.allow_empty = true;
  opts.allow_trailing_slash = true;
  opts.single_trailing_slash_only = false;
  opts.error_category = ErrorCategory::ParseFailure;
  opts.label = "mount_prefix";
  return mosaic::detail::NormalizeVirtualPath(prefix, opts);
}

struct ReadyPackComparator {
  std::span<const PackManifest> packs;

  bool operator()(std::size_t lhs, std::size_t rhs) const noexcept {
    if (packs[lhs].load_order != packs[rhs].load_order) {
      return packs[lhs].load_order > packs[rhs].load_order;
    }
    return packs[lhs].id > packs[rhs].id;
  }
};

/* Names a cycle among the packs Kahn's algorithm could not order, the same one on every run. */
std::string FindPackCyclePath(std::span<const PackManifest> packs,
                              const std::vector<std::vector<std::size_t>> &active_deps,
                              const std::vector<std::size_t> &in_degree) {
  const auto by_id = [&](std::size_t a, std::size_t b) { return packs[a].id < packs[b].id; };
  const auto stuck = [&](std::size_t i) { return in_degree[i] > 0; };
  const auto sorted_stuck = [&](auto &&nodes) {
    std::vector<std::size_t> out;
    std::ranges::copy_if(nodes, std::back_inserter(out), stuck);
    std::ranges::sort(out, by_id);
    return out;
  };
  return mosaic::detail::DescribeCycle(
      "Pack cycle detected: ", packs.size(),
      sorted_stuck(std::views::iota(std::size_t{0}, packs.size())),
      [&](std::size_t u) { return sorted_stuck(active_deps[u]); },
      [&](std::size_t u) -> const auto & { return packs[u].id; });
}

} /* namespace */

Result<PackManifest> ParsePackManifest(std::string_view json_text) {
  const nlohmann::json doc = mosaic::detail::ParseBoundedJson(json_text);
  if (doc.is_discarded()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "Failed to parse pack.json: invalid JSON syntax"});
  }
  if (!doc.is_object()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "pack.json root must be a JSON object"});
  }

  PackManifest manifest{};

  /* Required: id */
  if (!doc.contains("id") || !doc["id"].is_string()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "pack.json requires string field 'id'"});
  }
  manifest.id = doc["id"].get<std::string>();
  if (manifest.id.empty()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "pack.json field 'id' must not be empty"});
  }

  /* Required: version */
  if (!doc.contains("version") || !doc["version"].is_string()) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, "pack.json requires string field 'version'"});
  }
  {
    const auto v = ParseSemVer(doc["version"].get_ref<const std::string &>());
    if (!v)
      return std::unexpected(v.error());
    manifest.version = *v;
  }

  /* Optional: host_api */
  if (doc.contains("host_api")) {
    const auto range = ParseSemVerRangeJson(doc["host_api"], "host_api");
    if (!range)
      return std::unexpected(range.error());
    manifest.host_api = *range;
  }

  /* Optional: load_order */
  if (doc.contains("load_order")) {
    const auto &lo = doc["load_order"];
    if (!lo.is_number_integer() ||
        (lo.is_number_unsigned() && lo.get<u64>() > static_cast<u64>(I32_MAX))) {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "pack.json field 'load_order' must be an integer"});
    }
    const i64 val = lo.get<i64>();
    if (val < static_cast<i64>(I32_MIN) || val > static_cast<i64>(I32_MAX)) {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "pack.json field 'load_order' is out of i32 range"});
    }
    manifest.load_order = static_cast<i32>(val);
  }

  /* Optional: mount_prefix */
  if (doc.contains("mount_prefix")) {
    if (!doc["mount_prefix"].is_string()) {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "pack.json field 'mount_prefix' must be a string"});
    }
    auto normalized_prefix =
        NormalizeMountPrefix(doc["mount_prefix"].get_ref<const std::string &>());
    if (!normalized_prefix)
      return std::unexpected(std::move(normalized_prefix.error()));
    manifest.mount_prefix = std::move(*normalized_prefix);
  }

  /* Optional: deps */
  if (doc.contains("deps")) {
    const auto &deps_json = doc["deps"];
    if (!deps_json.is_array()) {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "pack.json field 'deps' must be an array"});
    }
    manifest.deps.reserve(deps_json.size());
    for (const auto &item : deps_json) {
      ModuleDep dep{};
      if (item.is_string()) {
        dep.id = item.get<std::string>();
        if (dep.id.empty()) {
          return std::unexpected(
              Error{ErrorCategory::ParseFailure, "pack.json dep id must not be empty"});
        }
      } else if (item.is_object()) {
        if (!item.contains("id") || !item["id"].is_string()) {
          return std::unexpected(
              Error{ErrorCategory::ParseFailure, "pack.json dep entry requires string field 'id'"});
        }
        dep.id = item["id"].get<std::string>();
        if (dep.id.empty()) {
          return std::unexpected(
              Error{ErrorCategory::ParseFailure, "pack.json dep id must not be empty"});
        }
        if (item.contains("version")) {
          const auto range = ParseSemVerRangeJson(item["version"], "deps[].version");
          if (!range)
            return std::unexpected(range.error());
          dep.version = *range;
        }
        if (item.contains("optional")) {
          if (!item["optional"].is_boolean()) {
            return std::unexpected(Error{ErrorCategory::ParseFailure,
                                         "pack.json dep field 'optional' must be a boolean"});
          }
          dep.optional = item["optional"].get<bool>();
        }
      } else {
        return std::unexpected(
            Error{ErrorCategory::ParseFailure, "pack.json dep entry must be a string or object"});
      }
      manifest.deps.push_back(std::move(dep));
    }
  }

  /* Optional: conflicts */
  if (doc.contains("conflicts")) {
    const auto &conflicts_json = doc["conflicts"];
    if (!conflicts_json.is_array()) {
      return std::unexpected(
          Error{ErrorCategory::ParseFailure, "pack.json field 'conflicts' must be an array"});
    }
    manifest.conflicts.reserve(conflicts_json.size());
    for (const auto &item : conflicts_json) {
      if (!item.is_string() || item.get_ref<const std::string &>().empty()) {
        return std::unexpected(Error{ErrorCategory::ParseFailure,
                                     "pack.json 'conflicts' entries must be non-empty strings"});
      }
      manifest.conflicts.push_back(item.get<std::string>());
    }
  }

  return manifest;
}

Result<std::vector<const PackManifest *>> ResolvePackOrder(std::span<const PackManifest> packs,
                                                           SemVer host_api) {
  if (packs.empty()) {
    return std::vector<const PackManifest *>{};
  }

  /* 1. Validate pack IDs: reject empty or duplicate IDs. */
  std::unordered_map<std::string_view, std::size_t> id_to_index;
  id_to_index.reserve(packs.size());

  for (std::size_t i = 0; i < packs.size(); ++i) {
    const std::string_view id = packs[i].id;
    if (id.empty()) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "Pack list contains an entry with an empty id"});
    }
    auto [it, inserted] = id_to_index.emplace(id, i);
    if (!inserted) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "Duplicate pack id: '" + std::string(id) + "'"});
    }
  }

  /* 2. Validate host_api range for every pack. */
  for (std::size_t u = 0; u < packs.size(); ++u) {
    if (!packs[u].host_api.Contains(host_api)) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "Pack '" + packs[u].id + "' requires host API in range " +
                                       ToString(packs[u].host_api) + ", but host API is " +
                                       ToString(host_api)});
    }
  }

  /* 3. Validate dependencies (missing required deps + version ranges) and build
   * DAG edges. */
  std::vector<std::vector<std::size_t>> dependents(packs.size());
  std::vector<std::vector<std::size_t>> active_deps(packs.size());
  std::vector<std::size_t> in_degree(packs.size(), 0);

  for (std::size_t u = 0; u < packs.size(); ++u) {
    for (const ModuleDep &dep : packs[u].deps) {
      if (dep.id.empty()) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  "Pack '" + packs[u].id + "' declares a dependency with an empty id"});
      }
      const auto it = id_to_index.find(dep.id);
      if (it == id_to_index.end()) {
        if (dep.optional) {
          continue;
        }
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  "Pack '" + packs[u].id + "' requires missing dependency '" + dep.id + "'"});
      }

      const std::size_t v = it->second;
      if (!dep.version.Contains(packs[v].version)) {
        const std::string kind = dep.optional ? "optional dependency" : "dependency";
        return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                     "Pack '" + packs[u].id + "' " + kind + " '" + dep.id +
                                         "' requires version in range " + ToString(dep.version) +
                                         ", but found " + ToString(packs[v].version)});
      }

      /* Edge v -> u means pack v must load before pack u. Deduplicate parallel
       * edges. */
      auto &u_deps = active_deps[u];
      if (std::find(u_deps.begin(), u_deps.end(), v) == u_deps.end()) {
        u_deps.push_back(v);
        dependents[v].push_back(u);
        ++in_degree[u];
      }
    }
  }

  /* 4. Validate zero conflicts (symmetric: if A lists B and both A and B are
   * present, fail). */
  for (std::size_t u = 0; u < packs.size(); ++u) {
    for (const std::string &conflict_id : packs[u].conflicts) {
      const auto it = id_to_index.find(conflict_id);
      if (it != id_to_index.end()) {
        return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                     "Pack conflict detected: '" + packs[u].id +
                                         "' conflicts with '" + packs[it->second].id + "'"});
      }
    }
  }

  /* 5. Kahn topological sort with deterministic min-heap tie-breaking by
   * (load_order, id). */
  std::priority_queue<std::size_t, std::vector<std::size_t>, ReadyPackComparator> ready{
      ReadyPackComparator{packs}};

  for (std::size_t u = 0; u < packs.size(); ++u) {
    if (in_degree[u] == 0) {
      ready.push(u);
    }
  }

  std::vector<const PackManifest *> order;
  order.reserve(packs.size());

  while (!ready.empty()) {
    const std::size_t u = ready.top();
    ready.pop();
    order.push_back(&packs[u]);

    for (std::size_t dependent : dependents[u]) {
      --in_degree[dependent];
      if (in_degree[dependent] == 0) {
        ready.push(dependent);
      }
    }
  }

  /* 6. Detect cycles and report exact named cycle path. */
  if (order.size() < packs.size()) {
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, FindPackCyclePath(packs, active_deps, in_degree)});
  }

  return order;
}

} /* namespace mosaic */
