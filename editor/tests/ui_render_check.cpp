// A program to look at, not a CTest test: fonts and icons, clipping, a table, a plot large enough
// to need VtxOffset, and glass over a split frame, drawn with the editor's ImGui renderer and
// platform bridge.
//
//   --scale <factor>   style and font scale
//   --gpu-validation   Vulkan validation layers
//   --animate-font     a new font size and new glyphs every frame
//   --no-glass         one UiLayer::All pass instead of the split path
//   --srgb             draw into an _SRGB target; --screenshot captures that target
//   --no-vsync
//   --window-script    resize, minimize, restore and maximize; then capture and exit
//   --input-log        print the input that ImGui receives
//   --screenshot <path> [--screenshot-frame <n>], --max-frames <n>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <IconsLucide.h>
#include <imgui.h>
#include <imgui_freetype.h>
#include <implot.h>

#include <mosaic/app/runtime_host.hpp>
#include <mosaic/assets/assets.hpp>
#include <mosaic/gfx/frame_capture.hpp>
#include <mosaic/gfx/render_context.hpp>
#include <mosaic/gfx/shader_hot_reload.hpp>
#include <mosaic/platform/platform.hpp>
#include <mosaic/platform/process.hpp>
#include <mosaic/platform/window.hpp>

#include "rhi_imgui/imgui_platform.hpp"
#include "rhi_imgui/imgui_renderer.hpp"

namespace {

using namespace mosaic;

constexpr u64 kEmptyFrames = 2u;    // draw nothing, so that a frame has zero vertices
constexpr u64 kRecreateFrame = 30u; // the renderer is destroyed and created again
constexpr u64 kWarmupFrames = 120u; // left out of the timings
constexpr f32 kFontSize = 15.0f;

struct Options {
  f32 scale = 1.0f;
  bool gpu_validation = false;
  bool animate_font = false;
  bool glass = true;
  bool srgb = false;
  bool vsync = true;
  bool window_script = false;
  bool input_log = false;
};

struct Stats {
  u64 frames = 0u;
  u64 skipped = 0u;
  u64 empty = 0u;
  u64 textures_created = 0u;
  u64 textures_updated = 0u;
  u64 textures_destroyed = 0u;
  u64 callbacks = 0u;
  u32 max_vertex_offset = 0u;
  int max_vertices = 0;
  u64 timed_frames = 0u;
  u64 first_timed_ns = 0u;
  u64 last_timed_ns = 0u;
  u64 ui_ns = 0u;
  u64 worst_ui_ns = 0u;
  u64 end_frame_ns = 0u;
};

void CountCallback(const ImDrawList *, const ImDrawCmd *cmd) {
  ++*static_cast<u64 *>(cmd->UserCallbackData);
}

void AddClear(gfx::FrameBuilder &frame, std::string_view name, gfx::GraphHandle target,
              std::array<f32, 4> color) {
  const auto [width, height] = frame.Extent(target);
  frame.AddPass(name).Write(target).Execute(
      [target, color, width, height](gfx::RenderPassCtx &ctx) -> VoidResult {
        const std::array attachments{rhi::RenderingAttachment{
            .texture = ctx.Texture(target), .load = rhi::LoadOp::CLEAR, .clear_color = color}};
        MOSAIC_TRY(
            ctx.encoder.BeginRendering({.width = width, .height = height, .colors = attachments}));
        return ctx.encoder.EndRendering();
      });
}

void AddCopy(gfx::FrameBuilder &frame, std::string_view name, gfx::GraphHandle source,
             gfx::GraphHandle destination) {
  const auto [width, height] = frame.Extent(source);
  frame.AddPass(name)
      .Read(source, rhi::ImageLayout::TransferSource, rhi::PipelineStage::Transfer,
            rhi::AccessFlags::TransferRead)
      .Write(destination, rhi::ImageLayout::TransferDestination, rhi::PipelineStage::Transfer,
             rhi::AccessFlags::TransferWrite)
      .Execute([source, destination, width, height](gfx::RenderPassCtx &ctx) {
        const rhi::TextureRegion all{.width = width, .height = height};
        return ctx.encoder.CopyTexture(ctx.Texture(source), rhi::ImageLayout::TransferSource,
                                       ctx.Texture(destination),
                                       rhi::ImageLayout::TransferDestination, all, all);
      });
}

[[nodiscard]] std::string Utf8Range(u32 first, u32 count) {
  std::string text;
  for (u32 codepoint = first; codepoint < first + count; ++codepoint) {
    if (codepoint < 0x80u) {
      text += static_cast<char>(codepoint);
    } else {
      text += static_cast<char>(0xC0u | (codepoint >> 6u));
      text += static_cast<char>(0x80u | (codepoint & 0x3Fu));
    }
  }
  return text;
}

class Check {
public:
  explicit Check(Options options) : options_(options) {}

