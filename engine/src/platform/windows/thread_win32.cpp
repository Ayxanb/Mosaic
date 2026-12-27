#include "win_internal.hpp"

#if MOSAIC_WINDOWS_TU

#include <mosaic/platform/thread.hpp>

#include <algorithm>
#include <array>

namespace mosaic::platform {

namespace {

using SetThreadDescriptionFn = HRESULT(WINAPI *)(HANDLE, PCWSTR);

SetThreadDescriptionFn ResolveSetThreadDescription() noexcept {
  HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll");
  if (kernel32 != nullptr) {
    auto fn = reinterpret_cast<SetThreadDescriptionFn>(
        reinterpret_cast<void *>(GetProcAddress(kernel32, "SetThreadDescription")));
    if (fn != nullptr)
      return fn;
  }
  HMODULE kernelbase = GetModuleHandleW(L"KernelBase.dll");
  if (kernelbase != nullptr) {
    return reinterpret_cast<SetThreadDescriptionFn>(
        reinterpret_cast<void *>(GetProcAddress(kernelbase, "SetThreadDescription")));
  }
  return nullptr;
}

} /* namespace */

void SetCurrentThreadName(std::string_view name) noexcept {
  if (name.empty())
    return;

  /* Dynamic lookup keeps LLVM-MinGW and older Windows SDK import libraries
     link-clean while using SetThreadDescription on Windows 10 1607+. */
  static const SetThreadDescriptionFn s_set_thread_description = ResolveSetThreadDescription();
  if (s_set_thread_description == nullptr)
    return;

  std::array<wchar_t, 128> wide_name{};
  const int src_len = static_cast<int>(std::min<size_t>(name.size(), wide_name.size() - 1u));
  const int written = MultiByteToWideChar(CP_UTF8, 0, name.data(), src_len, wide_name.data(),
                                          static_cast<int>(wide_name.size() - 1u));
  if (written <= 0)
    return;

  wide_name[static_cast<size_t>(written)] = L'\0';
  (void)s_set_thread_description(GetCurrentThread(), wide_name.data());
}

bool SetCurrentThreadPriority(ThreadPriority prio) noexcept {
  int win_prio = THREAD_PRIORITY_NORMAL;
  switch (prio) {
  case ThreadPriority::Lowest:
    win_prio = THREAD_PRIORITY_LOWEST;
    break;
  case ThreadPriority::BelowNormal:
    win_prio = THREAD_PRIORITY_BELOW_NORMAL;
    break;
  case ThreadPriority::Normal:
    win_prio = THREAD_PRIORITY_NORMAL;
    break;
  case ThreadPriority::AboveNormal:
    win_prio = THREAD_PRIORITY_ABOVE_NORMAL;
    break;
  case ThreadPriority::Highest:
    win_prio = THREAD_PRIORITY_HIGHEST;
    break;
  }
  return SetThreadPriority(GetCurrentThread(), win_prio) != 0;
}

bool SetCurrentThreadAffinity(u64 core_mask) noexcept {
  if (core_mask == 0u)
    return false;
  const DWORD_PTR mask = static_cast<DWORD_PTR>(core_mask);
  if (mask == 0)
    return false;
  return SetThreadAffinityMask(GetCurrentThread(), mask) != 0;
}

} /* namespace mosaic::platform */

#endif
