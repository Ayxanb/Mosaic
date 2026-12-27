#pragma once

#include <deque>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>

namespace mosaic::editor {

enum class OutputKind : u8 { Plain, Command, Warning, Error };

struct OutputLine {
  std::string text{}; ///< Valid UTF-8 without control characters but tabs.
  OutputKind kind = OutputKind::Plain;
};

/// The lines that programs wrote, from bytes that arrive in any pieces: ANSI escape sequences are
/// removed, bytes that are not UTF-8 become U+FFFD and a lone carriage return starts the line over.
/// A line is listed once its end has arrived. Only the newest kMaxLines are kept.
class OutputLog {
public:
  static constexpr size_t kMaxLines = 10000u;
  /// A longer line is broken, so that one without an end cannot grow without bound.
  static constexpr size_t kMaxLineBytes = 4096u;

  void Append(std::string_view bytes);
  /// Ends the line that is still open, if any.
  void Finish();
  /// Adds a line of the editor's own, after what is open.
  void Add(std::string_view text, OutputKind kind);
  void Clear() noexcept;

  [[nodiscard]] const std::deque<OutputLine> &Lines() const noexcept { return lines_; }
  /// Changes whenever the lines do.
  [[nodiscard]] u64 Revision() const noexcept { return revision_; }
  /// All lines, each ended by a newline.
  [[nodiscard]] std::string Text() const;

private:
  enum class Escape : u8 { None, Started, Sequence, String, StringEnd };

  void Push(std::string text, OutputKind kind);

  std::deque<OutputLine> lines_{};
  std::string open_{};
  Escape escape_ = Escape::None;
  bool returned_ = false; ///< A carriage return that no newline has followed yet.
  u64 revision_ = 0u;
};

} // namespace mosaic::editor
