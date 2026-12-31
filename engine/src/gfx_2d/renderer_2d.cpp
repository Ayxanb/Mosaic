#include <mosaic/gfx_2d/renderer_2d.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <mosaic/ecs/components_core.hpp>

namespace mosaic::gfx_2d {

namespace {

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

constexpr u32 kMaxClipWalk = 64u;

void IntersectClipRect(bool &has_clip, glm::vec2 &lo, glm::vec2 &hi, glm::vec2 cp,
                       glm::vec2 cs) noexcept {
  const glm::vec2 r_hi = cp + glm::max(cs, glm::vec2{0.0f});
  if (!has_clip) {
    has_clip = true;
    lo = cp;
    hi = r_hi;
    return;
  }
  lo = glm::max(lo, cp);
  hi = glm::min(hi, r_hi);
}

bool PushWidgetClip(const ecs::World &world, gfx::HudRenderer &hud, ecs::Entity entity,
                    ecs::Entity explicit_clip_to, glm::vec2 vp) {
  bool has_clip = false;
  glm::vec2 lo{0.0f}, hi{0.0f};

  if (explicit_clip_to != ecs::InvalidEntity) {
    glm::vec2 cp{0.0f}, cs{0.0f};
    if (ui::ResolveRect(world, explicit_clip_to, vp, cp, cs) && cs.x > 0.0f && cs.y > 0.0f) {
      IntersectClipRect(has_clip, lo, hi, cp, cs);
    }
  }

  const auto *node = world.TryGet<ecs::UINodeComponent>(entity);
  ecs::Entity cur = node ? node->parent : ecs::InvalidEntity;
  for (u32 steps = 0u; cur != ecs::InvalidEntity && steps < kMaxClipWalk; ++steps) {
    if (world.TryGet<ecs::UIScrollBoxComponent>(cur) != nullptr) {
      glm::vec2 cp{0.0f}, cs{0.0f};
      if (ui::ResolveRect(world, cur, vp, cp, cs) && cs.x > 0.0f && cs.y > 0.0f) {
        IntersectClipRect(has_clip, lo, hi, cp, cs);
      }
    }
    const auto *parent_node = world.TryGet<ecs::UINodeComponent>(cur);
    cur = parent_node ? parent_node->parent : ecs::InvalidEntity;
  }

  if (!has_clip) {
    return false;
  }
  const f32 w = std::max(0.0f, hi.x - lo.x);
  const f32 h = std::max(0.0f, hi.y - lo.y);
  hud.PushScissor(static_cast<i32>(std::floor(lo.x)), static_cast<i32>(std::floor(lo.y)),
                  static_cast<u32>(std::ceil(w)), static_cast<u32>(std::ceil(h)));
  return true;
}

[[nodiscard]] glm::vec4 ModulateStateColor(const glm::vec4 &c, bool hovered,
                                           bool pressed) noexcept {
  if (c.a <= 0.0f) {
    return c;
  }
  if (pressed) {
    return {c.r * 0.82f, c.g * 0.82f, c.b * 0.82f, c.a};
  }
  if (hovered) {
    return {std::min(1.0f, c.r * 1.12f), std::min(1.0f, c.g * 1.12f), std::min(1.0f, c.b * 1.12f),
            c.a};
  }
  return c;
}

void DrawFocusRingIfFocused(const ecs::World &world, gfx::HudRenderer &hud, ecs::Entity entity,
                            glm::vec2 pos, glm::vec2 sz, const glm::vec4 &accent) {
  if (accent.a <= 0.0f || sz.x <= 0.0f || sz.y <= 0.0f) {
    return;
  }
  const auto *focus = world.TryGet<ecs::UIFocusableComponent>(entity);
  if (focus && focus->enabled && focus->focused) {
    hud.DrawRectOutline(pos.x, pos.y, sz.x, sz.y, 1.0f, accent);
  }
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

[[nodiscard]] Texture2DRef ResolveTextureSlot(const Scene2DDesc &desc, u32 slot,
                                              const assets::AssetRef &path) {
  if (slot != 0u)
    return {.slot = slot};
  if (path.IsValid() && desc.resolve_texture)
    return desc.resolve_texture(path);
  return {};
}

/* Paged Unicode FontAtlas or legacy HudFontAtlas when available, else the 5x7 bitmap font. */
struct TextStyle {
  const gfx::HudFontAtlas *atlas = nullptr;
  gfx::FontAtlas *unicode = nullptr;
  f32 scale = 1.0f;
  gfx::text::TextLayoutConfig layout_cfg{};

  [[nodiscard]] glm::vec2 Measure(std::string_view text) const {
    if (unicode) {
      const gfx::text::TextLayout layout = gfx::text::LayoutText(*unicode, text, layout_cfg);
      return {layout.width, std::max(layout.height, layout.line_height)};
    }
    if (atlas)
      return gfx::HudRenderer::MeasureTextTtf(*atlas, text, scale);
    return {static_cast<f32>(text.size()) * 6.0f * scale, 7.0f * scale};
  }

  [[nodiscard]] f32 LineHeight() const noexcept {
    if (unicode) {
      return unicode->Metrics(layout_cfg.pixel_size, layout_cfg.dpi_scale).line_height;
    }
    if (atlas && atlas->line_height > 0.0f) {
      return atlas->line_height * scale;
    }
    return 7.0f * scale;
  }

  [[nodiscard]] f32 MeasurePrefixX(std::string_view text, u32 byte_offset) const {
    const u32 clamped = std::min<u32>(byte_offset, static_cast<u32>(text.size()));
    if (unicode) {
      const gfx::text::TextLayout layout = gfx::text::LayoutText(*unicode, text, layout_cfg);
      return gfx::text::CaretForByteOffset(layout, clamped).x;
    }
    return Measure(text.substr(0u, clamped)).x;
  }

  void Draw(gfx::HudRenderer &hud, glm::vec2 at, std::string_view text,
            const glm::vec4 &color) const {
    if (unicode) {
      hud.DrawUnicodeText(*unicode, at.x, at.y, text, color, layout_cfg);
    } else if (atlas) {
      hud.DrawTextTtf(*atlas, at.x, at.y, text, color, scale);
    } else {
      hud.DrawText(at.x, at.y, scale, text, color);
    }
  }
};

[[nodiscard]] TextStyle StyleText(const Scene2DDesc &desc, const assets::AssetRef &font_path,
                                  f32 font_size) {
  const f32 eff_size = (font_size > 0.0f) ? font_size : 16.0f;
  gfx::FontAtlas *named = nullptr;
  if (font_path.IsValid() && desc.resolve_unicode_font)
    named = desc.resolve_unicode_font(font_path);
  const gfx::HudFontAtlas *resolved = nullptr;
  if (named == nullptr && font_path.IsValid() && desc.resolve_font)
    resolved = desc.resolve_font(font_path);
  if (resolved && resolved->IsUploaded() && resolved->pixel_height > 0.0f)
    return {.atlas = resolved, .scale = eff_size / resolved->pixel_height};
  if (named == nullptr) {
    named = desc.unicode_font;
  }
  if (named != nullptr) {
    gfx::text::TextLayoutConfig cfg{};
    cfg.pixel_size = eff_size;
    cfg.dpi_scale = (desc.dpi_scale > 0.0f) ? desc.dpi_scale : 1.0f;
    return {.unicode = named, .layout_cfg = cfg};
  }
  if (desc.font_atlas && desc.font_atlas->IsUploaded() && desc.font_atlas->pixel_height > 0.0f)
    return {.atlas = desc.font_atlas, .scale = eff_size / desc.font_atlas->pixel_height};
  return {.scale = std::max(1.0f, eff_size / 8.0f)};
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

u32 SubmitScene2D(const ecs::World &world, gfx::HudRenderer &hud, const Scene2DDesc &desc) {
  const glm::vec2 viewport_px = desc.viewport_px;
  const u32 sampler = desc.default_sampler_slot;
  enum class Kind : u8 {
    Tilemap,
    Sprite,
    Panel,
    UIRect,
    Button,
    Checkbox,
    Slider,
    TextInput,
    Text,
    Particles
  };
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
  for (auto [e, c] : world.View<const ecs::UICheckboxComponent>())
    items.push_back({c.layer, Kind::Checkbox, e.index, e});
  for (auto [e, c] : world.View<const ecs::UISliderComponent>())
    items.push_back({c.layer, Kind::Slider, e.index, e});
  for (auto [e, c] : world.View<const ecs::UITextInputComponent>())
    items.push_back({c.layer, Kind::TextInput, e.index, e});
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
      if (!ui::ResolveRect(world, it.entity, viewport_px, pos, sz)) {
        sz = p->size_px;
        pos = ui::AnchoredPos(p->anchor, p->pivot, p->position, sz, glm::vec2{0.0f}, viewport_px);
      }
      const bool clipped = PushWidgetClip(world, hud, it.entity, ecs::InvalidEntity, viewport_px);
      const Texture2DRef tex = ResolveTextureSlot(desc, p->tex_slot, p->texture_path);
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
      if (clipped)
        hud.PopScissor();
      ++submitted;
      break;
    }
    case Kind::UIRect: {
      const auto *r = world.TryGet<ecs::UIRectComponent>(it.entity);
      if (!r)
        break;
      glm::vec2 pos{0.0f}, sz{0.0f};
      if (!ui::ResolveRect(world, it.entity, viewport_px, pos, sz)) {
        sz = r->size_px;
        pos = ui::AnchoredPos(r->anchor, r->pivot, r->offset_px, sz, glm::vec2{0.0f}, viewport_px);
      }
      const f32 fill = std::clamp(r->fill, 0.0f, 1.0f);
      const f32 w = sz.x * fill;
      if (w <= 0.0f || sz.y <= 0.0f)
        break;
      const bool clipped = PushWidgetClip(world, hud, it.entity, r->clip_to, viewport_px);
      const Texture2DRef tex = ResolveTextureSlot(desc, r->tex_slot, r->texture_path);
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
      if (!ui::ResolveRect(world, it.entity, viewport_px, pos, sz)) {
        sz = btn->size_px;
        pos = ui::AnchoredPos(btn->anchor, btn->pivot, btn->position, sz, glm::vec2{0.0f},
                              viewport_px);
      }
      const bool clipped = PushWidgetClip(world, hud, it.entity, ecs::InvalidEntity, viewport_px);
      const glm::vec4 col = !btn->hovered  ? btn->normal_color
                            : btn->pressed ? btn->press_color
                                           : btn->hover_color;
      hud.DrawRect(pos.x, pos.y, sz.x, sz.y, col);
      DrawFocusRingIfFocused(world, hud, it.entity, pos, sz,
                             btn->hover_color.a > 0.0f ? btn->hover_color : btn->normal_color);
      if (!btn->text.empty()) {
        const TextStyle style = StyleText(desc, btn->font_path, btn->font_size);
        const glm::vec2 extent = style.Measure(btn->text);
        const glm::vec2 at = pos + 0.5f * glm::max(sz - extent, glm::vec2{0.0f});
        style.Draw(hud, at, btn->text, glm::vec4{1.0f});
      }
      if (clipped)
        hud.PopScissor();
      ++submitted;
      break;
    }
    case Kind::Checkbox: {
      const auto *cb = world.TryGet<ecs::UICheckboxComponent>(it.entity);
      if (!cb || !cb->active)
        break;
      glm::vec2 pos{0.0f}, sz{0.0f};
      if (!ui::ResolveRect(world, it.entity, viewport_px, pos, sz)) {
        sz = cb->size_px;
        pos =
            ui::AnchoredPos(cb->anchor, cb->pivot, cb->position, sz, glm::vec2{0.0f}, viewport_px);
      }
      if (sz.x <= 0.0f || sz.y <= 0.0f)
        break;
      const bool clipped = PushWidgetClip(world, hud, it.entity, ecs::InvalidEntity, viewport_px);
      const f32 side = std::min(sz.x, sz.y);
      const f32 box_y = pos.y + 0.5f * (sz.y - side);
      if (cb->box_color.a > 0.0f) {
        hud.DrawRect(pos.x, box_y, side, side,
                     ModulateStateColor(cb->box_color, cb->hovered, cb->hovered && cb->pressed));
      }
      if (cb->checked && cb->check_color.a > 0.0f) {
        const f32 inset = std::min(side * 0.4f, std::max(2.0f, side * 0.22f));
        const f32 inner = std::max(0.0f, side - 2.0f * inset);
        if (inner > 0.0f) {
          hud.DrawRect(pos.x + inset, box_y + inset, inner, inner, cb->check_color);
        }
      }
      DrawFocusRingIfFocused(world, hud, it.entity, {pos.x, box_y}, {side, side},
                             cb->check_color.a > 0.0f ? cb->check_color : cb->box_color);
      if (!cb->label.empty()) {
        const TextStyle style = StyleText(desc, assets::AssetRef{}, side * 0.8f);
        const glm::vec2 extent = style.Measure(cb->label);
        const f32 gap = std::max(4.0f, side * 0.25f);
        const glm::vec2 at{pos.x + side + gap, pos.y + 0.5f * std::max(0.0f, sz.y - extent.y)};
        const glm::vec4 label_col = cb->check_color.a > 0.0f ? cb->check_color : glm::vec4{1.0f};
        style.Draw(hud, at, cb->label, label_col);
      }
      if (clipped)
        hud.PopScissor();
      ++submitted;
      break;
    }
    case Kind::Slider: {
      const auto *sl = world.TryGet<ecs::UISliderComponent>(it.entity);
      if (!sl || !sl->active)
        break;
      glm::vec2 pos{0.0f}, sz{0.0f};
      if (!ui::ResolveRect(world, it.entity, viewport_px, pos, sz)) {
        sz = sl->size_px;
        pos =
            ui::AnchoredPos(sl->anchor, sl->pivot, sl->position, sz, glm::vec2{0.0f}, viewport_px);
      }
      if (sz.x <= 0.0f || sz.y <= 0.0f)
        break;
      const bool clipped = PushWidgetClip(world, hud, it.entity, ecs::InvalidEntity, viewport_px);
      const f32 t = (sl->max_value > sl->min_value)
                        ? std::clamp((sl->value - sl->min_value) / (sl->max_value - sl->min_value),
                                     0.0f, 1.0f)
                        : 0.0f;
      const f32 track_h = std::max(2.0f, sz.y * 0.30f);
      const f32 track_y = pos.y + 0.5f * (sz.y - track_h);
      if (sl->track_color.a > 0.0f) {
        hud.DrawRect(pos.x, track_y, sz.x, track_h, sl->track_color);
      }
      if (sl->fill_color.a > 0.0f && t > 0.0f) {
        hud.DrawRect(pos.x, track_y, sz.x * t, track_h, sl->fill_color);
      }
      const f32 thumb_side = std::min(sz.x, sz.y);
      const f32 thumb_x = pos.x + t * std::max(0.0f, sz.x - thumb_side);
      const f32 thumb_y = pos.y + 0.5f * (sz.y - thumb_side);
      if (sl->thumb_color.a > 0.0f) {
        hud.DrawRect(thumb_x, thumb_y, thumb_side, thumb_side,
                     ModulateStateColor(sl->thumb_color, sl->hovered, sl->dragging));
      }
      DrawFocusRingIfFocused(world, hud, it.entity, pos, sz,
                             sl->thumb_color.a > 0.0f ? sl->thumb_color : sl->fill_color);
      if (clipped)
        hud.PopScissor();
      ++submitted;
      break;
    }
    case Kind::TextInput: {
      const auto *ti = world.TryGet<ecs::UITextInputComponent>(it.entity);
      if (!ti || !ti->active)
        break;
      glm::vec2 pos{0.0f}, sz{0.0f};
      if (!ui::ResolveRect(world, it.entity, viewport_px, pos, sz)) {
        sz = ti->size_px;
        pos =
            ui::AnchoredPos(ti->anchor, ti->pivot, ti->position, sz, glm::vec2{0.0f}, viewport_px);
      }
      if (sz.x <= 0.0f || sz.y <= 0.0f)
        break;
      const bool clipped = PushWidgetClip(world, hud, it.entity, ecs::InvalidEntity, viewport_px);
      if (ti->bg_color.a > 0.0f) {
        hud.DrawRect(pos.x, pos.y, sz.x, sz.y,
                     ModulateStateColor(ti->bg_color, ti->hovered, false));
      }
      DrawFocusRingIfFocused(world, hud, it.entity, pos, sz,
                             ti->text_color.a > 0.0f ? ti->text_color : ti->bg_color);
      hud.PushScissor(static_cast<i32>(std::floor(pos.x)), static_cast<i32>(std::floor(pos.y)),
                      static_cast<u32>(std::ceil(sz.x)), static_cast<u32>(std::ceil(sz.y)));
      const TextStyle style = StyleText(desc, ti->font_path, ti->font_size);
      const f32 line_h = std::max(1.0f, style.LineHeight());
      const f32 pad_x = std::min(6.0f, sz.x * 0.1f);
      const glm::vec2 text_origin{pos.x + pad_x, pos.y + 0.5f * std::max(0.0f, sz.y - line_h)};
      const auto *focus = world.TryGet<ecs::UIFocusableComponent>(it.entity);
      const bool is_focused = focus && focus->enabled && focus->focused;
      const u32 cursor_clamped = std::min<u32>(ti->cursor_byte, static_cast<u32>(ti->text.size()));

      if (ti->composing && !ti->composition_text.empty()) {
        std::string composed;
        composed.reserve(ti->text.size() + ti->composition_text.size());
        composed.append(ti->text.data(), cursor_clamped);
        composed.append(ti->composition_text);
        composed.append(ti->text.data() + cursor_clamped, ti->text.size() - cursor_clamped);
        if (ti->text_color.a > 0.0f) {
          style.Draw(hud, text_origin, composed, ti->text_color);
          const f32 comp_x0 = style.MeasurePrefixX(composed, cursor_clamped);
          const f32 comp_x1 = style.MeasurePrefixX(
              composed, cursor_clamped + static_cast<u32>(ti->composition_text.size()));
          const f32 underline_w = std::max(2.0f, comp_x1 - comp_x0);
          const f32 underline_h = std::max(1.0f, std::round(line_h * 0.1f));
          hud.DrawRect(text_origin.x + comp_x0, text_origin.y + line_h + 1.0f, underline_w,
                       underline_h, ti->text_color);
          if (is_focused) {
            const u32 comp_caret = static_cast<u32>(std::clamp(
                ti->composition_start, 0, static_cast<i32>(ti->composition_text.size())));
            const f32 caret_x = style.MeasurePrefixX(composed, cursor_clamped + comp_caret);
            hud.DrawRect(text_origin.x + caret_x, text_origin.y, 1.5f, line_h, ti->text_color);
          }
        }
      } else {
        if (!ti->text.empty() && ti->text_color.a > 0.0f) {
          style.Draw(hud, text_origin, ti->text, ti->text_color);
        } else if (!ti->placeholder.empty() && ti->text_color.a > 0.0f) {
          const glm::vec4 ph_col{ti->text_color.r, ti->text_color.g, ti->text_color.b,
                                 ti->text_color.a * 0.5f};
          style.Draw(hud, text_origin, ti->placeholder, ph_col);
        }
        if (is_focused && ti->text_color.a > 0.0f) {
          const f32 caret_x = style.MeasurePrefixX(ti->text, cursor_clamped);
          hud.DrawRect(text_origin.x + caret_x, text_origin.y, 1.5f, line_h, ti->text_color);
        }
      }
      hud.PopScissor();
      if (clipped)
        hud.PopScissor();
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
        pos =
            ui::AnchoredPos(t->anchor, t->pivot, t->position, box_sz, glm::vec2{0.0f}, viewport_px);
      }
      const bool clipped = PushWidgetClip(world, hud, it.entity, t->clip_to, viewport_px);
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
