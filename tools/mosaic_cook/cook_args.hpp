#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/base/error.hpp>

#include "ktx2_writer.hpp"

namespace mosaic::cook {

struct ReflectSlangOptions {
  std::filesystem::path input_slang;
  std::filesystem::path output_json;
  std::string slangc;
  std::string entry;
  std::string stage;
  std::string target = "spirv";
  std::vector<std::filesystem::path> include_dirs;
};

struct CookShaderOptions {
  std::filesystem::path input_slang;
  std::filesystem::path output_path;
  std::string slangc;
  std::string entry;
  std::string stage;
  std::string target = "spirv";
  std::vector<std::filesystem::path> include_dirs;
  /* SPIR-V binding and block-size sidecar; spirv target only. */
  std::filesystem::path reflect_json;
  /* slangc -reflection-json output; any target. */
  std::filesystem::path slang_reflect_json;
  std::filesystem::path depfile;
  /* Unoptimized with debug info instead of optimized and stripped. */
  bool debug = false;
};

struct CookTextureOptions {
  std::filesystem::path input_image;
  std::filesystem::path output_path;
  Ktx2Format format = Ktx2Format::Bc7Srgb;
  bool mipmaps = false;
};

/* Each parser takes the arguments that follow the subcommand name. */
[[nodiscard]] Result<ReflectSlangOptions>
ParseReflectSlangArgs(std::span<const std::string_view> args);
[[nodiscard]] Result<CookShaderOptions> ParseCookShaderArgs(std::span<const std::string_view> args);
[[nodiscard]] Result<CookTextureOptions>
ParseCookTextureArgs(std::span<const std::string_view> args);

} /* namespace mosaic::cook */
