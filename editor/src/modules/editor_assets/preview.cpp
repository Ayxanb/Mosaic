#include "modules/editor_assets/preview.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <mutex>
#include <utility>

#include <IconsLucide.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <glm/common.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/audio/audio_runtime.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/gfx/rhi_pass_utils.hpp>

#include "host/ui_frame.hpp"
#include "modules/editor_assets/asset_ui.hpp"
#include "modules/editor_assets/json_compare.hpp"
#include "modules/editor_assets/log.hpp"
#include "modules/editor_core/asset_hooks.hpp"
#include "modules/editor_core/code_editor.hpp"
#include "modules/editor_core/notifications.hpp"
#include "modules/editor_core/project.hpp"
#include "modules/editor_theme/imgui_style.hpp"
#include "modules/editor_theme/theme_tokens.hpp"

namespace mosaic::editor {

namespace {

constexpr f32 kCardShare = 0.8f;
constexpr f32 kTitleBarHeight = 34.0f; // of the shell, whose window buttons stay usable
constexpr f32 kPadding = 16.0f;
constexpr f32 kTurnSpeed = 0.35f; // radians a second
constexpr f32 kDragTurn = 0.01f;  // radians a pixel

struct Sound {
  u32 channels = 0u;
  u32 rate = 0u;
  f64 seconds = 0.0;
};

struct AssetViewPush {
  glm::vec2 origin;
  glm::vec2 size;
  u32 source;
  u32 sampler;
  u32 channels;
  u32 level;
  glm::vec4 light;
  glm::vec4 dark;
  f32 cell;
};

[[nodiscard]] std::string_view FormatName(assets::TextureFormat format) noexcept {
  switch (format) {
    using enum assets::TextureFormat;
  case Rgba8Unorm:
    return "RGBA8 linear";
  case Rgba8Srgb:
    return "RGBA8 sRGB";
  case Bgra8Unorm:
    return "BGRA8 linear";
  case Bgra8Srgb:
    return "BGRA8 sRGB";
  case Bc1Unorm:
    return "BC1 linear";
  case Bc1Srgb:
    return "BC1 sRGB";
  case Bc3Unorm:
    return "BC3 linear";
  case Bc3Srgb:
    return "BC3 sRGB";
  case Bc4Unorm:
    return "BC4";
  case Bc5Unorm:
    return "BC5";
  case Bc7Unorm:
    return "BC7 linear";
  case Bc7Srgb:
    return "BC7 sRGB";
  case Unknown:
    break;
  }
  return "unknown format";
}

[[nodiscard]] std::string Thousands(u64 number) {
  std::string text = std::to_string(number);
  for (size_t at = text.size(); at > 3u; at -= 3u) {
    text.insert(at - 3u, 1u, ',');
  }
  return text;
}

[[nodiscard]] std::string PacksOf(const AssetSnapshot &snapshot, const AssetFile &file) {
  const auto id = [&](u32 pack) -> const std::string & {
    return snapshot.index.packs[pack].manifest.id;
  };
  std::string text = id(file.packs.front());
  if (file.packs.size() < 2u) {
    return text;
  }
  text += MarkOf(file) == AssetMark::Patched ? ", patched by " : ", overridden by ";
  for (size_t i = 1u; i < file.packs.size(); ++i) {
    text += (i > 1u ? ", " : "") + id(file.packs[i]);
  }
  return text;
}

void Muted(std::string_view text) {
  ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
  ImGui::TextUnformatted(text.data(), text.data() + text.size());
  ImGui::PopStyleColor();
}

// A message in the middle of what is left of the window.
void Message(std::string_view text) {
  const ImVec2 area = ImGui::GetContentRegionAvail();
  const ImVec2 size = ImGui::CalcTextSize(text.data(), text.data() + text.size());
  const ImVec2 at = ImGui::GetCursorPos();
  ImGui::SetCursorPos(ImVec2(at.x + std::max(0.0f, std::floor(0.5f * (area.x - size.x))),
                             at.y + std::max(0.0f, std::floor(0.45f * area.y - size.y))));
  Muted(text);
}

// One button of a row of which one is down.
[[nodiscard]] bool Segment(const char *label, bool down, bool first) {
  if (!first) {
    ImGui::SameLine(0.0f, Px(2.0f));
  }
  ImGui::PushStyleColor(ImGuiCol_Button,
                        ImGui::GetStyleColorVec4(down ? ImGuiCol_ButtonActive : ImGuiCol_FrameBg));
  const bool pressed = ImGui::Button(label);
  ImGui::PopStyleColor();
  return pressed;
}

} // namespace

struct PreviewData {
  u64 bytes = 0u;
  std::string error{};
  std::vector<JsonRow> rows{};
  std::string text{};
  std::vector<std::pair<u32, u32>> lines{}; // offset and length in `text`
  std::optional<Picture> picture{};
  std::shared_ptr<const MeshData> mesh{};
  std::optional<Sound> sound{};
};

namespace {

void ReadText(const Assets &assets, const std::string &path, PreviewData &data) {
  Result<std::string> text = assets.ReadText(path);
  if (!text) {
    data.error = text.error().message;
    return;
  }
  data.text = std::move(*text);
  for (size_t at = 0u; at < data.text.size();) {
    size_t end = data.text.find('\n', at);
    end = end == std::string::npos ? data.text.size() : end;
    const size_t length = end - at - (end > at && data.text[end - 1u] == '\r' ? 1u : 0u);
    data.lines.emplace_back(static_cast<u32>(at), static_cast<u32>(length));
    at = end + 1u;
  }
}

void ReadSound(const AssetSnapshot &snapshot, const std::string &path, PreviewData &data) {
  // The decoder takes a store that it may change, so it gets one of its own.
  Assets store;
  for (size_t i = 0u; i < snapshot.index.packs.size(); ++i) {
    const ProjectPack &pack = snapshot.index.packs[i];
    const VoidResult added =
        pack.is_zip ? store.MountZip(pack.manifest.id, pack.path, static_cast<i32>(i),
                                     pack.manifest.mount_prefix)
                    : store.MountDirectory(pack.manifest.id, pack.path, static_cast<i32>(i),
                                           pack.manifest.mount_prefix);
    if (!added) {
      data.error = added.error().message;
      return;
    }
  }
  audio::Runtime runtime;
  runtime.SetAssets(&store);
  const std::shared_ptr<const audio::DecodedAudio> sound = runtime.LoadSound(path);
  runtime.SetAssets(nullptr);
  if (!sound || sound->channels == 0u || sound->sample_rate == 0u) {
    data.error = "The sound cannot be decoded.";
    return;
  }
  data.sound =
      Sound{sound->channels, sound->sample_rate,
            static_cast<f64>(sound->samples.size()) / sound->channels / sound->sample_rate};
}

[[nodiscard]] std::unique_ptr<PreviewData> Read(const AssetSnapshot &snapshot,
                                                const std::string &path) {
  auto data = std::make_unique<PreviewData>();
  const AssetFile *file = FindFile(snapshot.index, path);
  const Result<AssetReader> reader = snapshot.content->OpenReader(path);
  if (file == nullptr || !reader) {
    data->error = "The file is not there any more.";
    return data;
  }
  data->bytes = reader->Size();
  const Assets &content = *snapshot.content;
  const auto take = [&](auto result, auto &to) {
    if (result) {
      to = std::move(*result);
    } else {
      data->error = result.error().message;
    }
  };
  if (EqualsIgnoringCase(AssetExtension(path), "json") && file->packs.size() > 1u) {
    if (const auto layers = PatchLayers(snapshot.index, *file)) {
      data->rows = CompareJson(*layers);
    } else {
      data->error = layers.error().message;
    }
  } else if (EqualsIgnoringCase(AssetExtension(path), "json") || file->kind == AssetKind::Shader ||
             file->kind == AssetKind::Code) {
    ReadText(content, path, *data);
  } else if (file->kind == AssetKind::Texture) {
    take(LoadPicture(content, path), data->picture);
  } else if (file->kind == AssetKind::Mesh) {
    take(LoadMeshData(content, path), data->mesh);
  } else if (file->kind == AssetKind::Sound) {
    ReadSound(snapshot, path, *data);
  }
  return data;
}

} // namespace

struct Preview::Loads {
  std::mutex mutex;
  std::unique_ptr<PreviewData> data;
  u64 ticket = 0u;
  jobsystem::Counter running; // destroyed first, so that the jobs end before what they write
};

Preview::Preview(TextureUploads &uploads, MeshStudio &studio, ShaderService &shaders)
    : uploads_(uploads), studio_(studio), shaders_(shaders), loads_(std::make_unique<Loads>()) {}

Result<std::unique_ptr<Preview>> Preview::Create(const Assets &content,
                                                 gfx::ShaderHotReloader &reloader,
                                                 TextureUploads &uploads, MeshStudio &studio,
                                                 ShaderService &shaders) {
  std::unique_ptr<Preview> preview(new Preview(uploads, studio, shaders));
  rhi::RhiDevice &device = uploads.Device();
  MOSAIC_TRY_ASSIGN(preview->texture_view_,
                    gfx::ShaderPipeline::CreateFullscreen(
                        device, content,
                        {.vertex_spv = "shaders/asset_view.vertex.spv",
                         .fragment_spv = "shaders/asset_view.fragment.spv",
                         .color_format = rhi::Format::R8G8B8A8_UNORM,
                         .debug_name = "AssetView",
                         .block_sizes = {.push_constants = sizeof(AssetViewPush)}}));
  preview->texture_view_.AttachHotReload(reloader, device);
  MOSAIC_TRY_ASSIGN(preview->sampler_,
                    device.CreateBoundSampler({.filter = rhi::FilterMode::TRILINEAR,
                                               .address_u = rhi::TextureAddressMode::CLAMP,
                                               .address_v = rhi::TextureAddressMode::CLAMP}));
  return preview;
}

Preview::~Preview() {
  loads_->running.Wait();
  Release();
  rhi::RhiDevice &device = uploads_.Device();
  texture_view_.Destroy(device);
  if (sampler_) {
    (void)device.Destroy(sampler_.handle);
  }
}

void Preview::Release() {
  if (texture_) {
    (void)uploads_.Device().Destroy(texture_.handle);
    texture_ = {};
  }
  model_.reset();
  failure_.clear();
}

void Preview::Close() {
  path_.clear();
  data_.reset();
  ++ticket_;
  Release();
}

void Preview::Open(const std::shared_ptr<const AssetSnapshot> &snapshot, const std::string &path) {
  Close();
  path_ = path;
  orbit_ = {};
  turned_ = false;
  channels_ = 0u;
  level_ = 0u;
  actual_size_ = false;
  pan_ = glm::vec2(0.0f);
  Load(snapshot);
}

void Preview::Load(const std::shared_ptr<const AssetSnapshot> &snapshot) {
  const AssetFile *file = FindFile(snapshot->index, path_);
  owners_ = file != nullptr ? file->packs : std::vector<u32>{};
  Loads *loads = loads_.get();
  auto request =
      std::make_shared<const std::pair<std::shared_ptr<const AssetSnapshot>, std::string>>(snapshot,
                                                                                           path_);
  loads->running.Submit(
      [loads, request = std::move(request), ticket = ++ticket_](const jobsystem::JobArgs &) {
        std::unique_ptr<PreviewData> data = Read(*request->first, request->second);
        const std::scoped_lock lock(loads->mutex);
        // A later load may have finished first.
        if (ticket > loads->ticket) {
          loads->data = std::move(data);
          loads->ticket = ticket;
        }
      },
      jobsystem::Priority::Background);
}

void Preview::Collect() {
  std::unique_ptr<PreviewData> data;
  {
    const std::scoped_lock lock(loads_->mutex);
    if (loads_->data && loads_->ticket == ticket_) {
      data = std::move(loads_->data);
    }
  }
  if (!data) {
    return;
  }
  Release();
  data_ = std::move(data);
  if (data_->picture) {
    if (const auto texture = uploads_.Add(data_->picture->format, data_->picture->mips)) {
      texture_ = *texture;
      level_ = std::min(level_, data_->picture->file_mips - 1u);
    } else {
      failure_ = texture.error().message;
    }
  }
  if (data_->mesh) {
    if (auto model = studio_.Build(*data_->mesh)) {
      model_ = std::move(*model);
    } else {
      failure_ = model.error().message;
    }
  }
  if (const VoidResult flushed = uploads_.Flush(); !flushed) {
    failure_ = flushed.error().message;
  }
}

void Preview::Age(f32 delta_seconds) noexcept {
  if (view_) {
    view_->Age(delta_seconds);
  }
}

bool Preview::Draw(UiFrame &frame, const std::shared_ptr<const AssetSnapshot> &snapshot,
                   const std::string &path, std::span<const std::string> changed,
                   const ThemeTokens &theme) {

  if (path.empty()) {
    if (!path_.empty()) {
      Close();
    }
    return true;
  }
  if (path != path_) {
    Open(snapshot, path);
  } else {
    const AssetFile *file = FindFile(snapshot->index, path_);
    const bool saved = std::ranges::any_of(
        changed, [&](const std::string &other) { return other == "*" || other == path_; });
    if (saved || (file != nullptr && file->packs != owners_)) {
      Load(snapshot);
    }
  }
  Collect();
  const EditorFonts *fonts = frame.GetApp().Query<EditorFonts>();
  mono_ = fonts != nullptr ? fonts->mono : nullptr;

  const ImGuiViewport &display = *ImGui::GetMainViewport();
  const f32 title = Px(kTitleBarHeight);
  ImGui::SetNextWindowPos(ImVec2(display.Pos.x, display.Pos.y + title));
  ImGui::SetNextWindowSize(ImVec2(display.Size.x, display.Size.y - title));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::Begin("##asset_preview", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                   ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoNav |
                   ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleVar(2);
  const bool popup = !ImGui::GetCurrentContext()->OpenPopupStack.empty();
  if (ImGui::IsWindowAppearing()) {
    ImGui::SetWindowFocus();
  }
  // Above the panels, but below the notices, which the shell raises afterwards, and any popup.
  if (!popup) {
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
  }

  ImDrawList &draw_list = *ImGui::GetWindowDrawList();
  draw_list.PushClipRectFullScreen();
  draw_list.AddRectFilled(display.Pos,
                          ImVec2(display.Pos.x + display.Size.x, display.Pos.y + display.Size.y),
                          IM_COL32(0, 0, 0, theme.polarity == ThemePolarity::Dark ? 120 : 70));
  draw_list.PopClipRect();

  const ImVec2 size(std::floor(display.Size.x * kCardShare),
                    std::floor(display.Size.y * kCardShare));
  const ImVec2 min(display.Pos.x + std::floor(0.5f * (display.Size.x - size.x)),
                   display.Pos.y + std::floor(0.5f * (display.Size.y - size.y)));
  const ImVec2 max(min.x + size.x, min.y + size.y);
  const f32 rounding = Px(theme.geometry.viewport_rounding_px);
  DrawGlassSurface(draw_list, min, max, rounding, theme);
  // The glass alone lets too much of the editor through for text to be read on it.
  glm::vec4 backing = theme.glass_overlays.surface;
  backing.a = 0.8f;
  draw_list.AddRectFilled(min, max, ToImU32(backing), rounding);

  bool open = true;
  const f32 padding = Px(kPadding);
  ImGui::SetCursorScreenPos(ImVec2(min.x + padding, min.y + padding));
  if (ImGui::BeginChild("##card", ImVec2(size.x - 2.0f * padding, size.y - 2.0f * padding),
                        ImGuiChildFlags_None, ImGuiWindowFlags_NoNav)) {
    DrawHeader(frame.GetApp(), *snapshot, theme, open);
    DrawBody(frame, snapshot, theme);
  }
  ImGui::EndChild();

  const bool outside = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsWindowHovered() &&
                       !ImGui::IsMouseHoveringRect(min, max, false);
  const bool escape =
      !popup && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape, false);
  ImGui::End();
  // What was drawn is read when the frame's graph runs, after this. The caller clears the path, so
  // the next call lets go of it.
  return !(outside || escape || !open);
}

void Preview::DrawHeader(App &app, const AssetSnapshot &snapshot, const ThemeTokens &theme,
                         bool &open) {
  const AssetFile *file = FindFile(snapshot.index, path_);
  const std::string_view name = std::string_view(path_).substr(path_.rfind('/') + 1u);
  const f32 close = ImGui::GetFrameHeight();
  const f32 right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
  const f32 top = ImGui::GetCursorPosY();
  const ProjectManager *project = app.Query<ProjectManager>();
  const CodeEditorService *code_editor = app.Query<CodeEditorService>();
  const bool can_open_in_editor =
      project != nullptr && code_editor != nullptr && !project->DiskPath(path_).empty();
  const f32 header_buttons = close + (can_open_in_editor ? close + Px(4.0f) : 0.0f);

  ImGui::PushClipRect(ImGui::GetCursorScreenPos(),
                      ImVec2(ImGui::GetCursorScreenPos().x + right - header_buttons - Px(12.0f),
                             ImGui::GetCursorScreenPos().y + Px(80.0f)),
                      true);
  ImGui::PushFont(nullptr, theme.typography.base_size_px * 1.35f);
  Muted(KindIcon(KindOfPath(path_)));
  ImGui::SameLine(0.0f, Px(8.0f));
  ImGui::TextUnformatted(name.data(), name.data() + name.size());
  ImGui::PopFont();
  std::string facts = path_;
  if (file != nullptr) {
    facts += "   \xC2\xB7   " + PacksOf(snapshot, *file);
  }
  // Of a patched file, one size would be that of the last patch alone.
  if (data_ && data_->error.empty() && data_->rows.empty()) {
    facts += "   \xC2\xB7   " + FormatBytes(data_->bytes);
  }
  Muted(facts);
  ImGui::PopClipRect();

  const ImVec2 below = ImGui::GetCursorPos();
  if (can_open_in_editor) {
    ImGui::SetCursorPos(ImVec2(right - 2.0f * close - Px(4.0f), top));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (ImGui::Button(ICON_LC_EXTERNAL_LINK "##open_editor", ImVec2(close, close))) {
      if (!code_editor->IsConfigured()) {
        if (auto *notices = app.Query<Notifications>()) {
          notices->Post("assets", NoticeLevel::Info, "No code editor configured",
                        "Set an executable in Project & Code Settings.");
        }
        if (const auto *hooks = app.Query<AssetHooks>(); hooks && hooks->open_project_settings) {
          hooks->open_project_settings(1);
        }
      } else if (const VoidResult opened = code_editor->OpenVirtualFile(*project, path_); !opened) {
        if (auto *notices = app.Query<Notifications>()) {
          notices->Post("assets", NoticeLevel::Error, "Cannot open in code editor",
                        opened.error().message);
        }
      }
    }
    ImGui::PopStyleColor();
    ImGui::SetItemTooltip("Open in Code Editor");
  }
  ImGui::SetCursorPos(ImVec2(right - close, top));
  ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
  if (ImGui::Button(ICON_LC_X "##close", ImVec2(close, close))) {
    open = false;
  }
  ImGui::PopStyleColor();
  ImGui::SetItemTooltip("Close (Esc)");
  ImGui::SetCursorPos(below);
  ImGui::Dummy(ImVec2(0.0f, Px(2.0f)));
  ImGui::Separator();
  ImGui::Dummy(ImVec2(0.0f, Px(2.0f)));
}

void Preview::DrawBody(UiFrame &frame, const std::shared_ptr<const AssetSnapshot> &snapshot,
                       const ThemeTokens &theme) {
  if (!data_) {
    Message("Reading...");
    return;
  }
  if (!data_->error.empty() || !failure_.empty()) {
    Message(data_->error.empty() ? failure_ : data_->error);
    return;
  }
  const AssetKind kind = KindOfPath(path_);
  if (!data_->rows.empty()) {
    DrawComparison(*snapshot, theme);
  } else if (data_->picture) {
    DrawTexture(frame, theme);
  } else if (data_->mesh) {
    DrawMesh(frame, theme);
  } else if (data_->sound) {
    DrawSound(theme);
  } else if (kind == AssetKind::Shader) {
    DrawShader(frame, snapshot, theme);
  } else if (kind == AssetKind::Code || EqualsIgnoringCase(AssetExtension(path_), "json")) {
    DrawText(theme, {});
  } else {
    Message("No preview for this kind of file.");
  }
}

void Preview::DrawComparison(const AssetSnapshot &snapshot, const ThemeTokens &theme) {
  const AssetFile *file = FindFile(snapshot.index, path_);
  if (file == nullptr || file->packs != owners_) {
    return; // read again before the next frame
  }
  const auto pack = [&](u32 layer) -> const std::string & {
    return snapshot.index.packs[file->packs[layer]].manifest.id;
  };
  const f32 width = ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ScrollbarSize;
  const f32 half = std::floor(0.5f * width);
  const f32 x = ImGui::GetCursorPosX();
  Muted(pack(0u) + " (base)");
  ImGui::SameLine();
  ImGui::SetCursorPosX(x + half + Px(8.0f));
  std::string patched = "with ";
  for (u32 layer = 1u; layer < file->packs.size(); ++layer) {
    patched += (layer > 1u ? ", " : "") + pack(layer);
  }
  Muted(patched);

  ImGui::PushFont(mono_, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
  if (ImGui::BeginChild("##rows", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoNav)) {
    ImDrawList &draw_list = *ImGui::GetWindowDrawList();
    const f32 height = ImGui::GetTextLineHeight() + Px(5.0f);
    const f32 indent = Px(18.0f);
    const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
    const ImU32 faint = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const auto tint = [](glm::vec4 color) {
      color.a = 0.17f;
      return ToImU32(color);
    };
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(data_->rows.size()), height);
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const JsonRow &row = data_->rows[static_cast<size_t>(i)];
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(width, height));
        const f32 middle = at.x + half;
        const glm::vec4 &color = row.change == JsonChange::Added     ? theme.colors.success
                                 : row.change == JsonChange::Removed ? theme.colors.danger
                                                                     : theme.colors.warning;
        if (row.change == JsonChange::Removed || row.change == JsonChange::Changed) {
          draw_list.AddRectFilled(at, ImVec2(middle - Px(4.0f), at.y + height), tint(color));
        }
        if (row.change == JsonChange::Added || row.change == JsonChange::Changed) {
          draw_list.AddRectFilled(ImVec2(middle + Px(4.0f), at.y),
                                  ImVec2(at.x + width, at.y + height), tint(color));
        }
        const f32 y = at.y + Px(2.5f);
        const f32 inset = Px(8.0f) + indent * static_cast<f32>(row.depth);
        draw_list.PushClipRect(at, ImVec2(middle - Px(8.0f), at.y + height), true);
        draw_list.AddText(ImVec2(at.x + inset, y), text, row.left.c_str());
        draw_list.PopClipRect();

        // Lines that open or close a block belong to no one pack.
        const std::string &shown = row.right.empty() ? row.left : row.right;
        const bool frame_line =
            row.change == JsonChange::Same &&
            (shown.ends_with('{') || shown.ends_with('[') || shown == "}" || shown == "]");
        f32 end = at.x + width - Px(8.0f);
        if (!frame_line) {
          const std::string &from = pack(row.origin);
          end -= ImGui::CalcTextSize(from.c_str()).x;
          draw_list.AddText(ImVec2(end, y),
                            row.origin == 0u ? ImGui::GetColorU32(ImGuiCol_TextDisabled, 0.6f)
                                             : ToImU32(theme.colors.accent_hover),
                            from.c_str());
          end -= Px(10.0f);
        }
        draw_list.PushClipRect(ImVec2(middle + Px(4.0f), at.y), ImVec2(end, at.y + height), true);
        draw_list.AddText(ImVec2(middle + inset, y),
                          row.change == JsonChange::Removed ? faint : text, row.right.c_str());
        draw_list.PopClipRect();
        draw_list.AddLine(ImVec2(middle, at.y), ImVec2(middle, at.y + height),
                          ImGui::GetColorU32(ImGuiCol_Separator));
      }
    }
  }
  ImGui::EndChild();
  ImGui::PopStyleVar();
  ImGui::PopFont();
}