  gfx::ScreenshotOption screenshot{};

  [[nodiscard]] VoidResult Init(RuntimeHost &host) {
    const std::string executable = platform::GetExecutablePath();
    const std::string directory = executable.substr(0, executable.find_last_of("/\\"));
    MOSAIC_TRY(assets_.MountPack(directory + "/content/editor_base"));

    MOSAIC_TRY_ASSIGN(device_, rhi::RhiDevice::Create({.presentation_window = host.GetWindow(),
                                                       .validation = options_.gpu_validation,
                                                       .app_name = "UiRenderCheck"}));
    MOSAIC_TRY(render_.Initialize(*device_, {.width = host.FrameState().window_width,
                                             .height = host.FrameState().window_height,
                                             .vsync = options_.vsync}));
    format_ = options_.srgb ? rhi::Format::B8G8R8A8_UNORM_SRGB : render_.SwapchainFormat();

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable | ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;
    MOSAIC_TRY(LoadFonts());
    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    style.FontSizeBase = kFontSize;
    style.ScaleAllSizes(options_.scale);
    style.FontScaleDpi = options_.scale;

    MOSAIC_TRY_ASSIGN(platform_, editor::ImGuiPlatform::Create(host.GetWindow()));
    MOSAIC_TRY(CreateRenderer());
    MOSAIC_TRY(reloader_.WatchDirectory(directory + "/content/editor_base/shaders"));
    window_ = host.GetWindow();
    std::printf("window %ux%u, target format %u, font loader %s\n", host.FrameState().window_width,
                host.FrameState().window_height, static_cast<u32>(format_),
                io.Fonts->FontLoaderName);
    return {};
  }

  void Resize(u32 width, u32 height) {
    if (!render_.IsReady() || width == 0u || height == 0u) // minimized
      return;
    if (auto resized = render_.Resize(*device_, width, height); !resized)
      std::printf("resize failed: %s\n", resized.error().message.c_str());
  }

  void Render(RuntimeHost &host, const RuntimeFrameState &state) {
    if (auto drawn = DrawFrame(host, state); !drawn) {
      std::printf("frame %llu failed: %s\n", static_cast<unsigned long long>(state.frame_index),
                  drawn.error().message.c_str());
      host.RequestExit(1);
    }
  }

  void Shutdown(RuntimeHost &host) {
    if (!device_)
      return;
    render_.WaitIdle(*device_);
    if (auto written = screenshot.Finish(); !written) {
      std::printf("screenshot failed: %s\n", written.error().message.c_str());
      host.RequestExit(1);
    }
    Report();
    renderer_.Destroy();
    platform_.Destroy();
    if (ImGui::GetCurrentContext() != nullptr) {
      ImPlot::DestroyContext();
      ImGui::DestroyContext();
    }
    reloader_.Clear();
    render_.Destroy(*device_);
    device_.reset();
  }

private:
  [[nodiscard]] Result<ImFont *> LoadFont(const char *path, const ImFontConfig &config) {
    MOSAIC_TRY_ASSIGN(std::vector<u8> bytes, assets_.ReadBytes(path));
    font_data_.push_back(std::move(bytes));
    std::vector<u8> &data = font_data_.back();
    ImFont *font = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(
        data.data(), static_cast<int>(data.size()), kFontSize, &config);
    if (font == nullptr)
      return std::unexpected(Error{ErrorCategory::ParseFailure, path});
    return font;
  }

