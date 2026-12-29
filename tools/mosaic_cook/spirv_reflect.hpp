#pragma once

#include <span>
#include <string>
#include <string_view>

#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::cook {

/* Produces the .spv.json sidecar text for a SPIR-V module: entry points, descriptor bindings and
 * push constants. Uniform-buffer and push-constant blocks carry "type_name" (the source struct
 * name) and "size", the number of bytes up to the end of the furthest member, without tail
 * padding. A non-empty source_name is kept as "source": the .slang file name, from which shader
 * hot reload finds out what to compile again. */
[[nodiscard]] Result<std::string> ReflectSpirv(std::span<const u8> spirv,
                                               std::string_view source_name = {});

} /* namespace mosaic::cook */
