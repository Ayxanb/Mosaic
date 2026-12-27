#include "cook_args.hpp"

#include <array>
#include <algorithm>

namespace mosaic::cook {

namespace {

[[nodiscard]] std::unexpected<Error> Invalid(std::string message) {
  return std::unexpected(Error{ErrorCategory::InvalidArgument, std::move(message)});
}

/* Consumes the value that follows the flag at args[i]. */
[[nodiscard]] Result<std::string_view> FlagValue(std::span<const std::string_view> args,
                                                 std::size_t &i) {
  if (i + 1u >= args.size() || args[i + 1u].empty()) {
    return Invalid("missing value for " + std::string(args[i]));
  }
  return args[++i];
}

[[nodiscard]] VoidResult CheckStage(std::string_view stage) {
  constexpr std::array<std::string_view, 5> kStages = {"vertex", "fragment", "compute", "hull",
                                                       "domain"};
  if (std::ranges::find(kStages, stage) == kStages.end()) {
    return Invalid("invalid --stage '" + std::string(stage) +
                   "' (expected vertex, fragment, compute, hull, or domain)");
  }
  return {};
}

/* Handles the flags cook-shader and reflect-slang share; false when args[i] is none of them. */
template <typename Options>
[[nodiscard]] Result<bool> ParseShaderFlag(std::span<const std::string_view> args, std::size_t &i,
                                           Options &opts) {
  const std::string_view flag = args[i];
  if (flag != "--slangc" && flag != "--entry" && flag != "--stage" && flag != "--target" &&
      flag != "--include") {
    return false;
  }
  auto value = FlagValue(args, i);
  if (!value) {
    return std::unexpected(std::move(value).error());
  }
  if (flag == "--slangc") {
    opts.slangc = *value;
  } else if (flag == "--entry") {
    opts.entry = *value;
  } else if (flag == "--stage") {
    MOSAIC_TRY(CheckStage(*value));
    opts.stage = *value;
  } else if (flag == "--target") {
    opts.target = *value;
  } else {
    opts.include_dirs.emplace_back(*value);
  }
  return true;
}

} /* namespace */

Result<ReflectSlangOptions> ParseReflectSlangArgs(std::span<const std::string_view> args) {
  if (args.size() < 2u) {
    return Invalid("reflect-slang requires <input.slang> <output.json>");
  }
  ReflectSlangOptions opts;
  opts.input_slang = args[0];
  opts.output_json = args[1];
  for (std::size_t i = 2u; i < args.size(); ++i) {
    auto shared = ParseShaderFlag(args, i, opts);
    if (!shared) {
      return std::unexpected(std::move(shared).error());
    }
    if (!*shared) {
      return Invalid("unknown flag for reflect-slang: " + std::string(args[i]));
    }
  }
  return opts;
}

Result<CookShaderOptions> ParseCookShaderArgs(std::span<const std::string_view> args) {
  if (args.size() < 2u) {
    return Invalid("cook-shader requires <input.slang> <output>");
  }
  CookShaderOptions opts;
  opts.input_slang = args[0];
  opts.output_path = args[1];
  for (std::size_t i = 2u; i < args.size(); ++i) {
    auto shared = ParseShaderFlag(args, i, opts);
    if (!shared) {
      return std::unexpected(std::move(shared).error());
    }
    if (*shared) {
      continue;
    }
    const std::string_view flag = args[i];
    if (flag == "--debug") {
      opts.debug = true;
    } else if (flag == "--release") {
      opts.debug = false;
    } else if (flag == "--reflect" || flag == "--slang-reflect" || flag == "--depfile") {
      auto value = FlagValue(args, i);
      if (!value) {
        return std::unexpected(std::move(value).error());
      }
      (flag == "--reflect"   ? opts.reflect_json
       : flag == "--depfile" ? opts.depfile
                             : opts.slang_reflect_json) = *value;
    } else {
      return Invalid("unknown flag for cook-shader: " + std::string(flag));
    }
  }
  if (opts.target != "spirv" && opts.target != "dxil" && opts.target != "metal" &&
      opts.target != "hlsl") {
    return Invalid("invalid --target '" + opts.target + "' (expected spirv, dxil, metal, or hlsl)");
  }
  if (!opts.reflect_json.empty() && opts.target != "spirv") {
    return Invalid("--reflect reads SPIR-V; use --slang-reflect for other targets");
  }
  return opts;
}

Result<CookTextureOptions> ParseCookTextureArgs(std::span<const std::string_view> args) {
  if (args.size() < 2u) {
    return Invalid("cook-texture requires <input.png|jpg> <output.ktx2>");
  }
  CookTextureOptions opts;
  opts.input_image = args[0];
  opts.output_path = args[1];
  int bc = 7;
  bool srgb = false;
  bool linear = false;
  for (std::size_t i = 2u; i < args.size(); ++i) {
    const std::string_view flag = args[i];
    if (flag == "--bc7") {
      bc = 7;
    } else if (flag == "--bc4") {
      bc = 4;
    } else if (flag == "--bc5") {
      bc = 5;
    } else if (flag == "--mipmaps") {
      opts.mipmaps = true;
    } else if (flag == "--srgb") {
      srgb = true;
    } else if (flag == "--linear") {
      linear = true;
    } else {
      return Invalid("unknown flag for cook-texture: " + std::string(flag));
    }
  }
  if (srgb && linear) {
    return Invalid("--srgb and --linear are mutually exclusive");
  }
  if (srgb && bc != 7) {
    return Invalid("BC4 and BC5 have no sRGB variant");
  }
  if (bc == 4) {
    opts.format = Ktx2Format::Bc4Unorm;
  } else if (bc == 5) {
    opts.format = Ktx2Format::Bc5Unorm;
  } else {
    opts.format = linear ? Ktx2Format::Bc7Unorm : Ktx2Format::Bc7Srgb;
  }
  return opts;
}

} /* namespace mosaic::cook */
