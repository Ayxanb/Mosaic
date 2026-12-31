#include "shader_tools/shader_build.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <optional>

#include <mosaic/gfx/shader_hot_reload.hpp>

namespace mosaic::editor {

namespace {

constexpr std::string_view kSpace = " \t\r\n";

struct Stage {
  std::string_view name;
  std::string_view entry;
  rhi::ShaderStage stage;
};

constexpr std::array<Stage, 3> kStages{{
    {"vertex", "vertexMain", rhi::ShaderStage::Vertex},
    {"fragment", "fragmentMain", rhi::ShaderStage::Fragment},
    {"compute", "computeMain", rhi::ShaderStage::Compute},
}};

[[nodiscard]] bool IsWord(char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

[[nodiscard]] std::string WithoutComments(std::string_view source) {
  std::string out(source);
  for (size_t i = 0u; i + 1u < out.size(); ++i) {
    if (out[i] != '/' || (out[i + 1u] != '/' && out[i + 1u] != '*')) {
      continue;
    }
    const bool line = out[i + 1u] == '/';
    size_t end = line ? out.find('\n', i) : out.find("*/", i + 2u);
    end = end == std::string::npos ? out.size() : end + (line ? 0u : 2u);
    for (; i < end; ++i) {
      if (out[i] != '\n') {
        out[i] = ' ';
      }
    }
    --i;
  }
  return out;
}

// The identifier that ends right before `end`, spaces aside.
[[nodiscard]] std::string_view WordBefore(std::string_view text, size_t end) noexcept {
  while (end > 0u && kSpace.contains(text[end - 1u])) {
    --end;
  }
  size_t begin = end;
  while (begin > 0u && IsWord(text[begin - 1u])) {
    --begin;
  }
  return text.substr(begin, end - begin);
}

[[nodiscard]] std::string_view Trimmed(std::string_view text) noexcept {
  const size_t first = text.find_first_not_of(kSpace);
  if (first == std::string_view::npos) {
    return {};
  }
  return text.substr(first, text.find_last_not_of(kSpace) - first + 1u);
}

// `name` beside the file in `directory`, with "." and ".." resolved.
[[nodiscard]] std::string Beside(std::string_view directory, std::string_view name) {
  std::string out(directory);
  while (!name.empty()) {
    const size_t slash = name.find('/');
    const std::string_view part = name.substr(0u, slash);
    name.remove_prefix(slash == std::string_view::npos ? name.size() : slash + 1u);
    if (part == "..") {
      out.resize(out.rfind('/') == std::string::npos ? 0u : out.rfind('/'));
    } else if (!part.empty() && part != ".") {
      out += out.empty() ? "" : "/";
      out += part;
    }
  }
  return out;
}

// The file names after #include, __include and import.
[[nodiscard]] std::vector<std::string> IncludedNames(std::string_view source) {
  const std::string text = WithoutComments(source);
  std::vector<std::string> names;
  for (std::string_view rest = text; !rest.empty();) {
    const size_t end = rest.find('\n');
    std::string_view line = Trimmed(rest.substr(0u, end));
    rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1u);
    const bool include = line.starts_with("#include") || line.starts_with("__include");
    if (!include && !line.starts_with("import ")) {
      continue;
    }
    const size_t name_start = line.find_first_of(" \t\"<");
    if (name_start == std::string_view::npos) {
      continue; // the name is not typed yet
    }
    line = Trimmed(line.substr(name_start));
    if (line.starts_with('"') || line.starts_with('<')) {
      const size_t close = line.find(line.front() == '"' ? '"' : '>', 1u);
      if (close != std::string_view::npos) {
        names.emplace_back(line.substr(1u, close - 1u));
      }
    } else {
      std::string name(Trimmed(line.substr(0u, line.find(';'))));
      std::ranges::replace(name, '.', '/');
      names.push_back(name + ".slang");
    }
  }
  return names;
}

[[nodiscard]] std::optional<u32> Number(std::string_view text) noexcept {
  u32 value = 0u;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc{} || end != text.data() + text.size()) {
    return std::nullopt;
  }
  return value;
}

// "file(line): error 30015: message"
[[nodiscard]] std::optional<CompileError> ShortError(std::string_view line) {
  size_t mark = line.find("): error");
  if (mark == std::string_view::npos) {
    mark = line.find("): fatal error");
  }
  if (mark == std::string_view::npos) {
    return std::nullopt;
  }
  const size_t open = line.rfind('(', mark);
  if (open == std::string_view::npos) {
    return std::nullopt;
  }
  const auto number = Number(line.substr(open + 1u, mark - open - 1u));
  const size_t colon = line.find(": ", line.find("error", mark) + 5u);
  if (!number || colon == std::string_view::npos) {
    return std::nullopt;
  }
  return CompileError{.file = std::string(line.substr(0u, open)),
                      .line = *number,
                      .message = std::string(line.substr(colon + 2u))};
}

// " --> file:line:column"
[[nodiscard]] bool ReadPlace(std::string_view line, CompileError &error) {
  line = Trimmed(line);
  if (!line.starts_with("-->")) {
    return false;
  }
  line = Trimmed(line.substr(3u));
  const size_t column = line.rfind(':');
  if (column == std::string_view::npos || column == 0u) {
    return false;
  }
  const size_t row = line.rfind(':', column - 1u);
  if (row == std::string_view::npos) {
    return false;
  }
  const auto number = Number(line.substr(row + 1u, column - row - 1u));
  if (!number) {
    return false;
  }
  error.file = std::string(line.substr(0u, row));
  error.line = *number;
  return true;
}

[[nodiscard]] std::string_view StageName(rhi::ShaderStage stage) noexcept {
  return std::ranges::find(kStages, stage, &Stage::stage)->name;
}

} // namespace