void Preview::DrawText(const ThemeTokens &theme, std::span<const CompileError> marks) {
  ImGui::PushFont(mono_, 0.0f);
  if (ImGui::BeginChild("##text", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None,
                        ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_NoNav)) {
    const f32 gutter =
        ImGui::CalcTextSize(std::to_string(data_->lines.size()).c_str()).x + Px(16.0f);
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(data_->lines.size()));
    while (clipper.Step()) {
      for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const auto [offset, length] = data_->lines[static_cast<size_t>(i)];
        const bool marked = std::ranges::any_of(marks, [&](const CompileError &error) {
          return error.line == static_cast<u32>(i) + 1u && error.file == path_;
        });
        if (marked) {
          const ImVec2 at = ImGui::GetCursorScreenPos();
          glm::vec4 color = theme.colors.danger;
          color.a = 0.22f;
          ImGui::GetWindowDrawList()->AddRectFilled(
              ImVec2(at.x, at.y - Px(1.0f)),
              ImVec2(at.x + ImGui::GetWindowWidth(), at.y + ImGui::GetTextLineHeight() + Px(1.0f)),
              ToImU32(color));
        }
        const f32 x = ImGui::GetCursorPosX();
        const std::string number = std::to_string(i + 1);
        ImGui::SetCursorPosX(x + gutter - Px(12.0f) - ImGui::CalcTextSize(number.c_str()).x);
        Muted(number);
        ImGui::SameLine();
        ImGui::SetCursorPosX(x + gutter);
        const char *begin = data_->text.data() + offset;
        ImGui::TextUnformatted(begin, begin + length);
      }
    }
  }
  ImGui::EndChild();
  ImGui::PopFont();
}