  [[nodiscard]] VoidResult LoadFonts() {
    ImGui::GetIO().Fonts->FontLoaderFlags = ImGuiFreeTypeLoaderFlags_LightHinting;
    // Inter has private-use glyphs of its own where Lucide keeps its icons.
    static constexpr ImWchar kIconRange[] = {ICON_MIN_LC, ICON_MAX_LC, 0};
    ImFontConfig text{};
    text.FontDataOwnedByAtlas = false;
    text.GlyphExcludeRanges = kIconRange;
    MOSAIC_TRY_ASSIGN(inter_, LoadFont("fonts/Inter-Regular.ttf", text));
    ImFontConfig icons{};
    icons.FontDataOwnedByAtlas = false;
    icons.MergeMode = true;
    icons.GlyphOffset.y = 3.0f;
    MOSAIC_TRY(LoadFont("fonts/lucide.ttf", icons));
    ImFontConfig plain{};
    plain.FontDataOwnedByAtlas = false;
    MOSAIC_TRY_ASSIGN(semibold_, LoadFont("fonts/Inter-SemiBold.ttf", plain));
    MOSAIC_TRY_ASSIGN(mono_, LoadFont("fonts/JetBrainsMono-Regular.ttf", plain));
    return {};
  }

  [[nodiscard]] VoidResult CreateRenderer() {
    MOSAIC_TRY_ASSIGN(renderer_, editor::ImGuiRenderer::Create(*device_, assets_, format_));
    renderer_.AttachHotReload(reloader_);
    return {};
  }

  [[nodiscard]] VoidResult DrawFrame(RuntimeHost &host, const RuntimeFrameState &state) {
    (void)reloader_.PollAndReload(*device_, static_cast<f32>(state.frame_dt));
    if (state.frame_index == kRecreateFrame) {
      renderer_.Destroy();
      MOSAIC_TRY(CreateRenderer());
    }
    const bool script_done = options_.window_script && RunWindowScript();

    MOSAIC_TRY_ASSIGN(gfx::FrameBuilder frame, render_.BeginFrame(*device_));
    if (frame.IsSkipped()) {
      ++stats_.skipped;
      return {};
    }
    last_width_ = frame.Width();
    last_height_ = frame.Height();

    platform_.NewFrame(frame.Width(), frame.Height(), static_cast<f32>(state.frame_dt));
    ImGui::NewFrame();
    const gfx::GraphHandle thumb =
        frame.Target("CheckThumb", rhi::Format::R8G8B8A8_UNORM, 64u, 64u);
    AddClear(frame, "CheckThumbClear", thumb, {1.0f, 128.0f / 255.0f, 0.0f, 1.0f});
    if (options_.input_log)
      LogInput();
    if (stats_.frames >= kEmptyFrames)
      DrawUi(frame.BindlessSlot(thumb));
    ImGui::Render();
    platform_.EndFrame();
    Count(*ImGui::GetDrawData());

    const gfx::GraphHandle screen = Compose(frame, thumb);
    if (options_.srgb) {
      // Only a capture reads the _SRGB target, so the graph would cull its passes otherwise.
      frame.AddPass("CheckKeepScreen")
          .Read(screen)
          .SideEffect()
          .Execute([](gfx::RenderPassCtx &) -> VoidResult { return {}; });
    }
    if (screenshot.Requested()) {
      // With the window script, the capture waits for the script instead of a frame number.
      const u64 index = !options_.window_script ? state.frame_index
                        : script_done           ? screenshot.Frame()
                                                : 0u;
      screenshot.AddToGraph(*device_, frame, screen, index);
    }
    const u64 start = platform::GetTimeNS();
    MOSAIC_TRY(render_.EndFrame(*device_, frame));
    const u64 end = platform::GetTimeNS();
    if (++stats_.frames > kWarmupFrames) {
      if (stats_.timed_frames++ == 0u)
        stats_.first_timed_ns = end;
      stats_.last_timed_ns = end;
      stats_.end_frame_ns += end - start;
      stats_.ui_ns += frame_ui_ns_;
      stats_.worst_ui_ns = std::max(stats_.worst_ui_ns, frame_ui_ns_);
    }
    if (script_done && (!screenshot.Requested() || screenshot.Written()))
      host.RequestExit(0);
    return {};
  }

