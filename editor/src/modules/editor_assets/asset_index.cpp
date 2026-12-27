#include "modules/editor_assets/asset_index.hpp"

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace mosaic::editor {

namespace {

[[nodiscard]] constexpr char Lower(char c) noexcept {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
}

[[nodiscard]] VoidResult Mount(Assets &assets, const ProjectPack &pack, i32 priority) {
  const PackManifest &m = pack.manifest;
  return pack.is_zip ? assets.MountZip(m.id, pack.path, priority, m.mount_prefix)
                     : assets.MountDirectory(m.id, pack.path, priority, m.mount_prefix);
}

[[nodiscard]] std::string Slashes(std::string_view path) {
  std::string out(path);
  std::ranges::replace(out, '\\', '/');
  return out;
}

[[nodiscard]] std::string Prefixed(const ProjectPack &pack, std::string_view path) {
  const std::string &prefix = pack.manifest.mount_prefix;
  return prefix.empty() ? std::string(path) : prefix + "/" + std::string(path);
}

void AddRows(std::span<const AssetNode> tree, u32 node, u32 depth,
             const std::unordered_set<std::string> &open, const std::vector<u8> *shown,
             std::vector<AssetRow> &rows) {
  for (const u32 child : tree[node].children) {
    if (shown != nullptr && (*shown)[child] == 0u) {
      continue;
    }
    rows.push_back({.node = child, .depth = depth});
    if (tree[child].file == kNoFile && (shown != nullptr || open.contains(tree[child].path))) {
      AddRows(tree, child, depth + 1u, open, shown, rows);
    }
  }
}

void AddPassing(std::span<const AssetNode> tree, u32 node, const std::vector<u8> &passes,
                std::vector<u32> &out) {
  for (const u32 child : tree[node].children) {
    if (tree[child].file == kNoFile) {
      AddPassing(tree, child, passes, out);
    } else if (passes[tree[child].file] != 0u) {
      out.push_back(child);
    }
  }
}

} // namespace

AssetMark MarkOf(const AssetFile &file) noexcept {
  if (file.packs.size() < 2u) {
    return AssetMark::None;
  }
  // The engine merges JSON documents of several packs; of anything else the last one replaces.
  return EqualsIgnoringCase(AssetExtension(file.path), "json") ? AssetMark::Patched
                                                               : AssetMark::Overridden;
}

Result<AssetIndex> ScanAssets(std::vector<ProjectPack> packs) {
  std::vector<std::pair<std::string, u32>> found;
  for (u32 i = 0u; i < packs.size(); ++i) {
    MOSAIC_TRY_ASSIGN(std::vector<std::string> paths, ListPackFiles(packs[i]));
    for (std::string &path : paths) {
      found.emplace_back(std::move(path), i);
    }
  }
  std::ranges::sort(found);

  AssetIndex index{.packs = std::move(packs)};
  for (auto &[path, pack] : found) {
    if (index.files.empty() || index.files.back().path != path) {
      const AssetKind kind = KindOfPath(path);
      index.files.push_back({.path = std::move(path), .kind = kind});
    }
    index.files.back().packs.push_back(pack);
  }
  return index;
}

Result<std::shared_ptr<const Assets>> MountPacks(std::span<const ProjectPack> packs) {
  auto assets = std::make_shared<Assets>();
  i32 priority = 0;
  for (const ProjectPack &pack : packs) {
    MOSAIC_TRY(Mount(*assets, pack, priority++));
  }
  return std::shared_ptr<const Assets>(std::move(assets));
}

const AssetFile *FindFile(const AssetIndex &index, std::string_view path) noexcept {
  const auto found = std::ranges::lower_bound(index.files, path, {}, &AssetFile::path);
  return found != index.files.end() && found->path == path ? &*found : nullptr;
}

std::string DiskPath(const ProjectPack &pack, std::string_view virtual_path) {
  if (pack.is_zip) {
    return {};
  }
  if (const std::string &prefix = pack.manifest.mount_prefix; !prefix.empty()) {
    virtual_path.remove_prefix(prefix.size() + 1u);
  }
  return pack.path + "/" + std::string(virtual_path);
}

std::string VirtualPathOf(std::span<const ProjectPack> packs, std::string_view relative) {
  const auto base = std::ranges::find(packs, true, &ProjectPack::is_base);
  const std::string path = Slashes(relative);
  if (path == "*") {
    return path;
  }
  if (base == packs.end() || path.empty() || path.starts_with('.') || path.contains("/.")) {
    return {};
  }
  if (!path.starts_with("mods/")) {
    return Prefixed(*base, path);
  }
  // mods/<directory or .zip>/...
  const std::string mod = Slashes(base->path) + "/" + path.substr(0u, path.find('/', 5u));
  const auto pack =
      std::ranges::find_if(packs, [&](const ProjectPack &p) { return Slashes(p.path) == mod; });
  if (pack == packs.end()) {
    return {};
  }
  if (pack->is_zip) {
    return "*";
  }
  const size_t slash = path.find('/', 5u);
  return slash == std::string::npos ? std::string{} : Prefixed(*pack, path.substr(slash + 1u));
}

std::vector<u8> FilterFiles(const AssetIndex &index, std::string_view query, u32 kinds) {
  std::string wanted;
  for (const char c : query) {
    if (c != ' ') {
      wanted.push_back(Lower(c));
    }
  }
  std::vector<u8> passes(index.files.size(), 0u);
  for (size_t i = 0u; i < index.files.size(); ++i) {
    const AssetFile &file = index.files[i];
    if (kinds != 0u && (kinds & (1u << static_cast<u32>(file.kind))) == 0u) {
      continue;
    }
    // Bare pointers: this runs over every character of the project's paths for each key typed.
    const char *next = wanted.c_str();
    const char *at = file.path.c_str();
    while (*next != '\0' && *at != '\0') {
      next += Lower(*at) == *next ? 1 : 0;
      ++at;
    }
    passes[i] = *next == '\0' ? 1u : 0u;
  }
  return passes;
}

std::vector<AssetNode> BuildTree(const AssetIndex &index) {
  std::vector<AssetNode> tree(1u);
  std::unordered_map<std::string_view, u32> directories;
  for (u32 i = 0u; i < index.files.size(); ++i) {
    const std::string_view path = index.files[i].path;
    u32 parent = 0u;
    for (size_t slash = path.find('/'); slash != std::string_view::npos;
         slash = path.find('/', slash + 1u)) {
      const std::string_view directory = path.substr(0u, slash);
      const auto [entry, added] = directories.emplace(directory, static_cast<u32>(tree.size()));
      if (added) {
        tree[parent].children.push_back(entry->second);
        tree.push_back({.path = std::string(directory), .parent = parent});
      }
      parent = entry->second;
    }
    tree[parent].children.push_back(static_cast<u32>(tree.size()));
    tree.push_back({.path = std::string(path), .file = i, .parent = parent});
  }
  for (AssetNode &node : tree) {
    std::ranges::sort(node.children, [&](u32 a, u32 b) {
      const bool a_file = tree[a].file != kNoFile;
      const bool b_file = tree[b].file != kNoFile;
      return a_file != b_file ? b_file : tree[a].Name() < tree[b].Name();
    });
  }
  return tree;
}

u32 FindNode(std::span<const AssetNode> tree, std::string_view path) noexcept {
  u32 node = 0u;
  while (!tree.empty() && tree[node].path != path) {
    const auto child = std::ranges::find_if(tree[node].children, [&](u32 c) {
      const std::string_view prefix = tree[c].path;
      return path.starts_with(prefix) &&
             (path.size() == prefix.size() || path[prefix.size()] == '/');
    });
    if (child == tree[node].children.end()) {
      return 0u;
    }
    node = *child;
  }
  return node;
}

std::vector<AssetRow> TreeRows(std::span<const AssetNode> tree,
                               const std::unordered_set<std::string> &open,
                               const std::vector<u8> *passes) {
  std::vector<u8> shown;
  if (passes != nullptr) {
    shown.assign(tree.size(), 0u);
    // A child always comes after its parent.
    for (size_t i = tree.size(); i-- > 1u;) {
      if (tree[i].file != kNoFile) {
        shown[i] = (*passes)[tree[i].file];
      }
      shown[tree[i].parent] |= shown[i];
    }
  }
  std::vector<AssetRow> rows;
  if (!tree.empty()) {
    AddRows(tree, 0u, 0u, open, passes != nullptr ? &shown : nullptr, rows);
  }
  return rows;
}

std::vector<u32> GridNodes(std::span<const AssetNode> tree, u32 directory,
                           const std::vector<u8> *passes) {
  std::vector<u32> nodes;
  if (directory >= tree.size()) {
    return nodes;
  }
  if (passes == nullptr) {
    return tree[directory].children;
  }
  AddPassing(tree, directory, *passes, nodes);
  return nodes;
}

} // namespace mosaic::editor
