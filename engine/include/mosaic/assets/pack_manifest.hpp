#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/modules/module.hpp>
#include <mosaic/modules/semver.hpp>

namespace mosaic {

/// Parsed pack.json; other keys are ignored. Higher load_order overrides lower when mounted.
struct PackManifest {
  std::string id;
  SemVer version;
  SemVerRange host_api;
  i32 load_order = 0;
  std::string mount_prefix;
  std::vector<ModuleDep> deps;
  std::vector<std::string> conflicts;
};

/// Parses and validates a pack.json document; errors are ParseFailure or InvalidArgument.
[[nodiscard]] MOSAIC_ASSETS_API Result<PackManifest> ParsePackManifest(std::string_view json_text);

/// Validates host API compatibility, missing dependencies, version ranges, symmetric conflicts, and
/// cycles (reporting the exact named cycle path) and returns a deterministic load order. Returned
/// pointers reference elements of `packs`; `packs` must outlive the returned vector.
[[nodiscard]] MOSAIC_ASSETS_API Result<std::vector<const PackManifest *>>
/// Checks host API ranges, missing dependencies, dependency versions, conflicts and cycles (the
/// error names the cycle) and returns a load order: dependencies first, ties broken by (load_order,
/// id). The pointers refer into `packs`, which must outlive the result.
ResolvePackOrder(std::span<const PackManifest> packs, SemVer host_api);

} // namespace mosaic
