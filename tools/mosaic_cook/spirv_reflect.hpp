#pragma once

#include <span>
#include <string>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::cook {

/* Produces the .spv.json sidecar text for a SPIR-V module: entry points, descriptor bindings and
 * push constants. Uniform-buffer and push-constant blocks carry "type_name" (the source struct
 * name) and "size", the number of bytes up to the end of the furthest member, without tail
 * padding. */
[[nodiscard]] Result<std::string> ReflectSpirv(std::span<const u8> spirv);

} /* namespace mosaic::cook */
