#include <mosaic/gfx_2d/renderer_2d.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string_view>
#include <utility>
#include <vector>

#include <mosaic/ecs/components_core.hpp>

namespace mosaic::gfx_2d {

namespace {

constexpr u32 kMaxHierarchyWalk = 1024u;

[[nodiscard]] glm::vec2 AnchoredPos(glm::vec2 anchor, glm::vec2 pivot, glm::vec2 offset,
                                    glm::vec2 size, glm::vec2 parent_pos,
                                    glm::vec2 parent_size) noexcept {
  return parent_pos + anchor * parent_size + offset - pivot * size;
}

[[nodiscard]] f32 RandSignedUnit(u32 &state) noexcept {
  if (state == 0u)
    state = 0x2545F491u;
  u32 x = state;
  x ^= x << 13u;
  x ^= x >> 17u;
  x ^= x << 5u;
  state = x;
  return (static_cast<f32>(x & 0x00FFFFFFu) / 16777215.0f) * 2.0f - 1.0f;
}

[[nodiscard]] bool ResolveRect(const ecs::World &world, ecs::Entity e, glm::vec2 vp, glm::vec2 &pos,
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

bool PushClip(const ecs::World &world, gfx::HudRenderer &hud, ecs::Entity clip_to, glm::vec2 vp) {
  glm::vec2 cp{0.0f}, cs{0.0f};
  if (!ResolveRect(world, clip_to, vp, cp, cs) || cs.x <= 0.0f || cs.y <= 0.0f)
    return false;
  hud.PushScissor(static_cast<i32>(std::floor(cp.x)), static_cast<i32>(std::floor(cp.y)),
                  static_cast<u32>(std::max(0.0f, std::ceil(cs.x))),
                  static_cast<u32>(std::max(0.0f, std::ceil(cs.y))));
  return true;
}

[[nodiscard]] glm::vec2 WorldToScreen(const Scene2DDesc &desc, glm::vec2 world) noexcept {
  if (!desc.camera)
    return world;
  return (world - desc.camera->center) * desc.camera->zoom + 0.5f * desc.viewport_px;
}

/* A world-space rectangle under its entity's scale and Z rotation, both about its center. */
struct Placement {
  glm::vec2 centre{0.0f};
  glm::vec2 half{0.0f};
  glm::vec2 scale{1.0f};
  f32 cos_angle = 1.0f;
  f32 sin_angle = 0.0f;

  /* Screen corners of a sub-rectangle given relative to the unscaled origin. */
  [[nodiscard]] std::array<glm::vec2, 4> Corners(glm::vec2 offset, glm::vec2 size,
                                                 const Scene2DDesc &desc) const noexcept {
    std::array<glm::vec2, 4> out{offset, offset + glm::vec2{size.x, 0.0f}, offset + size,
                                 offset + glm::vec2{0.0f, size.y}};
    for (glm::vec2 &p : out) {
      const glm::vec2 local = (p - half) * scale;
      p = WorldToScreen(desc, centre + glm::vec2{local.x * cos_angle - local.y * sin_angle,
                                                 local.x * sin_angle + local.y * cos_angle});
    }
    return out;
  }

  /* The inverse of Corners: a screen point relative to the unscaled origin. */
  [[nodiscard]] glm::vec2 Local(glm::vec2 screen, const Scene2DDesc &desc) const noexcept {
    const glm::vec2 world =
        desc.camera ? (screen - 0.5f * desc.viewport_px) / desc.camera->zoom + desc.camera->center
                    : screen;
    const glm::vec2 d = world - centre;
    return glm::vec2{d.x * cos_angle + d.y * sin_angle, d.y * cos_angle - d.x * sin_angle} / scale +
           half;
  }
};

[[nodiscard]] Placement MapPlacement(const ecs::World &world, ecs::Entity e, glm::vec2 origin,
                                     glm::vec2 size) noexcept {
  Placement place{.centre = origin + 0.5f * size, .half = 0.5f * size};
  if (const auto *xf = world.TryGet<ecs::TransformComponent>(e)) {
    place.scale = {xf->scale.x, xf->scale.y};
    const f32 angle = 2.0f * std::atan2(xf->rotation.z, xf->rotation.w);
    place.cos_angle = std::cos(angle);
    place.sin_angle = std::sin(angle);
  }
  return place;
}

[[nodiscard]] Texture2DRef ResolveTexture(const Scene2DDesc &desc, rhi::BindlessSlot slot,
                                          const assets::AssetRef &path) {
  if (slot.IsValid())
    return {.slot = static_cast<u32>(slot)};
  if (path.IsValid() && desc.resolve_texture)
    return desc.resolve_texture(path);
  return {};
}

/* The TTF atlas when one is uploaded, else the 5x7 bitmap font. */
struct TextStyle {
  const gfx::HudFontAtlas *atlas = nullptr;
  f32 scale = 1.0f;

  [[nodiscard]] glm::vec2 Measure(std::string_view text) const noexcept {
    if (atlas)
      return gfx::HudRenderer::MeasureTextTtf(*atlas, text, scale);
    return {static_cast<f32>(text.size()) * 6.0f * scale, 7.0f * scale};
  }

  void Draw(gfx::HudRenderer &hud, glm::vec2 at, std::string_view text,
            const glm::vec4 &color) const {
    if (atlas)
      hud.DrawTextTtf(*atlas, at.x, at.y, text, color, scale);
    else
      hud.DrawText(at.x, at.y, scale, text, color);
  }
};

[[nodiscard]] TextStyle StyleText(const Scene2DDesc &desc, const assets::AssetRef &font_path,
                                  f32 font_size) {
  const gfx::HudFontAtlas *atlas = nullptr;
  if (font_path.IsValid() && desc.resolve_font)
    atlas = desc.resolve_font(font_path);
  if (!atlas || !atlas->IsUploaded())
    atlas = desc.font_atlas;
  if (atlas && atlas->IsUploaded() && atlas->pixel_height > 0.0f)
    return {atlas, font_size / atlas->pixel_height};
  return {nullptr, std::max(1.0f, font_size / 8.0f)};
}

} /* namespace */

void StepSpriteAnimations(ecs::World &world, f32 dt) {
  if (dt < 0.0f)
    return;
  for (auto [entity, anim, sp] :
       world.View<ecs::SpriteAnimationComponent, ecs::SpriteComponent>()) {
    (void)entity;
    if (anim.columns <= 0 || anim.rows <= 0 || anim.frame_count <= 0)
      continue;
    const i32 start = std::clamp(anim.start_frame, 0, anim.frame_count - 1);
    const i32 end = (anim.end_frame < 0) ? (anim.frame_count - 1)
                                         : std::clamp(anim.end_frame, start, anim.frame_count - 1);
    const i32 span = end - start + 1;
    anim.current_frame = std::clamp(anim.current_frame, start, end);

    if (anim.playing && anim.fps > 0.0f && dt > 0.0f) {
      const f32 fdt = 1.0f / anim.fps;
      anim.timer += dt;
      if (anim.timer >= fdt) {
        const i32 steps = static_cast<i32>(anim.timer / fdt);
        anim.timer -= static_cast<f32>(steps) * fdt;
        const i32 rel = (anim.current_frame - start) + steps;
        if (anim.loop) {
          anim.current_frame = start + (rel % span);
        } else if (rel >= span - 1) {
          anim.current_frame = end;
          anim.playing = false;
          anim.timer = 0.0f;
        } else {
          anim.current_frame = start + rel;
        }
      }
    }

    const f32 ic = 1.0f / static_cast<f32>(anim.columns);
    const f32 ir = 1.0f / static_cast<f32>(anim.rows);
    const i32 col = anim.current_frame % anim.columns;
    const i32 row = anim.current_frame / anim.columns;
    f32 u0 = static_cast<f32>(col) * ic, u1 = static_cast<f32>(col + 1) * ic;
    f32 v0 = static_cast<f32>(row) * ir, v1 = static_cast<f32>(row + 1) * ir;
    if (anim.flip_x)
      std::swap(u0, u1);
    if (anim.flip_y)
      std::swap(v0, v1);
    sp.uv_min = {u0, v0};
    sp.uv_max = {u1, v1};
  }
}

void StepParticles2D(ecs::World &world, f32 dt) {
  if (dt <= 0.0f)
    return;
  for (auto [entity, em] : world.View<ecs::ParticleEmitterComponent>()) {
    for (size_t i = 0u; i < em.particles.size();) {
      auto &p = em.particles[i];
      p.age += dt;
      if (p.age >= p.life) {
        p = em.particles.back();
        em.particles.pop_back();
        continue;
      }
      p.velocity += em.gravity * dt;
      p.position += p.velocity * dt;
      ++i;
    }
    if (em.particles.size() > em.max_particles)
      em.particles.resize(em.max_particles);
    if (!em.playing || em.spawn_rate <= 0.0f || em.max_particles == 0u)
      continue;

    glm::vec3 origin{0.0f};
    if (em.world_space) {
      if (const auto *xf = world.TryGet<ecs::TransformComponent>(entity))
        origin = xf->position;
    }
    em.spawn_accum += em.spawn_rate * dt;
    while (em.spawn_accum >= 1.0f && em.particles.size() < em.max_particles) {
      em.spawn_accum -= 1.0f;
      const f32 life = std::max(0.01f, em.lifetime + RandSignedUnit(em.rng) * em.lifetime_variance);
      const glm::vec3 jit{RandSignedUnit(em.rng), RandSignedUnit(em.rng), RandSignedUnit(em.rng)};
      em.particles.push_back(
          ecs::Particle{origin, em.velocity + jit * em.velocity_spread, 0.0f, life});
    }
    if (em.particles.size() >= em.max_particles)
      em.spawn_accum = std::min(em.spawn_accum, 1.0f);
  }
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
    btn.hovered = gfx::HudRenderer::HitTestRect(mouse_px.x, mouse_px.y, pos.x, pos.y, sz.x, sz.y);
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

u32 SubmitScene2D(const ecs::World &world, gfx::HudRenderer &hud, const Scene2DDesc &desc) {
  const glm::vec2 viewport_px = desc.viewport_px;
  const u32 sampler = desc.default_sampler_slot;
  enum class Kind : u8 { Tilemap, Sprite, Panel, UIRect, Button, Text, Particles };
  struct Item {
    i32 layer = 0;
    Kind kind = Kind::Sprite;
    u32 idx = 0u;
    ecs::Entity entity = ecs::InvalidEntity;
  };
  std::vector<Item> items;
  for (auto [e, c] : world.View<const ecs::TilemapComponent>())
    items.push_back({c.layer, Kind::Tilemap, e.index, e});
  for (auto [e, c] : world.View<const ecs::SpriteComponent>())
    items.push_back({c.layer, Kind::Sprite, e.index, e});
  for (auto [e, c] : world.View<const ecs::PanelComponent>())
    items.push_back({c.layer, Kind::Panel, e.index, e});
  for (auto [e, c] : world.View<const ecs::UIRectComponent>())
    items.push_back({c.layer, Kind::UIRect, e.index, e});
  for (auto [e, c] : world.View<const ecs::ButtonComponent>())
    items.push_back({c.layer, Kind::Button, e.index, e});
  for (auto [e, c] : world.View<const ecs::TextComponent>())
    items.push_back({c.layer, Kind::Text, e.index, e});
  for (auto [e, c] : world.View<const ecs::ParticleEmitterComponent>()) {
    if (!c.particles.empty())
      items.push_back({0, Kind::Particles, e.index, e});
  }
  std::stable_sort(items.begin(), items.end(), [](const Item &a, const Item &b) {
    if (a.layer != b.layer)
      return a.layer < b.layer;
    if (a.kind != b.kind)
      return static_cast<u8>(a.kind) < static_cast<u8>(b.kind);
    return a.idx < b.idx;
  });

  u32 submitted = 0u;
  for (const auto &it : items) {
    switch (it.kind) {
    case Kind::Tilemap: {
      const auto *tm = world.TryGet<ecs::TilemapComponent>(it.entity);
      if (!tm || tm->grid_w <= 0 || tm->grid_h <= 0 || tm->columns <= 0 || tm->rows <= 0 ||
          !(tm->tile_size_px.x > 0.0f && tm->tile_size_px.y > 0.0f))
        break;
      const f32 ic = 1.0f / static_cast<f32>(tm->columns);
      const f32 ir = 1.0f / static_cast<f32>(tm->rows);
      const Texture2DRef tex = ResolveTexture(desc, tm->tex_slot, tm->tileset_path);
      const Placement place = MapPlacement(
          world, it.entity, tm->world_offset * tm->pixels_per_unit,
          tm->tile_size_px * glm::vec2{static_cast<f32>(tm->grid_w), static_cast<f32>(tm->grid_h)});
      /* Only the tiles under the viewport's bounding box in tile space; all without a viewport. */
      const glm::vec2 grid{static_cast<f32>(tm->grid_w), static_cast<f32>(tm->grid_h)};
      glm::vec2 lo{0.0f}, hi = grid;
      if (viewport_px.x > 0.0f && viewport_px.y > 0.0f) {
        lo = glm::vec2{std::numeric_limits<f32>::max()};
        hi = -lo;
        for (const glm::vec2 corner : {glm::vec2{0.0f}, glm::vec2{viewport_px.x, 0.0f},
                                       glm::vec2{0.0f, viewport_px.y}, viewport_px}) {
          const glm::vec2 tile = place.Local(corner, desc) / tm->tile_size_px;
          lo = glm::min(lo, tile);
          hi = glm::max(hi, tile);
        }
        lo = glm::clamp(glm::floor(lo), glm::vec2{0.0f}, grid);
        hi = glm::clamp(glm::ceil(hi), glm::vec2{0.0f}, grid);
      }
      for (i32 y = static_cast<i32>(lo.y); y < static_cast<i32>(hi.y); ++y) {
        for (i32 x = static_cast<i32>(lo.x); x < static_cast<i32>(hi.x); ++x) {
          const size_t k =
              static_cast<size_t>(y) * static_cast<size_t>(tm->grid_w) + static_cast<size_t>(x);
          if (k >= tm->tiles.size() || tm->tiles[k] < 0)
            continue;
          const auto corners =
              place.Corners(tm->tile_size_px * glm::vec2{static_cast<f32>(x), static_cast<f32>(y)},
                            tm->tile_size_px, desc);
          if (tex.slot != 0u) {
            const i32 c = tm->tiles[k] % tm->columns, r = tm->tiles[k] / tm->columns;
            hud.DrawQuad(corners, glm::vec4{1.0f}, tex.slot, sampler,
                         {static_cast<f32>(c) * ic, static_cast<f32>(r) * ir},
                         {static_cast<f32>(c + 1) * ic, static_cast<f32>(r + 1) * ir});
          } else {
            hud.DrawQuad(corners, glm::vec4{1.0f});
          }
        }
      }
      ++submitted;
      break;
    }
    case Kind::Sprite: {
      const auto *sp = world.TryGet<ecs::SpriteComponent>(it.entity);
      if (!sp)
        break;
      glm::vec2 pos{0.0f};
      if (const auto *xf = world.TryGet<ecs::TransformComponent>(it.entity))
        pos = {xf->position.x, xf->position.y};
      const Placement place = MapPlacement(world, it.entity, pos, sp->size);
      Scene2DDesc view = desc;
      if (sp->screen_space)
        view.camera.reset();
      const auto corners = place.Corners({0.0f, 0.0f}, sp->size, view);
      const Texture2DRef tex = ResolveTexture(desc, sp->tex_slot, sp->texture_path);
      hud.DrawQuad(corners, sp->color, tex.slot, sampler, sp->uv_min, sp->uv_max);
      ++submitted;
      break;
    }
    case Kind::Panel: {
      const auto *p = world.TryGet<ecs::PanelComponent>(it.entity);
      if (!p)
        break;
      glm::vec2 pos{0.0f}, sz{0.0f};
      if (!ResolveRect(world, it.entity, viewport_px, pos, sz)) {
        sz = p->size_px;
        pos = AnchoredPos(p->anchor, p->pivot, p->position, sz, glm::vec2{0.0f}, viewport_px);
      }
      const Texture2DRef tex = ResolveTexture(desc, p->tex_slot, p->texture_path);
      const glm::vec2 tex_px =
          tex.width != 0u && tex.height != 0u
              ? glm::vec2{static_cast<f32>(tex.width), static_cast<f32>(tex.height)}
              : p->tex_size_px;
      if (tex.slot != 0u && p->nine_slice > 0.0f && tex_px.x > 0.0f && tex_px.y > 0.0f)
        hud.DrawNineSlice(pos.x, pos.y, sz.x, sz.y, p->nine_slice, p->nine_slice, p->nine_slice,
                          p->nine_slice, tex.slot, sampler, tex_px.x, tex_px.y, p->bg_color);
      else if (tex.slot != 0u)
        hud.DrawTexturedRect(pos.x, pos.y, sz.x, sz.y, tex.slot, sampler, p->bg_color);
      else
        hud.DrawRect(pos.x, pos.y, sz.x, sz.y, p->bg_color);
      if (p->border > 0.0f)
        hud.DrawRectOutline(pos.x, pos.y, sz.x, sz.y, p->border, p->border_color);
      ++submitted;
      break;
    }
    case Kind::UIRect: {
      const auto *r = world.TryGet<ecs::UIRectComponent>(it.entity);
      if (!r)
        break;
      glm::vec2 pos{0.0f}, sz{0.0f};
      if (!ResolveRect(world, it.entity, viewport_px, pos, sz)) {
        sz = r->size_px;
        pos = AnchoredPos(r->anchor, r->pivot, r->offset_px, sz, glm::vec2{0.0f}, viewport_px);
      }
      const f32 fill = std::clamp(r->fill, 0.0f, 1.0f);
      const f32 w = sz.x * fill;
      if (w <= 0.0f || sz.y <= 0.0f)
        break;
      const bool clipped = PushClip(world, hud, r->clip_to, viewport_px);
      const Texture2DRef tex = ResolveTexture(desc, r->tex_slot, r->texture_path);
      if (tex.slot != 0u)
        hud.DrawTexturedRect(pos.x, pos.y, w, sz.y, tex.slot, sampler, r->color, {0.0f, 0.0f},
                             {fill, 1.0f});
      else
        hud.DrawRect(pos.x, pos.y, w, sz.y, r->color);
      if (clipped)
        hud.PopScissor();
      ++submitted;
      break;
    }
    case Kind::Button: {
      const auto *btn = world.TryGet<ecs::ButtonComponent>(it.entity);
      if (!btn || !btn->active)
        break;
      glm::vec2 pos{0.0f}, sz{0.0f};
      if (!ResolveRect(world, it.entity, viewport_px, pos, sz)) {
        sz = btn->size_px;
        pos = AnchoredPos(btn->anchor, btn->pivot, btn->position, sz, glm::vec2{0.0f}, viewport_px);
      }
      const glm::vec4 col =
          btn->pressed ? btn->press_color : (btn->hovered ? btn->hover_color : btn->normal_color);
      hud.DrawRect(pos.x, pos.y, sz.x, sz.y, col);
      if (!btn->text.empty()) {
        const TextStyle style = StyleText(desc, btn->font_path, btn->font_size);
        const glm::vec2 extent = style.Measure(btn->text);
        const glm::vec2 at = pos + 0.5f * glm::max(sz - extent, glm::vec2{0.0f});
        style.Draw(hud, at, btn->text, glm::vec4{1.0f});
      }
      ++submitted;
      break;
    }
    case Kind::Text: {
      const auto *t = world.TryGet<ecs::TextComponent>(it.entity);
      if (!t || t->text.empty())
        break;
      const TextStyle style = StyleText(desc, t->font_path, t->font_size);
      glm::vec2 pos{0.0f}, box_sz{0.0f};
      const auto *box = world.TryGet<ecs::UILayoutBoxComponent>(it.entity);
      if (box && box->arranged) {
        pos = box->computed_pos;
      } else {
        box_sz = (t->desired_size_px.x > 0.0f && t->desired_size_px.y > 0.0f)
                     ? t->desired_size_px
                     : style.Measure(t->text);
        pos = AnchoredPos(t->anchor, t->pivot, t->position, box_sz, glm::vec2{0.0f}, viewport_px);
      }
      const bool clipped = PushClip(world, hud, t->clip_to, viewport_px);
      for (i32 k = 0; t->outline > 0.0f && k < 9; ++k) {
        if (k != 4) /* The eight offsets around the text. */
          style.Draw(hud, pos + t->outline * glm::vec2{k % 3 - 1, k / 3 - 1}, t->text,
                     t->outline_color);
      }
      style.Draw(hud, pos, t->text, t->color);
      if (clipped)
        hud.PopScissor();
      ++submitted;
      break;
    }
    case Kind::Particles: {
      const auto *em = world.TryGet<ecs::ParticleEmitterComponent>(it.entity);
      if (!em)
        break;
      glm::vec2 base{0.0f};
      if (!em->world_space) {
        if (const auto *xf = world.TryGet<ecs::TransformComponent>(it.entity))
          base = {xf->position.x, xf->position.y};
      }
      const Texture2DRef tex = ResolveTexture(desc, em->tex_slot, em->texture_path);
      hud.SetBlend(em->additive ? gfx::HudBlend::Additive : gfx::HudBlend::Alpha);
      for (const auto &p : em->particles) {
        const f32 u = std::clamp(p.age / std::max(p.life, 1e-4f), 0.0f, 1.0f);
        const f32 sz = std::max(0.0f, em->size_over_life.Evaluate(u));
        const f32 alpha = std::clamp(em->alpha_over_life.Evaluate(u), 0.0f, 1.0f);
        if (sz <= 0.0f || alpha <= 0.0f)
          continue;
        const glm::vec4 col{em->color.x, em->color.y, em->color.z, alpha};
        const glm::vec2 centre = WorldToScreen(desc, base + glm::vec2{p.position.x, p.position.y});
        const f32 side = sz * (desc.camera ? desc.camera->zoom : 1.0f);
        const f32 px = centre.x - 0.5f * side;
        const f32 py = centre.y - 0.5f * side;
        if (tex.slot != 0u)
          hud.DrawTexturedRect(px, py, side, side, tex.slot, sampler, col);
        else
          hud.DrawRect(px, py, side, side, col);
      }
      hud.SetBlend(gfx::HudBlend::Alpha);
      ++submitted;
      break;
    }
    }
  }
  return submitted;
}

} /* namespace mosaic::gfx_2d */
