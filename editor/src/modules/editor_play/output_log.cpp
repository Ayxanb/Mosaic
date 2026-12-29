#include "modules/editor_play/output_log.hpp"

#include <charconv>
#include <system_error>
#include <utility>

namespace mosaic::editor {

namespace {

constexpr std::string_view kReplacement = "\xEF\xBF\xBD";

// Length of the UTF-8 sequence at the start of `text`; 0 when it is not one.
[[nodiscard]] size_t SequenceLength(std::string_view text) noexcept {
  const auto byte = [&](size_t i) { return static_cast<u8>(text[i]); };
  const u8 first = byte(0u);
  if (first < 0x80u) {
    return 1u;
  }
  const size_t length = first >= 0xC2u && first <= 0xDFu   ? 2u
                        : first >= 0xE0u && first <= 0xEFu ? 3u
                        : first >= 0xF0u && first <= 0xF4u ? 4u
                                                           : 0u;
  if (length == 0u || text.size() < length) {
    return 0u;
  }
  // Overlong forms, surrogates and values above U+10FFFF narrow the second byte.
  const u8 low = first == 0xE0u ? 0xA0u : first == 0xF0u ? 0x90u : 0x80u;
  const u8 high = first == 0xEDu ? 0x9Fu : first == 0xF4u ? 0x8Fu : 0xBFu;
  if (byte(1u) < low || byte(1u) > high) {
    return 0u;
  }
  for (size_t i = 2u; i < length; ++i) {
    if ((byte(i) & 0xC0u) != 0x80u) {
      return 0u;
    }
  }
  return length;
}

[[nodiscard]] std::string Valid(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  while (!text.empty()) {
    const size_t length = SequenceLength(text);
    out += length == 0u ? kReplacement : text.substr(0u, length);
    text.remove_prefix(length == 0u ? 1u : length);
  }
  return out;
}

// Compilers and build tools write "error:", "error C2065:" and "CMake Error"; a file name that
// merely contains the word must not count.
[[nodiscard]] bool Reports(std::string_view lower, std::string_view word) noexcept {
  for (size_t at = lower.find(word); at != std::string_view::npos; at = lower.find(word, at + 1u)) {
    size_t next = at + word.size();
    if (lower.substr(0u, at).ends_with("cmake ")) {
      return true;
    }
    if (next < lower.size() && lower[next] == ' ') {
      ++next;
      while (next < lower.size() && lower[next] >= 'a' && lower[next] <= 'z') {
        ++next;
      }
      const size_t digits = next;
      while (next < lower.size() && lower[next] >= '0' && lower[next] <= '9') {
        ++next;
      }
      if (next == digits) {
        continue;
      }
    }
    if (next < lower.size() && lower[next] == ':') {
      return true;
    }
  }
  return false;
}

[[nodiscard]] OutputKind KindOf(std::string_view text) {
  std::string lower(text);
  for (char &c : lower) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  if (Reports(lower, "error") || lower.starts_with("failed:")) {
    return OutputKind::Error;
  }
  return Reports(lower, "warning") ? OutputKind::Warning : OutputKind::Plain;
}

} // namespace

std::optional<SourcePlace> FindSourcePlace(std::string_view line) {
  const auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
  for (size_t at = line.find_first_of(":("); at != std::string_view::npos;
       at = line.find_first_of(":(", at + 1u)) {
    size_t end = at + 1u;
    while (end < line.size() && is_digit(line[end])) {
      ++end;
    }
    u32 number = 0u;
    const std::string_view digits = line.substr(at + 1u, end - at - 1u);
    if (std::from_chars(digits.data(), digits.data() + digits.size(), number).ec != std::errc{} ||
        number == 0u) {
      continue;
    }
    const char after = end < line.size() ? line[end] : ':';
    if (line[at] == ':' ? after != ':' && after != ',' && after != ' '
                        : after != ')' && after != ',') {
      continue;
    }
    std::string_view file = line.substr(0u, at);
    for (const std::string_view words : {" from ", " at "}) {
      if (const size_t found = file.rfind(words); found != std::string_view::npos) {
        file.remove_prefix(found + words.size());
      }
    }
    while (file.starts_with(' ') || file.starts_with('\t')) {
      file.remove_prefix(1u);
    }
    // A time or a version has numbers behind colons as well, but no extension.
    const size_t dot = file.rfind('.');
    if (dot == std::string_view::npos || dot + 1u >= file.size() || is_digit(file[dot + 1u]) ||
        file.substr(dot).find_first_of("/\\ ") != std::string_view::npos) {
      continue;
    }
    return SourcePlace{std::string(file), number};
  }
  return std::nullopt;
}

void OutputLog::Append(std::string_view bytes) {
  for (const char c : bytes) {
    const auto byte = static_cast<u8>(c);
    switch (escape_) {
    case Escape::Started:
      escape_ = c == '[' ? Escape::Sequence : c == ']' ? Escape::String : Escape::None;
      continue;
    case Escape::Sequence:
      if (byte >= 0x40u && byte <= 0x7Eu) {
        escape_ = Escape::None;
      }
      if (c != '\n') {
        continue;
      }
      escape_ = Escape::None;
      break;
    case Escape::String:
      if (c == '\x07' || c == '\n') {
        escape_ = Escape::None;
      } else if (c == '\x1b') {
        escape_ = Escape::StringEnd;
      }
      if (c != '\n') {
        continue;
      }
      break;
    case Escape::StringEnd:
      escape_ = Escape::None;
      continue;
    case Escape::None:
      break;
    }
    if (c == '\n') {
      returned_ = false;
      const OutputKind kind = KindOf(open_);
      Push(Valid(open_), kind);
      open_.clear();
    } else if (c == '\r') {
      returned_ = true;
    } else if (c == '\x1b') {
      escape_ = Escape::Started;
    } else if (byte >= 0x20u || c == '\t') {
      if (std::exchange(returned_, false)) {
        open_.clear();
      }
      open_ += c;
      if (open_.size() >= kMaxLineBytes) {
        Push(Valid(open_), KindOf(open_));
        open_.clear();
      }
    }
  }
}

void OutputLog::Finish() {
  if (!open_.empty()) {
    Push(Valid(open_), KindOf(open_));
    open_.clear();
  }
  escape_ = Escape::None;
  returned_ = false;
}

void OutputLog::Add(std::string_view text, OutputKind kind) {
  Finish();
  Push(Valid(text), kind);
}

void OutputLog::Clear() noexcept {
  lines_.clear();
  open_.clear();
  escape_ = Escape::None;
  returned_ = false;
  ++revision_;
}

std::string OutputLog::Text() const {
  std::string text;
  for (const OutputLine &line : lines_) {
    text += line.text;
    text += '\n';
  }
  return text;
}

void OutputLog::Push(std::string text, OutputKind kind) {
  lines_.push_back({std::move(text), kind});
  if (lines_.size() > kMaxLines) {
    lines_.pop_front();
  }
  ++revision_;
}

} // namespace mosaic::editor
