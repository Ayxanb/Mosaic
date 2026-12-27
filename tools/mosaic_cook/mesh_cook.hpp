#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <mosaic/assets/mesh_loader.hpp>
#include <mosaic/base/error.hpp>

namespace mosaic::cook {

/* Writes a binary glTF 2.0 document that assets::LoadMesh reads back as `mesh`; the same input
 * gives the same bytes. Differences from the input: a default material follows the last one,
 * colour factors are clamped to [0, 1], textures without a decoded image are dropped, unweighted
 * vertices of a skinned mesh are bound to the first joint and animation keys are cut to
 * [0, duration]. A mesh without vertices writes only its skeleton and clips, which
 * assets::LoadAnimationClips reads. Fails when the skeleton cannot be expressed as one node tree
 * listed parent first. */
[[nodiscard]] Result<std::vector<u8>> EncodeGlb(const assets::LoadedMesh &mesh);

/* The cook-mesh subcommand, given the arguments after its name. Returns the success message.
 * Fails with UnsupportedFormat when built without MOSAIC_ENABLE_IMPORTERS. */
[[nodiscard]] Result<std::string> RunCookMesh(std::span<const std::string_view> args);

} /* namespace mosaic::cook */
