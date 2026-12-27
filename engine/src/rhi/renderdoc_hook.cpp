#include <mosaic/rhi/renderdoc_hook.hpp>

#include <cstring>

#if defined(_WIN32) || defined(_WIN64)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__) || defined(__APPLE__) || defined(__unix__)
#include <dlfcn.h>
#endif

namespace mosaic::rhi {

namespace {

constexpr int kRenderDocApiVersion160 = 10600;

using RenderDocGetApiFn = int (*)(int version, void **out_api_pointers);
using RenderDocStartFrameCaptFn = void (*)(void *device, void *wnd_handle);
using RenderDocIsFrameCapturingFn = u32 (*)();
using RenderDocEndFrameCaptFn = u32 (*)(void *device, void *wnd_handle);
using RenderDocDiscardFrameCaptFn = u32 (*)(void *device, void *wnd_handle);

/* Binary-compatible mirror of official RENDERDOC_API_1_6_0 function pointer
   table. Slot indices 0..26 match renderdoc_app.h (StartFrameCapture at 19,
   EndFrameCapture at 21). */
struct RenderDocApi16 {
  void *get_api_version;                             /* 0 */
  void *set_capture_option_u32;                      /* 1 */
  void *set_capture_option_f32;                      /* 2 */
  void *get_capture_option_u32;                      /* 3 */
  void *get_capture_option_f32;                      /* 4 */
  void *set_focus_toggle_keys;                       /* 5 */
  void *set_capture_keys;                            /* 6 */
  void *get_overlay_bits;                            /* 7 */
  void *mask_overlay_bits;                           /* 8 */
  void *remove_hooks;                                /* 9 */
  void *unload_crash_handler;                        /* 10 */
  void *set_capture_file_path_template;              /* 11 */
  void *get_capture_file_path_template;              /* 12 */
  void *get_num_captures;                            /* 13 */
  void *get_capture;                                 /* 14 */
  void *trigger_capture;                             /* 15 */
  void *is_target_control_connected;                 /* 16 */
  void *launch_replay_ui;                            /* 17 */
  void *set_active_window;                           /* 18 */
  RenderDocStartFrameCaptFn start_frame_capture;     /* 19 */
  RenderDocIsFrameCapturingFn is_frame_capturing;    /* 20 */
  RenderDocEndFrameCaptFn end_frame_capture;         /* 21 */
  void *trigger_multi_frame_capture;                 /* 22 */
  void *set_capture_file_comments;                   /* 23 */
  RenderDocDiscardFrameCaptFn discard_frame_capture; /* 24 */
  void *show_replay_ui;                              /* 25 */
  void *set_capture_title;                           /* 26 */
};

static_assert(sizeof(RenderDocApi16) == 27u * sizeof(void *),
              "RenderDocApi16 must match the 27-slot RENDERDOC_API_1_6_0 layout");

} /* namespace */

RenderDocHook RenderDocHook::TryAttach() noexcept {
  RenderDocGetApiFn get_api = nullptr;

#if defined(_WIN32) || defined(_WIN64)
  HMODULE mod = GetModuleHandleA("renderdoc.dll");
  if (mod == nullptr) {
    return {};
  }
  FARPROC sym = GetProcAddress(mod, "RENDERDOC_GetAPI");
  if (sym == nullptr) {
    return {};
  }
  std::memcpy(&get_api, &sym, sizeof(get_api));
#elif defined(__linux__) || defined(__APPLE__) || defined(__unix__)
#if defined(__APPLE__)
  const char *lib_name = "librenderdoc.dylib";
#else
  const char *lib_name = "librenderdoc.so";
#endif
  /* Keep the RTLD_NOLOAD handle pinned (do not dlclose) while retaining
   * RenderDoc API function pointers to avoid UAF during teardown. */
  void *mod = dlopen(lib_name, RTLD_NOW | RTLD_NOLOAD);
  if (mod == nullptr) {
    return {};
  }
  void *sym = dlsym(mod, "RENDERDOC_GetAPI");
  if (sym == nullptr) {
    return {};
  }
  std::memcpy(&get_api, &sym, sizeof(get_api));
#else
  return {};
#endif

  if (get_api == nullptr) {
    return {};
  }
  void *api_ptr = nullptr;
  if (get_api(kRenderDocApiVersion160, &api_ptr) != 1 || api_ptr == nullptr) {
    return {};
  }
  return RenderDocHook(api_ptr);
}

RenderDocHook RenderDocHook::AttachRawApi(void *api_1_6) noexcept { return RenderDocHook(api_1_6); }

bool RenderDocHook::IsAttached() const noexcept { return api_ != nullptr; }

bool RenderDocHook::BeginFrameCapture(void *device, void *window) noexcept {
  if (api_ == nullptr || capturing_) {
    return false;
  }
  const auto *api = static_cast<const RenderDocApi16 *>(api_);
  if (api->start_frame_capture == nullptr) {
    return false;
  }
  if (api->is_frame_capturing != nullptr && api->is_frame_capturing() != 0u) {
    return false;
  }
  api->start_frame_capture(device, window);
  capturing_ = true;
  return true;
}

bool RenderDocHook::EndFrameCapture(void *device, void *window) noexcept {
  if (api_ == nullptr || !capturing_) {
    return false;
  }
  const auto *api = static_cast<const RenderDocApi16 *>(api_);
  if (api->end_frame_capture == nullptr) {
    if (api->discard_frame_capture != nullptr) {
      (void)api->discard_frame_capture(device, window);
    }
    capturing_ = false;
    return false;
  }
  const u32 ok = api->end_frame_capture(device, window);
  capturing_ = false;
  if (ok != 0u) {
    ++capture_count_;
    return true;
  }
  if (api->discard_frame_capture != nullptr &&
      (api->is_frame_capturing == nullptr || api->is_frame_capturing() != 0u)) {
    (void)api->discard_frame_capture(device, window);
  }
  return false;
}

u64 RenderDocHook::CaptureCount() const noexcept { return capture_count_; }

} /* namespace mosaic::rhi */