  template <typename F> void Timed(F &&call) {
    const u64 start = platform::GetTimeNS();
    call();
    frame_ui_ns_ += platform::GetTimeNS() - start;
  }

  [[nodiscard]] gfx::GraphHandle Compose(gfx::FrameBuilder &frame, gfx::GraphHandle thumb) {
    const ImDrawData &draw_data = *ImGui::GetDrawData();
    constexpr auto kCopyUsage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled |
                                rhi::TextureUsage::TransferSource |
                                rhi::TextureUsage::TransferDestination;
    constexpr std::array<f32, 4> kBlack{0.0f, 0.0f, 0.0f, 1.0f};
    gfx::GraphHandle screen = frame.ImportSwapchain();
    if (options_.srgb) {
      AddClear(frame, "CheckClearSwapchain", screen, kBlack);
      screen = frame.Target("CheckScreen", format_, 0u, 0u, kCopyUsage);
    }
    const std::array sampled{thumb};
    frame_ui_ns_ = 0u;
    Timed([&] { renderer_.Prepare(frame, draw_data); });

    if (!editor::ImGuiRenderer::UsesBackdrop(draw_data)) {
      AddClear(frame, "CheckClearScreen", screen, kBlack);
      Timed([&] {
        renderer_.AddToGraph(frame,
                             {.draw_data = &draw_data, .target = screen, .sampled = sampled});
      });
      return screen;
    }
    const gfx::GraphHandle base = frame.Target("CheckBase", format_, 0u, 0u, kCopyUsage);
    const gfx::GraphHandle backdrop = frame.Target("CheckBackdrop", format_, 0u, 0u, kCopyUsage);
    AddClear(frame, "CheckClearBase", base, kBlack);
    Timed([&] {
      renderer_.AddToGraph(frame, {.draw_data = &draw_data,
                                   .target = base,
                                   .layer = editor::UiLayer::BelowGlass,
                                   .sampled = sampled});
    });
    AddCopy(frame, "CheckCopyBackdrop", base, backdrop);
    AddCopy(frame, "CheckCopyScreen", base, screen);
    Timed([&] {
      renderer_.AddToGraph(frame, {.draw_data = &draw_data,
                                   .target = screen,
                                   .layer = editor::UiLayer::FromGlass,
                                   .sampled = sampled,
                                   .backdrop = backdrop});
    });
    return screen;
  }

  static void Place(f32 x, f32 y, f32 width, f32 height) {
    const ImVec2 view = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(x * view.x, y * view.y));
    ImGui::SetNextWindowSize(ImVec2(width * view.x, height * view.y));
  }

  void DrawUi(u32 thumb_slot) {
    DrawPattern();
    DrawType();
    DrawColors(thumb_slot);
    if (options_.animate_font)
      DrawChurn();
    else
      DrawOverlaps();
    DrawDemo();
    DrawTable();
    DrawPlot();
    DrawGlass(); // last, so that it lies above the others
  }

  void DrawPattern() {
    ImDrawList *list = ImGui::GetBackgroundDrawList();
    const ImVec2 view = ImGui::GetIO().DisplaySize;
    const f32 cell = 24.0f * options_.scale;
    for (int row = 0; static_cast<f32>(row) * cell < view.y; ++row) {
      for (int column = 0; static_cast<f32>(column) * cell < view.x; ++column) {
        const ImVec2 min(static_cast<f32>(column) * cell, static_cast<f32>(row) * cell);
        const f32 hue = static_cast<f32>((row + column) % 12) / 12.0f;
        list->AddRectFilled(min, ImVec2(min.x + cell, min.y + cell),
                            ImColor::HSV(hue, 0.65f, (row + column) % 2 == 0 ? 0.8f : 0.35f));
      }
    }
  }

