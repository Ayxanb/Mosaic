#include <mosaic/ui/layout.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <vector>

namespace mosaic::ui {

namespace {

constexpr u32 kMaxHierarchyWalk = 1024u;

[[nodiscard]] glm::vec2 AuthoredDesiredSize(const ecs::World &world, ecs::Entity c) noexcept {
  if (const auto *b = world.TryGet<ecs::UILayoutBoxComponent>(c);
      b && (b->desired_size.x > 0.0f || b->desired_size.y > 0.0f))
    return b->desired_size;
  if (const auto *btn = world.TryGet<ecs::ButtonComponent>(c))
    return btn->size_px;
  if (const auto *cb = world.TryGet<ecs::UICheckboxComponent>(c))
    return cb->size_px;
  if (const auto *sl = world.TryGet<ecs::UISliderComponent>(c))
    return sl->size_px;
  if (const auto *ti = world.TryGet<ecs::UITextInputComponent>(c))
    return ti->size_px;
  if (const auto *p = world.TryGet<ecs::PanelComponent>(c))
    return p->size_px;
  if (const auto *r = world.TryGet<ecs::UIRectComponent>(c))
    return r->size_px;
  if (const auto *t = world.TryGet<ecs::TextComponent>(c))
    return t->desired_size_px;
  return glm::vec2{0.0f};
}

[[nodiscard]] glm::vec2 ChildMeasuredOrDesired(const ecs::World &world, ecs::Entity c) noexcept {
  if (const auto *b = world.TryGet<ecs::UILayoutBoxComponent>(c);
      b && (b->measured_size.x > 0.0f || b->measured_size.y > 0.0f))
    return b->measured_size;
  return AuthoredDesiredSize(world, c);
}

void ApplyChildRect(ecs::World &world, ecs::Entity c, glm::vec2 pos, glm::vec2 sz) {
  if (!world.Has<ecs::UILayoutBoxComponent>(c))
    world.Add<ecs::UILayoutBoxComponent>(c);
  auto &box = world.Get<ecs::UILayoutBoxComponent>(c);
  box.computed_pos = pos;
  box.computed_size = sz;
  box.arranged = true;
}

struct ChildMeasureInfo {
  ecs::Entity entity = ecs::InvalidEntity;
  glm::vec2 desired{0.0f};
  ecs::UISlotComponent slot{};
};

std::vector<ChildMeasureInfo> CollectChildren(const ecs::World &world, ecs::Entity container) {
  std::vector<ChildMeasureInfo> children;
  const auto *node = world.TryGet<ecs::UINodeComponent>(container);
  if (!node)
    return children;
  for (ecs::Entity cur = node->first_child;
       cur != ecs::InvalidEntity && children.size() < kMaxHierarchyWalk;) {
    const auto *cn = world.TryGet<ecs::UINodeComponent>(cur);
    ChildMeasureInfo info{cur, ChildMeasuredOrDesired(world, cur), {}};
    if (const auto *s = world.TryGet<ecs::UISlotComponent>(cur))
      info.slot = *s;
    children.push_back(info);
    cur = cn ? cn->next_sibling : ecs::InvalidEntity;
  }
  return children;
}

void MeasureLinearContainer(ecs::World &world, ecs::Entity container, bool vertical, f32 spacing) {
  auto children = CollectChildren(world, container);
  f32 main_sum = 0.0f;
  f32 cross_max = 0.0f;
  for (size_t i = 0; i < children.size(); ++i) {
    const auto &c = children[i];
    const f32 pad_main =
        vertical ? (c.slot.padding.y + c.slot.padding.w) : (c.slot.padding.x + c.slot.padding.z);
    const f32 pad_cross =
        vertical ? (c.slot.padding.x + c.slot.padding.z) : (c.slot.padding.y + c.slot.padding.w);
    main_sum += (vertical ? c.desired.y : c.desired.x) + pad_main;
    if (i > 0u)
      main_sum += spacing;
    cross_max = std::max(cross_max, (vertical ? c.desired.x : c.desired.y) + pad_cross);
  }
  if (!world.Has<ecs::UILayoutBoxComponent>(container))
    world.Add<ecs::UILayoutBoxComponent>(container);
  auto &box = world.Get<ecs::UILayoutBoxComponent>(container);
  const glm::vec2 authored = AuthoredDesiredSize(world, container);
  const glm::vec2 content =
      vertical ? glm::vec2{cross_max, main_sum} : glm::vec2{main_sum, cross_max};
  box.measured_size.x = (authored.x > 0.0f) ? authored.x : content.x;
  box.measured_size.y = (authored.y > 0.0f) ? authored.y : content.y;
}

void MeasureGridContainer(ecs::World &world, ecs::Entity container,
                          const ecs::UIGridBoxComponent &grid) {
  auto children = CollectChildren(world, container);
  const u32 cols = std::max(1u, grid.columns);
  const u32 rows = children.empty() ? 0u : static_cast<u32>((children.size() + cols - 1u) / cols);
  f32 max_cell_w = 0.0f;
  f32 max_cell_h = 0.0f;
  for (const auto &c : children) {
    max_cell_w = std::max(max_cell_w, c.desired.x + c.slot.padding.x + c.slot.padding.z);
    max_cell_h = std::max(max_cell_h, c.desired.y + c.slot.padding.y + c.slot.padding.w);
  }
  const f32 total_w =
      (rows > 0u)
          ? (static_cast<f32>(cols) * max_cell_w + static_cast<f32>(cols - 1u) * grid.h_spacing)
          : 0.0f;
  const f32 total_h =
      (rows > 0u)
          ? (static_cast<f32>(rows) * max_cell_h + static_cast<f32>(rows - 1u) * grid.v_spacing)
          : 0.0f;
  if (!world.Has<ecs::UILayoutBoxComponent>(container))
    world.Add<ecs::UILayoutBoxComponent>(container);
  auto &box = world.Get<ecs::UILayoutBoxComponent>(container);
  const glm::vec2 authored = AuthoredDesiredSize(world, container);
  box.measured_size.x = (authored.x > 0.0f) ? authored.x : total_w;
  box.measured_size.y = (authored.y > 0.0f) ? authored.y : total_h;
}

void MeasureScrollContainer(ecs::World &world, ecs::Entity container,
                            ecs::UIScrollBoxComponent &scroll) {
  auto children = CollectChildren(world, container);
  f32 content_w = 0.0f;
  f32 content_h = 0.0f;
  for (const auto &c : children) {
    const f32 cw = c.desired.x + c.slot.padding.x + c.slot.padding.z;
    const f32 ch = c.desired.y + c.slot.padding.y + c.slot.padding.w;
    content_w = std::max(content_w, cw);
    content_h += ch;
  }
  scroll.content_size = {content_w, content_h};
  if (!world.Has<ecs::UILayoutBoxComponent>(container))
    world.Add<ecs::UILayoutBoxComponent>(container);
  auto &box = world.Get<ecs::UILayoutBoxComponent>(container);
  const glm::vec2 authored = AuthoredDesiredSize(world, container);
  box.measured_size.x = (authored.x > 0.0f) ? authored.x : content_w;
  box.measured_size.y = (authored.y > 0.0f) ? authored.y : content_h;
}

void ArrangeLinearContainer(ecs::World &world, ecs::Entity container, bool vertical, f32 spacing) {
  const auto *box = world.TryGet<ecs::UILayoutBoxComponent>(container);
  if (!box)
    return;
  auto children = CollectChildren(world, container);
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

void ArrangeGridContainer(ecs::World &world, ecs::Entity container,
                          const ecs::UIGridBoxComponent &grid) {
  const auto *box = world.TryGet<ecs::UILayoutBoxComponent>(container);
  if (!box)
    return;
  auto children = CollectChildren(world, container);
  if (children.empty())
    return;

  const u32 cols = std::max(1u, grid.columns);
  const u32 rows = static_cast<u32>((children.size() + cols - 1u) / cols);
  const f32 avail_w =
      std::max(0.0f, box->computed_size.x - static_cast<f32>(cols - 1u) * grid.h_spacing);
  const f32 avail_h =
      std::max(0.0f, box->computed_size.y - static_cast<f32>(rows - 1u) * grid.v_spacing);
  const f32 cell_w = avail_w / static_cast<f32>(cols);
  const f32 cell_h = avail_h / static_cast<f32>(rows);

  for (size_t i = 0; i < children.size(); ++i) {
    const u32 col = static_cast<u32>(i % cols);
    const u32 row = static_cast<u32>(i / cols);
    const auto &c = children[i];
    const f32 ox = box->computed_pos.x + static_cast<f32>(col) * (cell_w + grid.h_spacing);
    const f32 oy = box->computed_pos.y + static_cast<f32>(row) * (cell_h + grid.v_spacing);
    const f32 inner_w = std::max(0.0f, cell_w - c.slot.padding.x - c.slot.padding.z);
    const f32 inner_h = std::max(0.0f, cell_h - c.slot.padding.y - c.slot.padding.w);

    f32 w = inner_w;
    f32 h = inner_h;
    f32 px = ox + c.slot.padding.x;
    f32 py = oy + c.slot.padding.y;
    if (!grid.uniform_cells || c.slot.h_align != ecs::UIAlignment::Fill) {
      if (c.desired.x > 0.0f) {
        w = std::min(c.desired.x, inner_w);
        if (c.slot.h_align == ecs::UIAlignment::Center)
          px += 0.5f * (inner_w - w);
        else if (c.slot.h_align == ecs::UIAlignment::End)
          px += (inner_w - w);
      }
    }
    if (!grid.uniform_cells || c.slot.v_align != ecs::UIAlignment::Fill) {
      if (c.desired.y > 0.0f) {
        h = std::min(c.desired.y, inner_h);
        if (c.slot.v_align == ecs::UIAlignment::Center)
          py += 0.5f * (inner_h - h);
        else if (c.slot.v_align == ecs::UIAlignment::End)
          py += (inner_h - h);
      }
    }
    ApplyChildRect(world, c.entity, glm::vec2{px, py} + c.slot.local_offset, glm::vec2{w, h});
  }
}

void ArrangeScrollContainer(ecs::World &world, ecs::Entity container,
                            ecs::UIScrollBoxComponent &scroll) {
  const auto *box = world.TryGet<ecs::UILayoutBoxComponent>(container);
  if (!box)
    return;
  auto children = CollectChildren(world, container);

  f32 content_w = 0.0f;
  f32 content_h = 0.0f;
  for (const auto &c : children) {
    content_w = std::max(content_w, c.desired.x + c.slot.padding.x + c.slot.padding.z);
    content_h += c.desired.y + c.slot.padding.y + c.slot.padding.w;
  }
  scroll.content_size = {content_w, content_h};

  const f32 max_x = scroll.scroll_x ? std::max(0.0f, content_w - box->computed_size.x) : 0.0f;
  const f32 max_y = scroll.scroll_y ? std::max(0.0f, content_h - box->computed_size.y) : 0.0f;
  scroll.scroll_offset.x = std::clamp(scroll.scroll_offset.x, 0.0f, max_x);
  scroll.scroll_offset.y = std::clamp(scroll.scroll_offset.y, 0.0f, max_y);

  f32 cursor_y = box->computed_pos.y - scroll.scroll_offset.y;
  for (const auto &c : children) {
    const f32 px = box->computed_pos.x - scroll.scroll_offset.x + c.slot.padding.x;
    const f32 py = cursor_y + c.slot.padding.y;
    const f32 w = (c.slot.h_align == ecs::UIAlignment::Fill && !scroll.scroll_x)
                      ? std::max(0.0f, box->computed_size.x - c.slot.padding.x - c.slot.padding.z)
                      : c.desired.x;
    const f32 h = c.desired.y;
    ApplyChildRect(world, c.entity, glm::vec2{px, py} + c.slot.local_offset, glm::vec2{w, h});
    cursor_y += h + c.slot.padding.y + c.slot.padding.w;
  }
}

void AppendUtf8(std::string &out, u32 cp) {
  if (cp <= 0x7Fu) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0x10FFFFu) {
    out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

[[nodiscard]] u32 PrevUtf8Boundary(std::string_view s, u32 byte_pos) noexcept {
  if (byte_pos == 0u || s.empty())
    return 0u;
  u32 pos = std::min(byte_pos, static_cast<u32>(s.size())) - 1u;
  while (pos > 0u && (static_cast<u8>(s[pos]) & 0xC0u) == 0x80u)
    --pos;
  return pos;
}

[[nodiscard]] u32 NextUtf8Boundary(std::string_view s, u32 byte_pos) noexcept {
  const u32 n = static_cast<u32>(s.size());
  if (byte_pos >= n)
    return n;
  u32 pos = byte_pos + 1u;
  while (pos < n && (static_cast<u8>(s[pos]) & 0xC0u) == 0x80u)
    ++pos;
  return pos;
}

enum class ContainerKind : u8 { VBox, HBox, Grid, Scroll };

struct ContainerRef {
  ecs::Entity entity = ecs::InvalidEntity;
  u32 depth = 0u;
  ContainerKind kind = ContainerKind::VBox;
  f32 spacing = 0.0f;
};

std::vector<ContainerRef> CollectContainers(ecs::World &world) {
  std::vector<ContainerRef> containers;
  for (auto [e, n, vb] : world.View<ecs::UINodeComponent, ecs::UIVerticalBoxComponent>())
    containers.push_back(ContainerRef{e, n.depth, ContainerKind::VBox, vb.spacing});
  for (auto [e, n, hb] : world.View<ecs::UINodeComponent, ecs::UIHorizontalBoxComponent>())
    containers.push_back(ContainerRef{e, n.depth, ContainerKind::HBox, hb.spacing});
  for (auto [e, n, gb] : world.View<ecs::UINodeComponent, ecs::UIGridBoxComponent>()) {
    (void)gb;
    containers.push_back(ContainerRef{e, n.depth, ContainerKind::Grid, 0.0f});
  }
  for (auto [e, n, sb] : world.View<ecs::UINodeComponent, ecs::UIScrollBoxComponent>()) {
    (void)sb;
    containers.push_back(ContainerRef{e, n.depth, ContainerKind::Scroll, 0.0f});
  }
  return containers;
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
  if (const auto *cb = world.TryGet<ecs::UICheckboxComponent>(e)) {
    sz = cb->size_px;
    pos = AnchoredPos(cb->anchor, cb->pivot, cb->position, sz, glm::vec2{0.0f}, vp);
    return true;
  }
  if (const auto *sl = world.TryGet<ecs::UISliderComponent>(e)) {
    sz = sl->size_px;
    pos = AnchoredPos(sl->anchor, sl->pivot, sl->position, sz, glm::vec2{0.0f}, vp);
    return true;
  }
  if (const auto *ti = world.TryGet<ecs::UITextInputComponent>(e)) {
    sz = ti->size_px;
    pos = AnchoredPos(ti->anchor, ti->pivot, ti->position, sz, glm::vec2{0.0f}, vp);
    return true;
  }
  return false;
}

void MeasureUI(ecs::World &world, glm::vec2 viewport_px) {
  for (auto [entity, box] : world.View<ecs::UILayoutBoxComponent>()) {
    box.measured_size = AuthoredDesiredSize(world, entity);
  }
  for (auto [entity, cv, box] : world.View<ecs::UICanvasComponent, ecs::UILayoutBoxComponent>()) {
    (void)entity;
    box.measured_size =
        (cv.explicit_size.x > 0.0f && cv.explicit_size.y > 0.0f) ? cv.explicit_size : viewport_px;
  }

  auto containers = CollectContainers(world);
  std::stable_sort(containers.begin(), containers.end(),
                   [](const ContainerRef &a, const ContainerRef &b) { return a.depth > b.depth; });
  for (const auto &c : containers) {
    switch (c.kind) {
    case ContainerKind::VBox:
      MeasureLinearContainer(world, c.entity, true, c.spacing);
      break;
    case ContainerKind::HBox:
      MeasureLinearContainer(world, c.entity, false, c.spacing);
      break;
    case ContainerKind::Grid:
      if (const auto *gb = world.TryGet<ecs::UIGridBoxComponent>(c.entity))
        MeasureGridContainer(world, c.entity, *gb);
      break;
    case ContainerKind::Scroll:
      if (auto *sb = world.TryGet<ecs::UIScrollBoxComponent>(c.entity))
        MeasureScrollContainer(world, c.entity, *sb);
      break;
    }
  }
}

void ArrangeUI(ecs::World &world, glm::vec2 viewport_px) {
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
      box.computed_size = (box.measured_size.x > 0.0f || box.measured_size.y > 0.0f)
                              ? box.measured_size
                              : box.desired_size;
    }
  }

  auto containers = CollectContainers(world);
  std::stable_sort(containers.begin(), containers.end(),
                   [](const ContainerRef &a, const ContainerRef &b) { return a.depth < b.depth; });
  for (const auto &c : containers) {
    switch (c.kind) {
    case ContainerKind::VBox:
      ArrangeLinearContainer(world, c.entity, true, c.spacing);
      break;
    case ContainerKind::HBox:
      ArrangeLinearContainer(world, c.entity, false, c.spacing);
      break;
    case ContainerKind::Grid:
      if (const auto *gb = world.TryGet<ecs::UIGridBoxComponent>(c.entity))
        ArrangeGridContainer(world, c.entity, *gb);
      break;
    case ContainerKind::Scroll:
      if (auto *sb = world.TryGet<ecs::UIScrollBoxComponent>(c.entity))
        ArrangeScrollContainer(world, c.entity, *sb);
      break;
    }
  }
}

namespace {

/* The widget whose center is nearest along `direction`; sideways distance counts double. */
[[nodiscard]] ecs::Entity NearestFocusable(const ecs::World &world, glm::vec2 viewport_px,
                                           std::span<const ecs::Entity> focusables,
                                           ecs::Entity from, glm::vec2 direction) {
  const auto center = [&](ecs::Entity entity) {
    glm::vec2 pos{0.0f}, size{0.0f};
    (void)ResolveRect(world, entity, viewport_px, pos, size);
    return pos + size * 0.5f;
  };
  const glm::vec2 origin = center(from);
  ecs::Entity best = from;
  f32 best_score = std::numeric_limits<f32>::max();
  for (const ecs::Entity entity : focusables) {
    const glm::vec2 delta = center(entity) - origin;
    const f32 ahead = glm::dot(delta, direction);
    const f32 score = ahead + 2.0f * glm::length(delta - direction * ahead);
    if (ahead > 0.5f && score < best_score) {
      best = entity;
      best_score = score;
    }
  }
  return best;
}

} /* namespace */

UIFrameResult StepUI(ecs::World &world, const UIFrameInput &input) {
  MeasureUI(world, input.viewport_px);
  ArrangeUI(world, input.viewport_px);

  UIFrameResult result{};

  // 1. Wheel scrolling for hovered UIScrollBoxComponent containers.
  if (input.wheel_delta != 0 || input.hwheel_delta != 0) {
    bool any_scrolled = false;
    for (auto [entity, sb] : world.View<ecs::UIScrollBoxComponent>()) {
      glm::vec2 pos{0.0f}, sz{0.0f};
      if (!ResolveRect(world, entity, input.viewport_px, pos, sz))
        continue;
      if (!HitTestRect(input.mouse_px.x, input.mouse_px.y, pos.x, pos.y, sz.x, sz.y))
        continue;
      const f32 step = (sb.wheel_step_px > 0.0f) ? sb.wheel_step_px : input.scroll_step_px;
      if (sb.scroll_y && input.wheel_delta != 0 && step > 0.0f) {
        sb.scroll_offset.y -= static_cast<f32>(input.wheel_delta) * step;
        any_scrolled = true;
      }
      if (sb.scroll_x && input.hwheel_delta != 0 && step > 0.0f) {
        sb.scroll_offset.x += static_cast<f32>(input.hwheel_delta) * step;
        any_scrolled = true;
      }
      result.want_capture_mouse = true;
    }
    if (any_scrolled)
      ArrangeUI(world, input.viewport_px);
  }

  // 2. Focus management (click-to-focus + Tab / Shift+Tab traversal).
  struct FocusEntry {
    ecs::Entity entity = ecs::InvalidEntity;
    i32 tab_index = 0;
  };
  std::vector<FocusEntry> focusables;
  ecs::Entity current_focus = ecs::InvalidEntity;
  for (auto [entity, foc] : world.View<ecs::UIFocusableComponent>()) {
    if (!foc.enabled) {
      foc.focused = false;
      continue;
    }
    focusables.push_back(FocusEntry{entity, foc.tab_index});
    if (foc.focused && current_focus == ecs::InvalidEntity)
      current_focus = entity;
  }
  std::stable_sort(focusables.begin(), focusables.end(),
                   [](const FocusEntry &a, const FocusEntry &b) {
                     if (a.tab_index != b.tab_index)
                       return a.tab_index < b.tab_index;
                     return a.entity.index < b.entity.index;
                   });

  if (input.mouse_down && !focusables.empty()) {
    ecs::Entity clicked_focus = ecs::InvalidEntity;
    for (const auto &fe : focusables) {
      glm::vec2 pos{0.0f}, sz{0.0f};
      if (ResolveRect(world, fe.entity, input.viewport_px, pos, sz) &&
          HitTestRect(input.mouse_px.x, input.mouse_px.y, pos.x, pos.y, sz.x, sz.y)) {
        clicked_focus = fe.entity;
      }
    }
    if (clicked_focus != ecs::InvalidEntity)
      current_focus = clicked_focus;
  }

  for (const auto &ke : input.key_events) {
    if (ke.pressed && ke.key == input::Keys::Tab && !focusables.empty()) {
      size_t cur_idx = focusables.size();
      for (size_t i = 0; i < focusables.size(); ++i) {
        if (focusables[i].entity == current_focus) {
          cur_idx = i;
          break;
        }
      }
      if (cur_idx == focusables.size()) {
        current_focus = input.shift_held ? focusables.back().entity : focusables.front().entity;
      } else if (input.shift_held) {
        current_focus = focusables[(cur_idx + focusables.size() - 1u) % focusables.size()].entity;
      } else {
        current_focus = focusables[(cur_idx + 1u) % focusables.size()].entity;
      }
      result.want_capture_keyboard = true;
    }
  }

  auto key_triggered = [&](input::Keys k) -> bool {
    for (const auto &ke : input.key_events) {
      if (ke.pressed && ke.key == k)
        return true;
    }
    return false;
  };
  const bool activated = input.navigate == UINavigation::Activate ||
                         key_triggered(input::Keys::Enter) || key_triggered(input::Keys::Space);
  const bool go_left = input.navigate == UINavigation::Left || key_triggered(input::Keys::Left);
  const bool go_right = input.navigate == UINavigation::Right || key_triggered(input::Keys::Right);

  glm::vec2 direction{0.0f};
  if (input.navigate == UINavigation::Up || key_triggered(input::Keys::Up)) {
    direction.y = -1.0f;
  } else if (input.navigate == UINavigation::Down || key_triggered(input::Keys::Down)) {
    direction.y = 1.0f;
  } else if ((go_left || go_right) && !world.Has<ecs::UISliderComponent>(current_focus) &&
             !world.Has<ecs::UITextInputComponent>(current_focus)) {
    direction.x = go_left ? -1.0f : 1.0f;
  }
  if (direction != glm::vec2{0.0f} && !focusables.empty()) {
    if (current_focus == ecs::InvalidEntity) {
      current_focus = focusables.front().entity;
    } else {
      std::vector<ecs::Entity> targets;
      targets.reserve(focusables.size());
      for (const auto &fe : focusables)
        targets.push_back(fe.entity);
      current_focus = NearestFocusable(world, input.viewport_px, targets, current_focus, direction);
    }
    result.want_capture_keyboard = true;
  }

  for (const auto &fe : focusables) {
    if (auto *foc = world.TryGet<ecs::UIFocusableComponent>(fe.entity))
      foc->focused = (fe.entity == current_focus);
  }
  result.focused_entity = current_focus;

  // 3. Retained ButtonComponent.
  for (auto [entity, btn] : world.View<ecs::ButtonComponent>()) {
    if (!btn.active) {
      btn.hovered = btn.pressed = btn.was_down = false;
      continue;
    }
    glm::vec2 pos{0.0f}, sz{0.0f};
    if (!ResolveRect(world, entity, input.viewport_px, pos, sz)) {
      sz = btn.size_px;
      pos =
          AnchoredPos(btn.anchor, btn.pivot, btn.position, sz, glm::vec2{0.0f}, input.viewport_px);
    }
    btn.hovered = HitTestRect(input.mouse_px.x, input.mouse_px.y, pos.x, pos.y, sz.x, sz.y);
    if (btn.hovered || btn.pressed)
      result.want_capture_mouse = true;
    bool clicked = btn.pressed && !input.mouse_down && btn.hovered;
    btn.pressed = btn.hovered && input.mouse_down && (btn.pressed || !btn.was_down);
    btn.was_down = input.mouse_down;
    if (entity == current_focus && activated) {
      clicked = true;
      result.want_capture_keyboard = true;
    }
    if (clicked) {
      ++result.clicked_count;
      result.last_clicked = entity;
    }
  }

  // 4. Retained UICheckboxComponent.
  for (auto [entity, cb] : world.View<ecs::UICheckboxComponent>()) {
    if (!cb.active) {
      cb.hovered = cb.pressed = cb.was_down = false;
      continue;
    }
    glm::vec2 pos{0.0f}, sz{0.0f};
    if (!ResolveRect(world, entity, input.viewport_px, pos, sz)) {
      sz = cb.size_px;
      pos = AnchoredPos(cb.anchor, cb.pivot, cb.position, sz, glm::vec2{0.0f}, input.viewport_px);
    }
    cb.hovered = HitTestRect(input.mouse_px.x, input.mouse_px.y, pos.x, pos.y, sz.x, sz.y);
    if (cb.hovered || cb.pressed)
      result.want_capture_mouse = true;
    bool toggled = cb.pressed && !input.mouse_down && cb.hovered;
    cb.pressed = cb.hovered && input.mouse_down && (cb.pressed || !cb.was_down);
    cb.was_down = input.mouse_down;
    if (entity == current_focus && activated) {
      toggled = true;
      result.want_capture_keyboard = true;
    }
    if (toggled) {
      cb.checked = !cb.checked;
      ++result.toggled_count;
      result.last_toggled = entity;
    }
  }

  // 5. Retained UISliderComponent.
  for (auto [entity, sl] : world.View<ecs::UISliderComponent>()) {
    if (!sl.active) {
      sl.hovered = sl.dragging = sl.was_down = false;
      continue;
    }
    glm::vec2 pos{0.0f}, sz{0.0f};
    if (!ResolveRect(world, entity, input.viewport_px, pos, sz)) {
      sz = sl.size_px;
      pos = AnchoredPos(sl.anchor, sl.pivot, sl.position, sz, glm::vec2{0.0f}, input.viewport_px);
    }
    sl.hovered = HitTestRect(input.mouse_px.x, input.mouse_px.y, pos.x, pos.y, sz.x, sz.y);
    if (sl.hovered || sl.dragging)
      result.want_capture_mouse = true;
    if (sl.hovered && input.mouse_down && !sl.was_down)
      sl.dragging = true;
    if (!input.mouse_down)
      sl.dragging = false;
    sl.was_down = input.mouse_down;

    const f32 lo = std::min(sl.min_value, sl.max_value);
    const f32 hi = std::max(sl.min_value, sl.max_value);
    const f32 old_val = sl.value;
    f32 new_val = std::clamp(sl.value, lo, hi);

    if (sl.dragging && sz.x > 0.0f && hi > lo) {
      const f32 t = std::clamp((input.mouse_px.x - pos.x) / sz.x, 0.0f, 1.0f);
      new_val = lo + t * (hi - lo);
    }
    if (entity == current_focus && hi > lo) {
      const f32 delta = (sl.step > 0.0f) ? sl.step : (hi - lo) * 0.05f;
      if (go_right) {
        new_val = std::clamp(new_val + delta, lo, hi);
        result.want_capture_keyboard = true;
      }
      if (go_left) {
        new_val = std::clamp(new_val - delta, lo, hi);
        result.want_capture_keyboard = true;
      }
    }
    if (sl.step > 0.0f && hi > lo) {
      const f32 steps = std::round((new_val - lo) / sl.step);
      new_val = std::clamp(lo + steps * sl.step, lo, hi);
    }
    sl.value = new_val;
    if (std::fabs(sl.value - old_val) > 1e-6f) {
      ++result.slider_changed_count;
      result.last_slider_changed = entity;
    }
  }

  // 6. Retained UITextInputComponent (UTF-8 editing + IME pre-edit composition).
  for (auto [entity, ti] : world.View<ecs::UITextInputComponent>()) {
    ti.submitted = false;
    if (!ti.active) {
      ti.hovered = false;
      ti.composing = false;
      ti.composition_text.clear();
      continue;
    }
    glm::vec2 pos{0.0f}, sz{0.0f};
    if (!ResolveRect(world, entity, input.viewport_px, pos, sz)) {
      sz = ti.size_px;
      pos = AnchoredPos(ti.anchor, ti.pivot, ti.position, sz, glm::vec2{0.0f}, input.viewport_px);
    }
    ti.hovered = HitTestRect(input.mouse_px.x, input.mouse_px.y, pos.x, pos.y, sz.x, sz.y);
    if (ti.hovered)
      result.want_capture_mouse = true;

    ti.cursor_byte = std::min(ti.cursor_byte, static_cast<u32>(ti.text.size()));
    if (entity != current_focus) {
      ti.composing = false;
      ti.composition_text.clear();
      ti.composition_start = 0;
      ti.composition_length = 0;
      continue;
    }

    result.want_capture_keyboard = true;
    bool changed = false;

    if (input.composition && input.composition->active) {
      ti.composing = true;
      ti.composition_text = input.composition->text;
      ti.composition_start = input.composition->start;
      ti.composition_length = input.composition->length;
    } else {
      ti.composing = false;
      ti.composition_text.clear();
      ti.composition_start = 0;
      ti.composition_length = 0;
    }

    for (const auto &ke : input.key_events) {
      if (!ke.pressed)
        continue;
      switch (ke.key) {
      case input::Keys::Left:
        ti.cursor_byte = PrevUtf8Boundary(ti.text, ti.cursor_byte);
        break;
      case input::Keys::Right:
        ti.cursor_byte = NextUtf8Boundary(ti.text, ti.cursor_byte);
        break;
      case input::Keys::Home:
        ti.cursor_byte = 0u;
        break;
      case input::Keys::End:
        ti.cursor_byte = static_cast<u32>(ti.text.size());
        break;
      case input::Keys::Backspace:
        if (ti.cursor_byte > 0u) {
          const u32 prev = PrevUtf8Boundary(ti.text, ti.cursor_byte);
          ti.text.erase(prev, ti.cursor_byte - prev);
          ti.cursor_byte = prev;
          changed = true;
        }
        break;
      case input::Keys::Delete:
        if (ti.cursor_byte < ti.text.size()) {
          const u32 next = NextUtf8Boundary(ti.text, ti.cursor_byte);
          ti.text.erase(ti.cursor_byte, next - ti.cursor_byte);
          changed = true;
        }
        break;
      case input::Keys::Enter:
        ti.submitted = true;
        ++result.text_submitted_count;
        result.last_text_submitted = entity;
        break;
      default:
        break;
      }
    }

    for (u32 cp : input.text_codepoints) {
      if (cp < 0x20u || cp == 0x7Fu)
        continue;
      std::string encoded;
      AppendUtf8(encoded, cp);
      if (ti.max_bytes > 0u && ti.text.size() + encoded.size() > ti.max_bytes)
        continue;
      ti.text.insert(ti.cursor_byte, encoded);
      ti.cursor_byte += static_cast<u32>(encoded.size());
      changed = true;
    }

    if (changed) {
      ++result.text_changed_count;
      result.last_text_changed = entity;
    }
  }

  return result;
}

} /* namespace mosaic::ui */
