// Precompiled for every first-party C++ target when MOSAIC_PCH is ON. Standard library headers
// only: they rarely change, so editing engine code never rebuilds the PCH. Sources must still
// include what they use, because -DMOSAIC_PCH=OFF builds them without this header.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>
