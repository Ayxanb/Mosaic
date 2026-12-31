#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/base/error.hpp>

#include "modules/editor_core/asset_drag.hpp"
#include "modules/editor_core/project.hpp"

namespace mosaic::editor {

struct AssetFile {
  std::string path{}; ///< Virtual path.
  AssetKind kind = AssetKind::Other;
  std::vector<u32> packs{}; ///< Into AssetIndex::packs, lowest first; the last one wins.
};

/// What it means that several packs have a file.
enum class AssetMark : u8 { None, Overridden, Patched };

[[nodiscard]] AssetMark MarkOf(const AssetFile &file) noexcept;

/// The files of a project at one moment. Nothing in it changes afterwards, so jobs may share it.
struct AssetIndex {
  std::vector<ProjectPack> packs{}; ///< In mount order.
  std::vector<AssetFile> files{};   ///< Sorted by path.
};

/// Walks the packs for their files: the same ones that ProjectManager::Files lists, with the packs
/// that have each. Takes copies of the packs, so it may run on a job while the project changes.
[[nodiscard]] Result<AssetIndex> ScanAssets(std::vector<ProjectPack> packs);

/// Mounts `packs` as ProjectManager does, later ones above earlier ones.
[[nodiscard]] VoidResult MountPacks(Assets &assets, std::span<const ProjectPack> packs);
[[nodiscard]] Result<std::shared_ptr<const Assets>> MountPacks(std::span<const ProjectPack> packs);

/// The file of a virtual path; null when the index has none.
[[nodiscard]] const AssetFile *FindFile(const AssetIndex &index, std::string_view path) noexcept;

/// UTF-8 path of the file that `pack` holds as `virtual_path`; empty for a pack in a .zip.
[[nodiscard]] std::string DiskPath(const ProjectPack &pack, std::string_view virtual_path);

/// The virtual path of the file at `relative`, a path below the project's directory with either
/// separator, as a file watcher reports it. Empty for what no listing shows, "*" for what may
/// change any number of files, such as a mod in a .zip.
[[nodiscard]] std::string VirtualPathOf(std::span<const ProjectPack> packs,
                                        std::string_view relative);

/// One flag per file: whether it passes. `query` matches a path that has its characters in order,
/// in any case and skipping spaces. `kinds` is a mask of 1 << AssetKind; 0 passes every kind.
[[nodiscard]] std::vector<u8> FilterFiles(const AssetIndex &index, std::string_view query,
                                          u32 kinds);

inline constexpr u32 kNoFile = ~0u;

struct AssetNode {
  std::string path{};          ///< Virtual path of the directory or file; empty for the root.
  u32 file = kNoFile;          ///< Into AssetIndex::files; kNoFile for a directory.
  u32 parent = 0u;             ///< The root is its own parent.
  std::vector<u32> children{}; ///< Directories first, each kind sorted by name.

  [[nodiscard]] std::string_view Name() const noexcept {
    return std::string_view(path).substr(path.rfind('/') + 1u);
  }
};

/// The directories and files of an index. Node 0 is the root.
[[nodiscard]] std::vector<AssetNode> BuildTree(const AssetIndex &index);

/// The node of a directory or file; 0, the root, when there is none.
[[nodiscard]] u32 FindNode(std::span<const AssetNode> tree, std::string_view path) noexcept;

struct AssetRow {
  u32 node = 0u;
  u32 depth = 0u;
};

/// The lines of the tree below the root, with the children of the directories in `open`. With
/// `passes`, as FilterFiles gives it, only the files that pass and the directories above them, all
/// open.
[[nodiscard]] std::vector<AssetRow> TreeRows(std::span<const AssetNode> tree,
                                             const std::unordered_set<std::string> &open,
                                             const std::vector<u8> *passes = nullptr);

/// The cells of the grid for a directory: its children, or with `passes` every file below it that
/// passes.
[[nodiscard]] std::vector<u32> GridNodes(std::span<const AssetNode> tree, u32 directory,
                                         const std::vector<u8> *passes = nullptr);

} // namespace mosaic::editor