std::vector<ShaderEntry> ShaderEntries(std::string_view source) {
  const std::string text = WithoutComments(source);
  std::vector<ShaderEntry> entries;
  constexpr std::string_view kMark = "[shader(\"";
  for (size_t at = text.find(kMark); at != std::string::npos; at = text.find(kMark, at + 1u)) {
    const size_t name = at + kMark.size();
    const std::string_view stage_name =
        std::string_view(text).substr(name, text.find('"', name) - name);
    const auto stage = std::ranges::find(kStages, stage_name, &Stage::name);
    // Past this attribute and any that follow, such as [numthreads(8, 8, 1)].
    size_t end = text.find(']', name);
    while (end != std::string::npos) {
      const size_t next = text.find_first_not_of(kSpace, end + 1u);
      if (next == std::string::npos || text[next] != '[') {
        break;
      }
      end = text.find(']', next);
    }
    const size_t paren = end == std::string::npos ? end : text.find('(', end);
    if (stage != kStages.end() && paren != std::string::npos) {
      entries.push_back({.name = std::string(WordBefore(text, paren)), .stage = stage->stage});
    }
  }
  if (!entries.empty() || text.contains(kMark)) {
    return entries;
  }
  for (const Stage &stage : kStages) {
    const size_t at = text.find(std::string(stage.entry) + "(");
    if (at != std::string::npos && (at == 0u || !IsWord(text[at - 1u]))) {
      entries.push_back({.name = std::string(stage.entry), .stage = stage.stage});
    }
  }
  return entries;
}

std::vector<std::string> ShaderDependencies(const Assets &assets, std::string_view path) {
  std::vector<std::string> files{std::string(path)};
  for (size_t i = 0u; i < files.size(); ++i) {
    const Result<std::string> text = assets.ReadText(files[i]);
    if (!text) {
      continue;
    }
    const size_t slash = files[i].rfind('/');
    const std::string directory = files[i].substr(0u, slash == std::string::npos ? 0u : slash);
    for (const std::string &name : IncludedNames(*text)) {
      std::string found = Beside(directory, name);
      const Result<bool> exists = assets.Exists(found);
      if (exists && *exists && !std::ranges::contains(files, found)) {
        files.push_back(std::move(found));
      }
    }
  }
  files.erase(files.begin());
  std::ranges::sort(files);
  return files;
}

std::vector<CompileError> ParseCompileLog(std::string_view log) {
  // The hot reloader puts its own words before the compiler's first line.
  if (const size_t failed = log.find(") failed: ");
      log.starts_with("Compiling ") && failed != std::string_view::npos) {
    log.remove_prefix(failed + 10u);
  }
  std::vector<CompileError> errors;
  std::string_view first;
  bool rich = false; // inside an "error[...]" block, which tells its place and detail below
  for (std::string_view rest = log; !rest.empty();) {
    const size_t end = rest.find('\n');
    std::string_view line = rest.substr(0u, end);
    rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1u);
    if (line.ends_with('\r')) {
      line.remove_suffix(1u);
    }
    if (first.empty()) {
      first = Trimmed(line);
    }
    if (auto error = ShortError(line)) {
      errors.push_back(std::move(*error));
      rich = false;
    } else if (const size_t title = line.find("]: ");
               line.starts_with("error[") && title != std::string_view::npos) {
      errors.push_back({.message = std::string(line.substr(title + 3u))});
      rich = true;
    } else if (rich && !ReadPlace(line, errors.back())) {
      // "    |    ^^^^ undefined identifier 'x'."
      const size_t caret = line.find('^');
      const size_t after = line.find_first_not_of('^', caret);
      if (caret != std::string_view::npos && after != std::string_view::npos) {
        errors.back().message = std::string(Trimmed(line.substr(after)));
        rich = false;
      }
    }
  }
  if (errors.empty() && !first.empty()) {
    errors.push_back({.message = std::string(first)});
  }
  return errors;
}

std::string CompiledPath(const CompileRequest &request) {
  return request.output_dir + "/" + request.name + "." +
         std::string(StageName(request.entry.stage)) + ".spv";
}

VoidResult CompileShader(const CompileRequest &request) {
  const size_t slash = request.source.find_last_of("/\\");
  if (slash == std::string::npos) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "shader path without a directory: " + request.source});
  }
  const std::string file = request.source.substr(slash + 1u);
  // A reloader of its own, so that the calling thread is the only one to use it.
  gfx::ShaderHotReloader reloader;
  MOSAIC_TRY(reloader.WatchSources({.source_dir = request.source.substr(0u, slash),
                                    .output_dir = request.output_dir,
                                    .cook = request.cook,
                                    .include_dirs = request.include_dirs,
                                    .rules = {{.source = file,
                                               .name = request.name,
                                               .stage = request.entry.stage,
                                               .entry = request.entry.name}}}));
  return reloader.Recompile(file);
}

} // namespace mosaic::editor