void Preview::DrawTexture(UiFrame &frame, const ThemeTokens &theme) {
  const Picture &picture = *data_->picture;
  constexpr std::array<const char *, 6> kChannels{"RGBA", "RGB", "R", "G", "B", "A"};
  for (u32 i = 0u; i < kChannels.size(); ++i) {
    if (Segment(kChannels[i], channels_ == i, i == 0u)) {
      channels_ = i;
    }
  }
  ImGui::SameLine(0.0f, Px(16.0f));
  if (Segment("Fit", !actual_size_, true)) {
    actual_size_ = false;
  }
  if (Segment("1:1", actual_size_, false)) {
    actual_size_ = true;
    pan_ = glm::vec2(0.0f);
  }
  if (picture.file_mips > 1u) {
    ImGui::SameLine(0.0f, Px(16.0f));
    int level = static_cast<int>(level_);
    ImGui::SetNextItemWidth(Px(140.0f));
    if (ImGui::SliderInt("##mip", &level, 0, static_cast<int>(picture.file_mips) - 1, "Mip %d",
                         ImGuiSliderFlags_AlwaysClamp)) {
      level_ = static_cast<u32>(level);
    }
  }
  const assets::TextureMipLevel &shown = picture.mips[level_];
  ImGui::SameLine(0.0f, Px(16.0f));
  Muted(std::format("{}   \xC2\xB7   {} \xC3\x97 {}   \xC2\xB7   {} {}", FormatName(picture.stored),
                    shown.width, shown.height, picture.file_mips,
                    picture.file_mips == 1u ? "mip" : "mips"));
  ImGui::Dummy(ImVec2(0.0f, Px(4.0f)));

  const ImVec2 area = ImGui::GetContentRegionAvail();
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImVec2 density = ImGui::GetIO().DisplayFramebufferScale;
  const u32 width = static_cast<u32>(std::max(1.0f, std::floor(area.x * density.x)));
  const u32 height = static_cast<u32>(std::max(1.0f, std::floor(area.y * density.y)));
  ImGui::InvisibleButton("##picture", ImVec2(std::max(area.x, 1.0f), std::max(area.y, 1.0f)));
  const glm::vec2 target(static_cast<f32>(width), static_cast<f32>(height));
  const glm::vec2 texels(static_cast<f32>(shown.width), static_cast<f32>(shown.height));
  const glm::vec2 size = glm::max(
      glm::floor(actual_size_ ? texels
                              : texels * std::min(target.x / texels.x, target.y / texels.y)),
      glm::vec2(1.0f));
  if (ImGui::IsItemActive() && actual_size_) {
    pan_ += glm::vec2(ImGui::GetIO().MouseDelta.x, ImGui::GetIO().MouseDelta.y);
  }
  // A picture larger than the area can be dragged as far as its edges.
  const glm::vec2 slack = glm::max(0.5f * (size - target), glm::vec2(0.0f));
  pan_ = glm::clamp(pan_, -slack, slack);

  const bool dark = theme.polarity == ThemePolarity::Dark;
  const AssetViewPush push{
      .origin = glm::floor(0.5f * (target - size) + (actual_size_ ? pan_ : glm::vec2(0.0f))),
      .size = size,
      .source = texture_.sampled_slot,
      .sampler = sampler_.slot,
      .channels = channels_,
      .level = level_,
      .light = glm::vec4(glm::vec3(dark ? 0.32f : 0.98f), 1.0f),
      .dark = glm::vec4(glm::vec3(dark ? 0.22f : 0.84f), 1.0f),
      .cell = Px(8.0f)};
  const gfx::GraphHandle result =
      frame.Graph().Target("AssetView", rhi::Format::R8G8B8A8_UNORM, width, height);
  frame.Graph()
      .AddPass("AssetView")
      .Write(result, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
      .Execute([pipeline = texture_view_.Handle(), result, width, height,
                push](gfx::RenderPassCtx &ctx) -> VoidResult {
        MOSAIC_TRY_ASSIGN(rhi::RenderScope scope,
                          BeginFullscreen(ctx, result, width, height, pipeline));
        MOSAIC_TRY(gfx::PushConstants(ctx.encoder, push));
        MOSAIC_TRY(ctx.encoder.Draw(3u));
        return scope.End();
      });
  ImGui::GetWindowDrawList()->AddImage(
      frame.Texture(result), origin,
      ImVec2(origin.x + target.x / density.x, origin.y + target.y / density.y));
}

void Preview::DrawMesh(UiFrame &frame, const ThemeTokens &theme) {
  const MeshData &data = *data_->mesh;
  const assets::LoadedMesh &mesh = data.mesh;
  const ImVec2 area = ImGui::GetContentRegionAvail();
  const f32 facts = std::min(Px(260.0f), std::floor(0.35f * area.x));
  const ImVec2 size(std::max(area.x - facts - Px(12.0f), 1.0f), std::max(area.y, 1.0f));
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImVec2 end(origin.x + size.x, origin.y + size.y);
  ImGui::InvisibleButton("##turntable", size);
  const ImGuiIO &io = ImGui::GetIO();
  if (ImGui::IsItemActive() && (io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f)) {
    turned_ = true;
    orbit_.yaw -= kDragTurn * io.MouseDelta.x;
    orbit_.pitch = std::clamp(orbit_.pitch + kDragTurn * io.MouseDelta.y, -1.45f, 1.45f);
  }
  if (ImGui::IsItemHovered() && io.MouseWheel != 0.0f) {
    orbit_.zoom = std::clamp(orbit_.zoom * std::pow(0.88f, io.MouseWheel), 0.2f, 5.0f);
  }
  if (!turned_) {
    orbit_.yaw += kTurnSpeed * frame.DeltaSeconds();
  }

  VoidResult rendered = [&]() -> VoidResult {
    if (!view_) {
      MOSAIC_TRY_ASSIGN(const SceneViewShared *shared, studio_.Shared());
      view_.emplace(*shared, "AssetPreview");
    }
    const ImVec2 density = io.DisplayFramebufferScale;
    const gfx::GraphHandle picture =
        view_->Picture(frame.Graph(), static_cast<u32>(std::max(1.0f, size.x * density.x)),
                       static_cast<u32>(std::max(1.0f, size.y * density.y)));

    MOSAIC_TRY(MeshStudio::Render(frame.Graph(), *view_, picture, *model_, orbit_,
                                  glm::vec3(theme.glass_overlays.surface)));
    ImGui::GetWindowDrawList()->AddImageRounded(
        frame.Texture(picture), origin, end, ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), IM_COL32_WHITE,
        Px(theme.geometry.panel_rounding_px));
    return {};
  }();
  if (!rendered) {
    LOG_ERROR(LogAssets, "Cannot show '{}': {}", path_, rendered.error().message);
    failure_ = rendered.error().message;
    return;
  }

  ImGui::SameLine(0.0f, Px(12.0f));
  if (ImGui::BeginChild("##facts", ImVec2(0.0f, size.y), ImGuiChildFlags_None,
                        ImGuiWindowFlags_NoNav)) {
    const auto pair = [](std::string_view label, std::string_view value) {
      Muted(label);
      ImGui::SameLine(Px(96.0f));
      ImGui::TextUnformatted(value.data(), value.data() + value.size());
    };
    const auto heading = [](std::string_view label, size_t count) {
      ImGui::Dummy(ImVec2(0.0f, Px(8.0f)));
      Muted(std::format("{} ({})", label, count));
    };
    pair("Vertices", Thousands(mesh.vertices.size()));
    pair("Triangles", Thousands(mesh.indices.size() / 3u));
    pair("Skeleton",
         mesh.skeleton ? std::format("{} joints", mesh.skeleton->joint_names.size()) : "none");
    heading("Submeshes", mesh.submeshes.size());
    for (const assets::SubMesh &submesh : mesh.submeshes) {
      ImGui::TextUnformatted(submesh.name.empty() ? "(unnamed)" : submesh.name.c_str());
    }
    heading("Materials", mesh.materials.size());
    for (const assets::ImportedMaterial &material : mesh.materials) {
      ImGui::TextUnformatted(material.name.empty() ? "(unnamed)" : material.name.c_str());
    }
    heading("Clips", mesh.clips.size());
    for (const assets::AnimationClip &clip : mesh.clips) {
      ImGui::TextUnformatted(clip.name.empty() ? "(unnamed)" : clip.name.c_str());
      ImGui::SameLine();
      Muted(std::format("{:.2f} s", clip.duration));
    }
  }
  ImGui::EndChild();
}