  void DrawType() {
    Place(0.005f, 0.01f, 0.34f, 0.57f);
    if (ImGui::Begin("Type")) {
      for (const f32 size : {11.0f, 13.0f, 15.0f, 18.0f, 24.0f, 32.0f}) {
        ImGui::PushFont(inter_, size);
        ImGui::Text("%.0f px Handgloves jumps over 0123456789", static_cast<double>(size));
        ImGui::PopFont();
      }
      ImGui::PushFont(semibold_, 20.0f);
      ImGui::TextUnformatted("Inter SemiBold Il1 O0 (){}[] @&%");
      ImGui::PopFont();
      ImGui::PushFont(mono_, 14.0f);
      ImGui::TextUnformatted("JetBrains Mono: for (i = 0; i != n; ++i) {}");
      ImGui::PopFont();
      for (const f32 size : {15.0f, 28.0f}) {
        ImGui::PushFont(inter_, size);
        ImGui::TextUnformatted(ICON_LC_FOLDER " " ICON_LC_SAVE " " ICON_LC_PLAY " " ICON_LC_SEARCH
                                              " " ICON_LC_SETTINGS " " ICON_LC_TRASH_2 " icons");
        ImGui::PopFont();
      }
      ImGui::Button(ICON_LC_SAVE " Save");
      ImGui::SameLine();
      ImGui::SetNextItemWidth(-1.0f);
      if (ImGui::InputText("##input", input_.data(), input_.size()) && options_.input_log)
        std::printf("input text: \"%s\"\n", input_.data());
    }
    ImGui::End();
  }

  // Solid swatches whose pixel values a capture can be checked against.
  void DrawColors(u32 thumb_slot) {
    Place(0.775f, 0.69f, 0.22f, 0.16f);
    if (ImGui::Begin("Colors")) {
      const f32 size = 28.0f * options_.scale;
      const ImVec2 origin = ImGui::GetCursorScreenPos();
      ImDrawList *list = ImGui::GetWindowDrawList();
      const std::array<ImU32, 5> colors{IM_COL32(255, 0, 0, 255), IM_COL32(0, 255, 0, 255),
                                        IM_COL32(0, 0, 255, 255), IM_COL32(128, 128, 128, 255),
                                        IM_COL32(0, 0, 0, 255)};
      ImVec2 at = origin;
      for (const ImU32 color : colors) {
        list->AddRectFilled(at, ImVec2(at.x + size, at.y + size), color);
        at.x += size;
      }
      // Half white over the black swatch: 128 when blended in sRGB encoding.
      list->AddRectFilled(ImVec2(at.x - size, at.y), ImVec2(at.x, at.y + size),
                          IM_COL32(255, 255, 255, 128));
      list->AddImage(static_cast<ImTextureID>(thumb_slot), at, ImVec2(at.x + size, at.y + size));
      ImGui::Dummy(ImVec2(size * 6.0f, size));
      if (stats_.frames == kWarmupFrames / 2u) {
        std::printf("swatches: red green blue gray half-white texture, x %.0f step %.0f y %.0f\n",
                    static_cast<double>(origin.x + size / 2.0f), static_cast<double>(size),
                    static_cast<double>(origin.y + size / 2.0f));
      }
    }
    ImGui::End();
  }

  void DrawOverlaps() {
    Place(0.01f, 0.6f, 0.22f, 0.3f);
    if (ImGui::Begin("Overlap A")) {
      for (int line = 0; line < 20; ++line)
        ImGui::Text("A %02d: a line that is far too long for this window and is clipped", line);
    }
    ImGui::End();

    Place(0.12f, 0.69f, 0.22f, 0.3f);
    if (ImGui::Begin("Overlap B")) {
      ImDrawList *list = ImGui::GetWindowDrawList();
      const ImVec2 at = ImGui::GetCursorScreenPos();
      const f32 size = 16.0f * options_.scale;
      list->AddCallback(CountCallback, &stats_.callbacks);
      list->AddCallback(ImGui::GetPlatformIO().DrawCallback_ResetRenderState);
      list->AddRectFilled(at, ImVec2(at.x + size * 4.0f, at.y + size), IM_COL32(255, 0, 255, 255));
      list->PushClipRect(ImVec2(at.x + size * 5.0f, at.y), ImVec2(at.x + size * 9.0f, at.y + size),
                         true);
      list->AddText(ImVec2(at.x + size * 5.0f, at.y), IM_COL32_WHITE, "clipped by a clip rect");
      list->PopClipRect();
      ImGui::Dummy(ImVec2(size * 9.0f, size));
      if (ImGui::BeginChild("scroll", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders)) {
        ImGui::SetScrollY(ImGui::GetTextLineHeight() * 3.5f);
        for (int line = 0; line < 30; ++line)
          ImGui::Text("child row %02d", line);
      }
      ImGui::EndChild();
    }
    ImGui::End();
  }

