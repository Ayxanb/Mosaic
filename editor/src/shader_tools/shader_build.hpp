#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>
#include <mosaic/rhi/rhi_device.hpp>

namespace mosaic::editor {

struct ShaderEntry {
  std::string name{};
  rhi::ShaderStage stage = rhi::ShaderStage::Vertex;
};

/// The vertex, fragment and compute entry points of a Slang source: the functions marked
/// [shader("...")], or without any mark vertexMain, fragmentMain and computeMain. A source without
/// entry points is an include file.
[[nodiscard]] std::vector<ShaderEntry> ShaderEntries(std::string_view source);

/// The file names after #include, __include and import, as written; `import a.b` gives
/// "a/b.slang".
[[nodiscard]] std::vector<std::string> IncludedNames(std::string_view source);

/// The project files that the shader `path` includes or imports, directly or not, sorted. Names are
/// resolved beside the including file; what is not found there is the compiler's or the engine's.
[[nodiscard]] std::vector<std::string> ShaderDependencies(const Assets &assets,
                                                          std::string_view path);

struct CompileError {
  std::string file{}; ///< As the compiler names it; empty when the log gives no place.
  u32 line = 0u;
  std::string message{};
};

/// The errors in the output of mosaic-cook and slangc, in either of the compiler's two layouts. A
/// log without a place gives one error with its first line.
[[nodiscard]] std::vector<CompileError> ParseCompileLog(std::string_view log);

struct CompileRequest {
  std::string cook{}; ///< mosaic-cook executable.
  std::vector<std::string> include_dirs{};
  std::string source{};     ///< UTF-8 path of the .slang file.
  std::string output_dir{}; ///< Must exist.
  std::string name{};       ///< The result is <output_dir>/<name>.<stage>.spv and its .json.
  ShaderEntry entry{};
};

/// The file that CompileShader writes.
[[nodiscard]] std::string CompiledPath(const CompileRequest &request);

/// Runs mosaic-cook as the engine's hot reloader does, on the calling thread; it takes a few
/// hundred milliseconds. The error message holds the compiler's output.
[[nodiscard]] VoidResult CompileShader(const CompileRequest &request);

} // namespace mosaic::editor