void Preview::DrawSound(const ThemeTokens &theme) {
  const Sound &sound = *data_->sound;
  const ImVec2 area = ImGui::GetContentRegionAvail();
  const f32 middle = ImGui::GetCursorPosX() + 0.5f * area.x;
  const auto centered = [&](const std::string &text, bool muted) {
    ImGui::SetCursorPosX(std::floor(middle - 0.5f * ImGui::CalcTextSize(text.c_str()).x));
    muted ? Muted(text) : ImGui::TextUnformatted(text.c_str());
  };
  ImGui::Dummy(ImVec2(0.0f, std::floor(0.28f * area.y)));
  ImGui::PushFont(nullptr, theme.typography.base_size_px * 3.0f);
  centered(ICON_LC_AUDIO_LINES, true);
  ImGui::PopFont();
  ImGui::Dummy(ImVec2(0.0f, Px(12.0f)));
  const u32 minutes = static_cast<u32>(sound.seconds / 60.0);
  ImGui::PushFont(nullptr, theme.typography.base_size_px * 1.6f);
  centered(std::format("{}:{:05.2f}", minutes, sound.seconds - 60.0 * minutes), false);
  ImGui::PopFont();
  const std::string channels = sound.channels == 1u   ? "Mono"
                               : sound.channels == 2u ? "Stereo"
                                                      : std::format("{} channels", sound.channels);
  centered(std::format("{}   \xC2\xB7   {} Hz", channels, sound.rate), true);
}