  void DrawChurn() {
    const u64 frame = stats_.frames;
    Place(0.005f, 0.6f, 0.34f, 0.39f);
    if (ImGui::Begin("Churn")) {
      const f32 size = 10.0f + std::fmod(static_cast<f32>(frame) * 1.7f, 90.0f);
      ImGui::Text("size %.1f", static_cast<double>(size));
      ImGui::PushFont(inter_, size);
      // Latin, Greek and Cyrillic.
      const std::string text = Utf8Range(0xC0u + static_cast<u32>(frame * 37u % 0x370u), 24u);
      ImGui::PushTextWrapPos(0.0f);
      ImGui::TextUnformatted(text.c_str());
      ImGui::PopTextWrapPos();
      ImGui::PopFont();
    }
    ImGui::End();
  }

  void DrawDemo() {
    const ImVec2 view = ImGui::GetIO().DisplaySize;
    ImGui::ShowDemoWindow();
    ImGui::SetWindowPos("Dear ImGui Demo", ImVec2(0.35f * view.x, 0.01f * view.y));
    ImGui::SetWindowSize("Dear ImGui Demo", ImVec2(0.345f * view.x, 0.84f * view.y));
  }

  void DrawTable() {
    Place(0.705f, 0.01f, 0.29f, 0.35f);
    if (ImGui::Begin("Table")) {
      constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                         ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
      if (ImGui::BeginTable("rows", 4, kFlags)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        for (const char *column : {"Name", "Kind", "Size", "Path"})
          ImGui::TableSetupColumn(column);
        ImGui::TableHeadersRow();
        for (int row = 0; row < 60; ++row) {
          ImGui::TableNextRow();
          ImGui::TableNextColumn();
          ImGui::Text(ICON_LC_FOLDER " item %d", row);
          ImGui::TableNextColumn();
          ImGui::TextUnformatted(row % 3 == 0 ? "mesh" : "texture");
          ImGui::TableNextColumn();
          ImGui::Text("%d KiB", row * 137 % 4096);
          ImGui::TableNextColumn();
          ImGui::Text("assets/props/item_%03d.asset", row);
        }
        ImGui::EndTable();
      }
    }
    ImGui::End();
  }

  void DrawPlot() {
    if (plot_.empty()) {
      for (int i = 0; i < 20000; ++i) {
        const f32 x = static_cast<f32>(i) * 0.001f;
        plot_.push_back(std::sin(x) + 0.3f * std::sin(x * 17.0f));
      }
    }
    Place(0.705f, 0.37f, 0.29f, 0.31f);
    if (ImGui::Begin("Plot")) {
      if (ImPlot::BeginPlot("signal", ImVec2(-1.0f, -1.0f))) {
        ImPlot::SetupAxes("t", "value", ImPlotAxisFlags_AutoFit, ImPlotAxisFlags_AutoFit);
        ImPlot::PlotLine("20000 points", plot_.data(), static_cast<int>(plot_.size()), 0.001);
        ImPlot::EndPlot();
      }
    }
    ImGui::End();
  }

