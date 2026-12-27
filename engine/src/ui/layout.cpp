#include <mosaic/ui/layout.hpp>

#include <algorithm>
#include <vector>

namespace mosaic::ui {

namespace {

constexpr u32 kMaxHierarchyWalk = 1024u;

[[nodiscard]] glm::vec2 ChildDesired(const ecs::World &world, ecs::Entity c) noexcept {
  if (const auto *b = world.TryGet<ecs::UILayoutBoxComponent>(c);
      b && (b->desired_size.x > 0.0f || b->desired_size.y > 0.0f))
    return b->desired_size;
  if (const auto *btn = world.TryGet<ecs::ButtonComponent>(c))
    return btn->size_px;
  if (const auto *p = world.TryGet<ecs::PanelComponent>(c))
    return p->size_px;
  if (const auto *r = world.TryGet<ecs::UIRectComponent>(c))
    return r->size_px;
  if (const auto *t = world.TryGet<ecs::TextComponent>(c))
    return t->desired_size_px;
  return glm::vec2{0.0f};
}

void ApplyChildRect(ecs::World &world, ecs::Entity c, glm::vec2 pos, glm::vec2 sz) {
  if (!world.Has<ecs::UILayoutBoxComponent>(c))
    world.Add<ecs::UILayoutBoxComponent>(c);
  auto &box = world.Get<ecs::UILayoutBoxComponent>(c);
  box.computed_pos = pos;
  box.computed_size = sz;
  box.arranged = true;
}

void LayoutContainer(ecs::World &world, ecs::Entity container, bool vertical, f32 spacing) {
  const auto *node = world.TryGet<ecs::UINodeComponent>(container);
  const auto *box = world.TryGet<ecs::UILayoutBoxComponent>(container);
  if (!node || !box)
    return;

  struct Child {
    ecs::Entity entity = ecs::InvalidEntity;
    glm::vec2 desired{0.0f};
    ecs::UISlotComponent slot{};
  };
  std::vector<Child> children;
  for (ecs::Entity cur = node->first_child;
       cur != ecs::InvalidEntity && children.size() < kMaxHierarchyWalk;) {
    const auto *cn = world.TryGet<ecs::UINodeComponent>(cur);
    Child info{cur, ChildDesired(world, cur), {}};
    if (const auto *s = world.TryGet<ecs::UISlotComponent>(cur))
      info.slot = *s;
    children.push_back(info);
    cur = cn ? cn->next_sibling : ecs::InvalidEntity;
  }
  if (children.empty())
    return;

  f32 fixed_main = (children.size() > 1u) ? spacing * static_cast<f32>(children.size() - 1u) : 0.0f;
  f32 fill_sum = 0.0f;
  for (const auto &c : children) {
    const f32 pad =
        vertical ? (c.slot.padding.y + c.slot.padding.w) : (c.slot.padding.x + c.slot.padding.z);
    const f32 w = vertical ? c.slot.fill_v : c.slot.fill_h;
    if (w > 0.0f) {
      fill_sum += w;
      fixed_main += pad;
    } else {
      fixed_main += (vertical ? c.desired.y : c.desired.x) + pad;
    }
  }

  const f32 main_avail = vertical ? box->computed_size.y : box->computed_size.x;
  const f32 cross_avail = vertical ? box->computed_size.x : box->computed_size.y;
  const f32 rem = std::max(0.0f, main_avail - fixed_main);
  f32 cursor = vertical ? box->computed_pos.y : box->computed_pos.x;
  const f32 cross_origin = vertical ? box->computed_pos.x : box->computed_pos.y;

  for (const auto &c : children) {
    const f32 pad_b = vertical ? c.slot.padding.y : c.slot.padding.x;
    const f32 pad_a = vertical ? c.slot.padding.w : c.slot.padding.z;
    const f32 pad_cb = vertical ? c.slot.padding.x : c.slot.padding.y;
    const f32 pad_ca = vertical ? c.slot.padding.z : c.slot.padding.w;
    const f32 w = vertical ? c.slot.fill_v : c.slot.fill_h;
    const f32 main_sz = (w > 0.0f && fill_sum > 0.0f) ? (rem * (w / fill_sum))
                                                      : (vertical ? c.desired.y : c.desired.x);

    const f32 max_cross = std::max(0.0f, cross_avail - pad_cb - pad_ca);
    const ecs::UIAlignment align = vertical ? c.slot.h_align : c.slot.v_align;
    const f32 want_cross = vertical ? c.desired.x : c.desired.y;
    f32 cross_sz = max_cross;
    f32 cross_pos = cross_origin + pad_cb;
    if (align != ecs::UIAlignment::Fill && want_cross > 0.0f) {
      cross_sz = std::min(want_cross, max_cross);
      if (align == ecs::UIAlignment::Center)
        cross_pos += 0.5f * (max_cross - cross_sz);
      else if (align == ecs::UIAlignment::End)
        cross_pos += (max_cross - cross_sz);
    }

    const f32 main_pos = cursor + pad_b;
    const glm::vec2 pos =
        (vertical ? glm::vec2{cross_pos, main_pos} : glm::vec2{main_pos, cross_pos}) +
        c.slot.local_offset;
    const glm::vec2 sz = vertical ? glm::vec2{cross_sz, main_sz} : glm::vec2{main_sz, cross_sz};
    ApplyChildRect(world, c.entity, pos, sz);
    cursor = main_pos + main_sz + pad_a + spacing;
  }
}

} /* namespace */

bool ResolveRect(const ecs::World &world, ecs::Entity e, glm::vec2 vp, glm::vec2 &pos,
                 glm::vec2 &sz) noexcept {
  if (e == ecs::InvalidEntity)
    return false;
  if (const auto *b = world.TryGet<ecs::UILayoutBoxComponent>(e);
      b && (b->arranged || (b->computed_size.x > 0.0f && b->computed_size.y > 0.0f))) {
    pos = b->computed_pos;
    sz = b->computed_size;
    return true;
  }
  if (const auto *p = world.TryGet<ecs::PanelComponent>(e)) {
    sz = p->size_px;
    pos = AnchoredPos(p->anchor, p->pivot, p->position, sz, glm::vec2{0.0f}, vp);
    return true;
  }
  if (const auto *r = world.TryGet<ecs::UIRectComponent>(e)) {
    sz = r->size_px;
    pos = AnchoredPos(r->anchor, r->pivot, r->offset_px, sz, glm::vec2{0.0f}, vp);
    return true;
  }
  if (const auto *btn = world.TryGet<ecs::ButtonComponent>(e)) {
    sz = btn->size_px;
    pos = AnchoredPos(btn->anchor, btn->pivot, btn->position, sz, glm::vec2{0.0f}, vp);
    return true;
  }
  return false;
}

UIUpdateResult UpdateUILayoutAndButtons(ecs::World &world, glm::vec2 viewport_px,
                                        glm::vec2 mouse_px, bool mouse_down) {
  for (auto [entity, box] : world.View<ecs::UILayoutBoxComponent>()) {
    (void)entity;
    box.arranged = false;
  }
  for (auto [entity, cv, box] : world.View<ecs::UICanvasComponent, ecs::UILayoutBoxComponent>()) {
    (void)entity;
    const glm::vec2 sz =
        (cv.explicit_size.x > 0.0f && cv.explicit_size.y > 0.0f) ? cv.explicit_size : viewport_px;
    box.computed_size = sz;
    box.computed_pos =
        AnchoredPos(cv.anchor, cv.pivot, cv.offset_px, sz, glm::vec2{0.0f}, viewport_px);
  }
  for (auto [entity, box] : world.View<ecs::UILayoutBoxComponent>()) {
    if (world.Has<ecs::UICanvasComponent>(entity))
      continue;
    if (const auto *n = world.TryGet<ecs::UINodeComponent>(entity);
        n && n->parent != ecs::InvalidEntity)
      continue;
    if (const auto *p = world.TryGet<ecs::PanelComponent>(entity)) {
      box.computed_size = p->size_px;
      box.computed_pos =
          AnchoredPos(p->anchor, p->pivot, p->position, p->size_px, glm::vec2{0.0f}, viewport_px);
    } else if (const auto *r = world.TryGet<ecs::UIRectComponent>(entity)) {
      box.computed_size = r->size_px;
      box.computed_pos =
          AnchoredPos(r->anchor, r->pivot, r->offset_px, r->size_px, glm::vec2{0.0f}, viewport_px);
    } else if (box.computed_size.x <= 0.0f && box.computed_size.y <= 0.0f) {
      box.computed_size = box.desired_size;
    }
  }

  struct Container {
    ecs::Entity entity = ecs::InvalidEntity;
    u32 depth = 0u;
    bool vertical = true;
    f32 spacing = 0.0f;
  };
  std::vector<Container> containers;
  for (auto [e, n, vb] : world.View<ecs::UINodeComponent, ecs::UIVerticalBoxComponent>())
    containers.push_back(Container{e, n.depth, true, vb.spacing});
  for (auto [e, n, hb] : world.View<ecs::UINodeComponent, ecs::UIHorizontalBoxComponent>())
    containers.push_back(Container{e, n.depth, false, hb.spacing});
  std::stable_sort(containers.begin(), containers.end(),
                   [](const Container &a, const Container &b) { return a.depth < b.depth; });
  for (const auto &c : containers)
    LayoutContainer(world, c.entity, c.vertical, c.spacing);

  UIUpdateResult result{};
  for (auto [entity, btn] : world.View<ecs::ButtonComponent>()) {
    if (!btn.active) {
      btn.hovered = btn.pressed = btn.was_down = false;
      continue;
    }
    glm::vec2 pos{0.0f}, sz{0.0f};
    if (!ResolveRect(world, entity, viewport_px, pos, sz)) {
      sz = btn.size_px;
      pos = AnchoredPos(btn.anchor, btn.pivot, btn.position, sz, glm::vec2{0.0f}, viewport_px);
    }
    btn.hovered = HitTestRect(mouse_px.x, mouse_px.y, pos.x, pos.y, sz.x, sz.y);
    const bool clicked = btn.pressed && !mouse_down && btn.hovered;
    btn.pressed = btn.hovered && mouse_down && (btn.pressed || !btn.was_down);
    btn.was_down = mouse_down;
    if (clicked) {
      ++result.clicked_count;
      result.last_clicked = entity;
    }
  }
  return result;
}

} /* namespace mosaic::ui */