void Preview::DrawShader(UiFrame &frame, const std::shared_ptr<const AssetSnapshot> &snapshot,
                         const ThemeTokens &theme) {
  shaders_.Want(snapshot, path_);
  const ShaderState &state = *shaders_.Find(path_);
  const ImVec2 area = ImGui::GetContentRegionAvail();
  const f32 source = std::floor(0.56f * area.x);
  ImGui::BeginChild("##source", ImVec2(source, 0.0f), ImGuiChildFlags_None,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoNav);
  DrawText(theme, state.errors);
  ImGui::EndChild();
  ImGui::SameLine(0.0f, Px(12.0f));
  ImGui::BeginChild("##result", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_NoNav);
  if (state.pipeline.IsValid()) {
    const f32 width = ImGui::GetContentRegionAvail().x;
    const ImVec2 size(std::max(width, 1.0f), std::max(std::floor(width * 9.0f / 16.0f), 1.0f));
    const ImVec2 density = ImGui::GetIO().DisplayFramebufferScale;
    const u32 columns = static_cast<u32>(std::max(1.0f, size.x * density.x));
    const u32 rows = static_cast<u32>(std::max(1.0f, size.y * density.y));
    const gfx::GraphHandle result =
        frame.Graph().Target("AssetShader", rhi::Format::R8G8B8A8_UNORM, columns, rows);
    frame.Graph()
        .AddPass("AssetShader")
        .Write(result, rhi::ImageLayout::ColorAttachment, rhi::PipelineStage::ColorOutput)
        .Execute([pipeline = state.pipeline.Handle(), result, columns,
                  rows](gfx::RenderPassCtx &ctx) -> VoidResult {
          MOSAIC_TRY_ASSIGN(rhi::RenderScope scope,
                            BeginFullscreen(ctx, result, columns, rows, pipeline));
          MOSAIC_TRY(ctx.encoder.Draw(3u));
          return scope.End();
        });
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    ImGui::GetWindowDrawList()->AddImageRounded(
        frame.Texture(result), at, ImVec2(at.x + size.x, at.y + size.y), ImVec2(0.0f, 0.0f),
        ImVec2(1.0f, 1.0f), IM_COL32_WHITE, Px(theme.geometry.panel_rounding_px));
  }
  if (state.building) {
    Muted("Compiling...");
  } else if (state.errors.empty()) {
    ImGui::PushTextWrapPos(0.0f);
    Muted(state.pipeline.IsValid() ? "Compiles." : "Compiles. " + state.picture_note);
    ImGui::PopTextWrapPos();
  } else {
    ImGui::PushTextWrapPos(0.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, ToImVec4(theme.colors.danger));
    for (const CompileError &error : state.errors) {
      const std::string line =
          error.file.empty() ? error.message
                             : std::format("{}:{}  {}", error.file, error.line, error.message);
      ImGui::TextUnformatted(line.c_str());
    }
    ImGui::PopStyleColor();
    if (state.pipeline.IsValid()) {
      Muted("The picture is of the last version that compiled.");
    }
    ImGui::PopTextWrapPos();
  }
  ImGui::EndChild();
}

} // namespace mosaic::editor