  void DrawGlass() {
    Place(0.24f, 0.56f, 0.52f, 0.27f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    if (ImGui::Begin("glass", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground)) {
      ImDrawList *list = ImGui::GetWindowDrawList();
      const ImVec2 min = ImGui::GetWindowPos();
      const ImVec2 size = ImGui::GetWindowSize();
      const ImVec2 max(min.x + size.x, min.y + size.y);
      const f32 rounding = 24.0f * options_.scale;
      if (options_.glass) {
        list->AddImageRounded(editor::kBackdropTexture, min, max, ImVec2(0.0f, 0.0f),
                              ImVec2(1.0f, 1.0f), IM_COL32(150, 170, 255, 255), rounding);
      } else {
        list->AddRectFilled(min, max, IM_COL32(40, 40, 70, 180), rounding);
      }
      list->AddRect(min, max, IM_COL32(255, 255, 255, 200), rounding, 2.0f);
      ImGui::SetCursorPos(ImVec2(rounding, rounding));
      ImGui::PushFont(semibold_, 22.0f);
      ImGui::TextUnformatted(options_.glass ? "Glass: kBackdropTexture, tinted blue"
                                            : "No glass: one UiLayer::All pass");
      ImGui::PopFont();
    }
    ImGui::End();
    ImGui::PopStyleVar();
  }

  void Count(const ImDrawData &draw_data) {
    stats_.empty += draw_data.TotalVtxCount == 0 ? 1u : 0u;
    stats_.max_vertices = std::max(stats_.max_vertices, draw_data.TotalVtxCount);
    for (const ImDrawList *list : draw_data.CmdLists)
      for (const ImDrawCmd &cmd : list->CmdBuffer)
        stats_.max_vertex_offset = std::max(stats_.max_vertex_offset, cmd.VtxOffset);
    if (draw_data.Textures == nullptr)
      return;
    for (const ImTextureData *texture : *draw_data.Textures) {
      stats_.textures_created += texture->Status == ImTextureStatus_WantCreate ? 1u : 0u;
      stats_.textures_updated += texture->Status == ImTextureStatus_WantUpdates ? 1u : 0u;
      stats_.textures_destroyed +=
          texture->Status == ImTextureStatus_WantDestroy && texture->UnusedFrames > 0 ? 1u : 0u;
    }
  }

  static void LogInput() {
    const ImGuiIO &io = ImGui::GetIO();
    for (int button = 0; button < ImGuiMouseButton_COUNT; ++button) {
      if (ImGui::IsMouseClicked(button) || ImGui::IsMouseReleased(button)) {
        std::printf("button %d %s at %.0f %.0f\n", button,
                    ImGui::IsMouseClicked(button) ? "down" : "up",
                    static_cast<double>(io.MousePos.x), static_cast<double>(io.MousePos.y));
      }
    }
    if (io.MouseWheel != 0.0f || io.MouseWheelH != 0.0f) {
      std::printf("wheel %.2f %.2f\n", static_cast<double>(io.MouseWheelH),
                  static_cast<double>(io.MouseWheel));
    }
    for (const ImWchar codepoint : io.InputQueueCharacters)
      std::printf("character U+%04X\n", static_cast<unsigned>(codepoint));
    for (int key = ImGuiKey_NamedKey_BEGIN; key < ImGuiKey_GamepadStart; ++key) {
      if (ImGui::IsKeyPressed(static_cast<ImGuiKey>(key), false))
        std::printf("key %s down, mods %#x\n", ImGui::GetKeyName(static_cast<ImGuiKey>(key)),
                    static_cast<unsigned>(io.KeyMods));
      if (ImGui::IsKeyReleased(static_cast<ImGuiKey>(key)))
        std::printf("key %s up\n", ImGui::GetKeyName(static_cast<ImGuiKey>(key)));
    }
    std::fflush(stdout);
  }

  // Returns true once every step has run.
  [[nodiscard]] bool RunWindowScript() {
    struct Step {
      const char *name;
      void (*run)(window::WindowHandle);
    };
    // Not constexpr: a function in a DLL has no address at compile time.
    static const std::array<Step, 6> kSteps{
        {{"resize to 1100x700",
          [](window::WindowHandle window) { window::SetSize(window, 1100u, 700u); }},
         {"minimize", window::Minimize},
         {"restore", window::Restore},
         {"maximize", window::Maximize},
         {"restore", window::Restore},
         {"done", [](window::WindowHandle) {}}}};
    const u64 now = platform::GetTimeNS();
    if (step_ < kSteps.size() && now >= next_step_ns_) {
      if (next_step_ns_ != 0u) {
        const Step &step = kSteps[step_++];
        std::printf("%s (drawn size until now %ux%u, skipped frames so far %llu)\n", step.name,
                    last_width_, last_height_, static_cast<unsigned long long>(stats_.skipped));
        step.run(window_);
      }
      next_step_ns_ = now + 1'000'000'000u;
    }
    return step_ == kSteps.size();
  }

  void Report() const {
    const auto n = [](u64 value) { return static_cast<unsigned long long>(value); };
    std::printf("frames %llu, skipped %llu, with zero vertices %llu\n", n(stats_.frames),
                n(stats_.skipped), n(stats_.empty));
    std::printf("textures: %llu creates, %llu updates, %llu destroys\n", n(stats_.textures_created),
                n(stats_.textures_updated), n(stats_.textures_destroyed));
    std::printf("callbacks %llu, max vertices %d, max VtxOffset %u, shader reloads %u\n",
                n(stats_.callbacks), stats_.max_vertices, stats_.max_vertex_offset,
                reloader_.TotalReloads());
    if (stats_.timed_frames > 1u) {
      const f64 seconds = static_cast<f64>(stats_.last_timed_ns - stats_.first_timed_ns) * 1e-9;
      const f64 count = static_cast<f64>(stats_.timed_frames);
      std::printf("after warmup: %llu frames, %.1f fps, Prepare+AddToGraph %.1f us mean, %.1f us "
                  "max, EndFrame %.1f us mean\n",
                  n(stats_.timed_frames), (count - 1.0) / seconds,
                  static_cast<f64>(stats_.ui_ns) * 1e-3 / count,
                  static_cast<f64>(stats_.worst_ui_ns) * 1e-3,
                  static_cast<f64>(stats_.end_frame_ns) * 1e-3 / count);
    }
  }

  Options options_{};
  Assets assets_{};
  std::unique_ptr<rhi::RhiDevice> device_{};
  gfx::RenderContext render_{};
  gfx::ShaderHotReloader reloader_{};
  editor::ImGuiPlatform platform_{};
  editor::ImGuiRenderer renderer_{};
  rhi::Format format_ = rhi::Format::UNKNOWN;
  window::WindowHandle window_{};
  std::vector<std::vector<u8>> font_data_{};
  ImFont *inter_ = nullptr;
  ImFont *semibold_ = nullptr;
  ImFont *mono_ = nullptr;
  std::vector<f32> plot_{};
  std::array<char, 128> input_{};
  Stats stats_{};
  u64 frame_ui_ns_ = 0u;
  u64 next_step_ns_ = 0u;
  size_t step_ = 0u;
  u32 last_width_ = 0u;
  u32 last_height_ = 0u;
};

} // namespace

