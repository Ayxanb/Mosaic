#pragma once

#include <span>

#include <imgui.h>

namespace mosaic::editor {

/// ImGui::InputTextWithHint with a magnifier in front of the text. `text` is a zero-terminated
/// buffer.
bool SearchField(const char *label, const char *hint, std::span<char> text,
                 ImGuiInputTextFlags flags = 0);

} // namespace mosaic::editor
