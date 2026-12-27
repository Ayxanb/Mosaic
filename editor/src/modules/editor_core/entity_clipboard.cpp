#include "modules/editor_core/entity_clipboard.hpp"

#include <algorithm>
#include <utility>

#include "modules/editor_core/scene_document.hpp"
#include "modules/editor_core/selection.hpp"

namespace mosaic::editor {

namespace {

[[nodiscard]] Error Invalid(std::string message) {
  return Error{ErrorCategory::InvalidArgument, std::move(message)};
}

[[nodiscard]] detail::Snapshot CloneSnapshot(const detail::Snapshot &src) {
  detail::Snapshot out;
  out.refs = src.refs;
  out.entities.reserve(src.entities.size());
  for (const detail::EntityData &entity : src.entities) {
    detail::EntityData copy;
    copy.self = entity.self;
    copy.hierarchy = entity.hierarchy;
    copy.components.reserve(entity.components.size());
    for (const detail::ComponentData &comp : entity.components) {
      detail::ComponentData comp_copy;
      comp_copy.type = comp.type;
      comp_copy.fields = comp.fields;
      comp_copy.json = comp.json.View().Clone();
      copy.components.push_back(std::move(comp_copy));
    }
    out.entities.push_back(std::move(copy));
  }
  out.inner = src.inner;
  out.outer = src.outer;
  out.relations = src.relations;
  out.back_refs = src.back_refs;
  return out;
}

class PasteEntities final : public EditCommand {
public:
  PasteEntities(EditContext ctx, detail::Snapshot snapshot, std::vector<u32> top_refs)
      : ctx_(ctx), snapshot_(std::move(snapshot)), top_refs_(std::move(top_refs)) {
    for (const detail::EntityData &entity : snapshot_.entities) {
      snapshot_.refs[entity.self] = EditId::None;
    }
  }

  std::string_view Label() const noexcept override { return "Paste"; }

  VoidResult Apply() override {
    if (snapshot_.entities.empty()) {
      return std::unexpected(Invalid("clipboard is empty"));
    }
    previous_.assign(ctx_.selection.Ids().begin(), ctx_.selection.Ids().end());

    ecs::World &world = ctx_.document.World();
    const ecs::Entity primary = ctx_.directory.Resolve(ctx_.selection.Primary());
    const ecs::Entity target_parent =
        world.IsValid(primary) ? detail::ParentOf(world, primary) : ecs::InvalidEntity;

    if (pasted_.empty()) {
      for (const detail::EntityData &entity : snapshot_.entities) {
        snapshot_.refs[entity.self] = EditId::None;
      }
      MOSAIC_TRY(detail::Restore(ctx_, snapshot_));
      for (const u32 ref : top_refs_) {
        pasted_.push_back(snapshot_.refs[ref]);
      }
    } else {
      MOSAIC_TRY(detail::Restore(ctx_, snapshot_));
    }

    if (target_parent.IsValid()) {
      std::vector<ecs::Entity> children = detail::ChildrenOf(world, target_parent);
      for (const EditId id : pasted_) {
        const ecs::Entity entity = ctx_.directory.Resolve(id);
        if (entity.IsValid()) {
          std::erase(children, entity);
          children.push_back(entity);
        }
      }
      detail::OrderChildren(world, target_parent, children);
    }
    ctx_.selection.Set(pasted_);
    return {};
  }

  VoidResult Revert() override {
    ecs::World &world = ctx_.document.World();
    for (const EditId id : pasted_) {
      if (!world.IsValid(ctx_.directory.Resolve(id))) {
        return std::unexpected(Invalid("pasted entity no longer exists"));
      }
    }
    detail::Destroy(ctx_, snapshot_);
    ctx_.selection.Set(previous_);
    return {};
  }

private:
  EditContext ctx_;
  detail::Snapshot snapshot_{};
  std::vector<u32> top_refs_{};
  std::vector<EditId> pasted_{};
  std::vector<EditId> previous_{};
};

} // namespace

VoidResult EntityClipboard::Copy(const EditContext &ctx, std::span<const EditId> ids) {
  MOSAIC_TRY_ASSIGN(const auto top, detail::TopLevel(ctx, ids));
  MOSAIC_TRY_ASSIGN(detail::Snapshot captured, detail::Capture(ctx, top, detail::Scope::Copy));
  std::vector<u32> refs;
  refs.reserve(top.size());
  for (const ecs::Entity entity : top) {
    refs.push_back(captured.Ref(ctx.directory.IdOf(entity)));
  }
  snapshot_ = std::move(captured);
  top_refs_ = std::move(refs);
  return {};
}

std::unique_ptr<EditCommand> MakePasteEntities(EditContext ctx, const EntityClipboard &clipboard) {
  const detail::Snapshot *snap = clipboard.Snapshot();
  if (snap == nullptr) {
    return std::make_unique<PasteEntities>(ctx, detail::Snapshot{}, std::vector<u32>{});
  }
  const auto top = clipboard.TopRefs();
  return std::make_unique<PasteEntities>(ctx, CloneSnapshot(*snap),
                                         std::vector<u32>(top.begin(), top.end()));
}

} // namespace mosaic::editor
