#include "depfile.hpp"

#include <algorithm>
#include <filesystem>

#include <mosaic/base/defines.hpp>

namespace mosaic::cook {

namespace {

void AppendEscaped(std::string &out, std::string_view path) {
  for (const char c : std::filesystem::path(path).generic_string()) {
    if (c == ' ' || c == '#') {
      out.push_back('\\');
    } else if (c == '$') {
      out.push_back('$');
    }
    out.push_back(c);
  }
}

[[nodiscard]] bool IsBlank(char c) noexcept { return c == ' ' || c == '\t' || c == '\r'; }

} /* namespace */

Result<std::vector<std::string>> ParseDepfile(std::string_view text) {
  std::vector<std::string> deps;
  std::string token;
  bool after_colon = false;

  const auto end_token = [&] {
    if (after_colon && !token.empty() && std::ranges::find(deps, token) == deps.end()) {
      deps.push_back(token);
    }
    token.clear();
  };

  for (std::size_t i = 0u; i < text.size(); ++i) {
    const char c = text[i];
    const char next = (i + 1u < text.size()) ? text[i + 1u] : '\n';
    if (c == '\\' && (next == '\n' || next == '\r')) {
      /* Line continuation: the rule carries on. */
      end_token();
      i += (next == '\r' && i + 2u < text.size() && text[i + 2u] == '\n') ? 2u : 1u;
    } else if (c == '\\' && (next == ' ' || next == '#' || next == ':' || next == '\\')) {
      token.push_back(next);
      ++i;
    } else if (c == '$' && next == '$') {
      token.push_back('$');
      ++i;
    } else if (c == ':' && !after_colon && (IsBlank(next) || next == '\n')) {
      token.clear();
      after_colon = true;
    } else if (c == '\n') {
      end_token();
      after_colon = false;
    } else if (IsBlank(c)) {
      end_token();
    } else {
      token.push_back(c);
    }
  }
  end_token();

  if (deps.empty()) {
    return std::unexpected(Error{ErrorCategory::ParseFailure, "Depfile lists no prerequisites"});
  }
  return deps;
}

std::string FormatDepfile(std::string_view target, const std::vector<std::string> &deps) {
  std::string out;
  AppendEscaped(out, target);
  out.push_back(':');
  for (const std::string &dep : deps) {
    out.push_back(' ');
    AppendEscaped(out, dep);
  }
  out.push_back('\n');
  return out;
}

} /* namespace mosaic::cook */