int main(int argc, char **argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string_view argument = argv[i];
    if (argument == "--scale" && i + 1 < argc)
      options.scale = std::strtof(argv[++i], nullptr);
    else if (argument == "--gpu-validation")
      options.gpu_validation = true;
    else if (argument == "--animate-font")
      options.animate_font = true;
    else if (argument == "--no-glass")
      options.glass = false;
    else if (argument == "--srgb")
      options.srgb = true;
    else if (argument == "--no-vsync")
      options.vsync = false;
    else if (argument == "--window-script")
      options.window_script = true;
    else if (argument == "--input-log")
      options.input_log = true;
  }

  Check check(options);
  if (auto parsed = check.screenshot.ParseArgs(argc, argv); !parsed) {
    std::fprintf(stderr, "%s\n", parsed.error().message.c_str());
    return 1;
  }

  RuntimeHostConfig config;
  config.title = "UI render check";
  config.width = 1600u;
  config.height = 900u;
  config.fixed_frame_time = check.screenshot.Requested();
  config.app_config.app_name = "UiRenderCheck";

  RuntimeHostCallbacks callbacks;
  callbacks.on_init = [&check](RuntimeHost &host) { return check.Init(host); };
  callbacks.on_resize = [&check](RuntimeHost &, u32 width, u32 height) {
    check.Resize(width, height);
  };
  callbacks.on_render = [&check](RuntimeHost &host, const RuntimeFrameState &state) {
    check.Render(host, state);
  };
  callbacks.on_shutdown = [&check](RuntimeHost &host) { check.Shutdown(host); };

  RuntimeHost host;
  if (auto run = host.Run(config, std::move(callbacks), argc, argv); !run) {
    std::fprintf(stderr, "%s\n", run.error().message.c_str());
    return 1;
  }
  return host.ExitCode();
}
