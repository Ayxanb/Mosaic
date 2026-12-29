#include <doctest.h>

#include <string>

#include <glm/gtc/quaternion.hpp>

#include <mosaic/ecs/components_core.hpp>
#include <mosaic/ecs/world.hpp>
#include <mosaic/gfx_2d/renderer_2d.hpp>
#include <mosaic/ui/components.hpp>
#include <mosaic/ui/layout.hpp>

namespace {
using namespace mosaic;
using namespace mosaic::ecs;
using namespace mosaic::gfx_2d;
using namespace mosaic::gfx;
using namespace mosaic::ui;
} /* namespace */

TEST_SUITE("Gfx2D") {

  TEST_CASE("StepSpriteAnimations advances frames, loops, clamps, and flips UVs") {
    World world;
    const Entity e_loop = world.Create();
    world.Add<SpriteComponent>(e_loop);
    world.Add<SpriteAnimationComponent>(e_loop, SpriteAnimationComponent{.frame_count = 4,
                                                                         .columns = 2,
                                                                         .rows = 2,
                                                                         .fps = 10.0f,
                                                                         .end_frame = 3,
                                                                         .loop = true,
                                                                         .flip_x = true});
    StepSpriteAnimations(world, 0.1f);
    const auto &sp = world.Get<SpriteComponent>(e_loop);
    CHECK(world.Get<SpriteAnimationComponent>(e_loop).current_frame == 1);
    CHECK(sp.uv_min.x == doctest::Approx(1.0f));
    CHECK(sp.uv_max.x == doctest::Approx(0.5f));
    CHECK(sp.uv_min.y == doctest::Approx(0.0f));
    CHECK(sp.uv_max.y == doctest::Approx(0.5f));
    StepSpriteAnimations(world, 0.3f);
    CHECK(world.Get<SpriteAnimationComponent>(e_loop).current_frame == 0);

    const Entity e_once = world.Create();
    world.Add<SpriteComponent>(e_once);
    world.Add<SpriteAnimationComponent>(e_once, SpriteAnimationComponent{.frame_count = 4,
                                                                         .columns = 2,
                                                                         .rows = 2,
                                                                         .fps = 10.0f,
                                                                         .end_frame = 2,
                                                                         .loop = false,
                                                                         .flip_y = true});
    StepSpriteAnimations(world, 0.5f);
    CHECK(world.Get<SpriteAnimationComponent>(e_once).current_frame == 2);
    CHECK_FALSE(world.Get<SpriteAnimationComponent>(e_once).playing);
    CHECK(world.Get<SpriteComponent>(e_once).uv_min.y == doctest::Approx(1.0f));
    CHECK(world.Get<SpriteComponent>(e_once).uv_max.y == doctest::Approx(0.5f));
  }

  TEST_CASE("StepParticles2D spawns, integrates with gravity, caps, and expires") {
    World world;
    const Entity e = world.Create();
    world.Add<TransformComponent>(e, TransformComponent{.position = {10.0f, 20.0f, 0.0f}});
    world.Add<ParticleEmitterComponent>(e, ParticleEmitterComponent{.spawn_rate = 10.0f,
                                                                    .lifetime = 0.5f,
                                                                    .lifetime_variance = 0.0f,
                                                                    .velocity = {0.0f, 10.0f, 0.0f},
                                                                    .velocity_spread = 0.0f,
                                                                    .gravity = {0.0f, -20.0f, 0.0f},
                                                                    .max_particles = 4u});

    StepParticles2D(world, 0.25f);
    auto &em = world.Get<ParticleEmitterComponent>(e);
    CHECK(em.particles.size() == 2u);
    CHECK(em.particles[0].position.y == doctest::Approx(20.0f));

    StepParticles2D(world, 0.25f);
    CHECK(em.particles.size() == 4u);
    CHECK(em.particles[0].position.y == doctest::Approx(21.25f));

    em.playing = false;
    StepParticles2D(world, 1.0f);
    CHECK(em.particles.empty());
  }

  TEST_CASE("StepUI lays out VBox/HBox children and tracks button clicks") {
    World world;
    const glm::vec2 vp{800.0f, 600.0f};
    const Entity vbox = world.Create(), a = world.Create(), b = world.Create();
    world.Add<PanelComponent>(
        vbox, PanelComponent{.position = {100.0f, 50.0f}, .size_px = {200.0f, 120.0f}});
    world.Add<UILayoutBoxComponent>(vbox);
    world.Add<UIVerticalBoxComponent>(vbox, UIVerticalBoxComponent{.spacing = 10.0f});
    world.Add<UINodeComponent>(vbox, UINodeComponent{.first_child = a, .depth = 0u});
    world.Add<UINodeComponent>(a, UINodeComponent{.parent = vbox, .next_sibling = b, .depth = 1u});
    world.Add<UILayoutBoxComponent>(a, UILayoutBoxComponent{.desired_size = {180.0f, 40.0f}});
    world.Add<ButtonComponent>(a, ButtonComponent{.text = "PLAY", .size_px = {180.0f, 40.0f}});
    world.Add<UINodeComponent>(b, UINodeComponent{.parent = vbox, .depth = 1u});
    world.Add<UILayoutBoxComponent>(b, UILayoutBoxComponent{.desired_size = {180.0f, 30.0f}});
    world.Add<UISlotComponent>(b, UISlotComponent{.fill_v = 1.0f});
    world.Add<UIRectComponent>(b);

    const UIFrameResult r0 =
        StepUI(world, {.viewport_px = vp, .mouse_px = {150.0f, 70.0f}, .mouse_down = false});
    CHECK(r0.clicked_count == 0u);
    CHECK(world.Get<UILayoutBoxComponent>(a).computed_pos.y == doctest::Approx(50.0f));
    CHECK(world.Get<UILayoutBoxComponent>(b).computed_pos.y == doctest::Approx(100.0f));
    CHECK(world.Get<UILayoutBoxComponent>(b).computed_size.y == doctest::Approx(70.0f));
    CHECK(world.Get<ButtonComponent>(a).hovered);

    CHECK(StepUI(world, {.viewport_px = vp, .mouse_px = {150.0f, 70.0f}, .mouse_down = true})
              .clicked_count == 0u);
    CHECK(world.Get<ButtonComponent>(a).pressed);
    const UIFrameResult r2 =
        StepUI(world, {.viewport_px = vp, .mouse_px = {150.0f, 70.0f}, .mouse_down = false});
    CHECK(r2.clicked_count == 1u);
    CHECK(r2.last_clicked == a);

    const Entity hbox = world.Create(), h0 = world.Create(), h1 = world.Create();
    world.Add<PanelComponent>(
        hbox, PanelComponent{.position = {10.0f, 200.0f}, .size_px = {210.0f, 50.0f}});
    world.Add<UILayoutBoxComponent>(hbox);
    world.Add<UIHorizontalBoxComponent>(hbox, UIHorizontalBoxComponent{.spacing = 10.0f});
    world.Add<UINodeComponent>(hbox, UINodeComponent{.first_child = h0, .depth = 0u});
    world.Add<UINodeComponent>(h0,
                               UINodeComponent{.parent = hbox, .next_sibling = h1, .depth = 1u});
    world.Add<UILayoutBoxComponent>(h0, UILayoutBoxComponent{.desired_size = {80.0f, 40.0f}});
    world.Add<UINodeComponent>(h1, UINodeComponent{.parent = hbox, .depth = 1u});
    world.Add<UILayoutBoxComponent>(h1, UILayoutBoxComponent{.desired_size = {100.0f, 40.0f}});
    (void)StepUI(world, {.viewport_px = vp, .mouse_px = {0.0f, 0.0f}, .mouse_down = false});
    CHECK(world.Get<UILayoutBoxComponent>(h1).computed_pos.x == doctest::Approx(100.0f));
  }

  TEST_CASE("SubmitScene2D sorts by layer and emits quads, nine-slice, scissor, and text") {
    World world;
    const Entity clip = world.Create(), tm = world.Create(), sp = world.Create(),
                 bar = world.Create(), lbl = world.Create(), em_e = world.Create();
    world.Add<PanelComponent>(clip, PanelComponent{.position = {20.0f, 20.0f},
                                                   .size_px = {200.0f, 100.0f},
                                                   .border = 2.0f,
                                                   .nine_slice = 8.0f,
                                                   .layer = -5,
                                                   .tex_slot = 3u,
                                                   .tex_size_px = {64.0f, 64.0f}});
    world.Add<TilemapComponent>(tm, TilemapComponent{.tile_size_px = {16.0f, 16.0f},
                                                     .grid_w = 2,
                                                     .grid_h = 2,
                                                     .tiles = {0, 1, -1, 2},
                                                     .layer = -10,
                                                     .tex_slot = rhi::BindlessSlot{2},
                                                     .columns = 2,
                                                     .rows = 2});
    world.Add<TransformComponent>(sp, TransformComponent{.position = {50.0f, 60.0f, 0.0f}});
    world.Add<SpriteComponent>(
        sp, SpriteComponent{.size = {32.0f, 32.0f}, .layer = 0, .tex_slot = rhi::BindlessSlot{4}});
    world.Add<UIRectComponent>(bar, UIRectComponent{.offset_px = {30.0f, 30.0f},
                                                    .size_px = {100.0f, 16.0f},
                                                    .fill = 0.5f,
                                                    .layer = 5,
                                                    .clip_to = clip});
    world.Add<TextComponent>(
        lbl,
        TextComponent{.text = "HP", .font_size = 16.0f, .position = {30.0f, 50.0f}, .layer = 10});
    world.Add<ParticleEmitterComponent>(em_e).particles.push_back(
        Particle{.position = {100.0f, 100.0f, 0.0f}, .age = 0.1f, .life = 1.0f});

    HudRenderer hud;
    CHECK(SubmitScene2D(world, hud,
                        {.viewport_px = {1280.0f, 720.0f}, .default_sampler_slot = 1u}) == 6u);
    CHECK(hud.QuadCount() > 15u);
    CHECK(hud.Batches().size() >= 4u);
    CHECK(hud.Batches()[0].texture_slot == 2u);
    CHECK(hud.Batches()[1].texture_slot == 3u);
    bool found_scissor = false;
    for (const auto &batch : hud.Batches()) {
      if (batch.scissor.enabled && batch.scissor.width == 200u && batch.scissor.height == 100u)
        found_scissor = true;
    }
    CHECK(found_scissor);
  }

  TEST_CASE("Layout leaves authored widget rects untouched and follows authored edits") {
    World world;
    const glm::vec2 vp{800.0f, 600.0f};
    const Entity box = world.Create(), child = world.Create();
    world.Add<PanelComponent>(
        box, PanelComponent{.position = {100.0f, 50.0f}, .size_px = {200.0f, 120.0f}});
    world.Add<UILayoutBoxComponent>(box);
    world.Add<UIVerticalBoxComponent>(box);
    world.Add<UINodeComponent>(box, UINodeComponent{.first_child = child});
    world.Add<UINodeComponent>(child, UINodeComponent{.parent = box, .depth = 1u});
    world.Add<ButtonComponent>(child, ButtonComponent{.position = {7.0f, 9.0f},
                                                      .size_px = {180.0f, 40.0f},
                                                      .anchor = {0.5f, 0.5f}});

    (void)StepUI(world, {.viewport_px = vp, .mouse_px = {0.0f, 0.0f}, .mouse_down = false});
    const auto &button = world.Get<ButtonComponent>(child);
    CHECK(button.position == glm::vec2{7.0f, 9.0f});
    CHECK(button.anchor == glm::vec2{0.5f, 0.5f});
    CHECK(button.size_px == glm::vec2{180.0f, 40.0f});
    CHECK(world.Get<UILayoutBoxComponent>(child).computed_pos == glm::vec2{100.0f, 50.0f});

    world.Get<PanelComponent>(box).position = {10.0f, 20.0f};
    (void)StepUI(world, {.viewport_px = vp, .mouse_px = {0.0f, 0.0f}, .mouse_down = false});
    CHECK(world.Get<UILayoutBoxComponent>(child).computed_pos == glm::vec2{10.0f, 20.0f});
  }

  TEST_CASE("Nine-slice UVs come from the texture size, not the destination size") {
    World world;
    const Entity e = world.Create();
    world.Add<PanelComponent>(e, PanelComponent{.position = {0.0f, 0.0f},
                                                .size_px = {400.0f, 200.0f},
                                                .texture_path = "ui/frame.png",
                                                .nine_slice = 8.0f});
    HudRenderer hud;
    std::string asked;
    Scene2DDesc desc{.viewport_px = {800.0f, 600.0f}};
    desc.resolve_texture = [&asked](const mosaic::assets::AssetRef &ref) {
      asked = ref.path;
      return Texture2DRef{.slot = 5u, .width = 32u, .height = 16u};
    };
    CHECK(SubmitScene2D(world, hud, desc) == 1u);
    CHECK(asked == "ui/frame.png");
    REQUIRE(hud.Vertices().size() == 54u);
    /* The third corner of the first slice is its bottom right. */
    CHECK(hud.Vertices()[2].u == doctest::Approx(8.0f / 32.0f));
    CHECK(hud.Vertices()[2].v == doctest::Approx(8.0f / 16.0f));
    CHECK(hud.Batches()[0].texture_slot == 5u);
  }

  TEST_CASE("World-space sprites take the camera and transform; screen-space sprites do not") {
    World world;
    const Entity e = world.Create();
    world.Add<TransformComponent>(
        e, TransformComponent{.rotation =
                                  glm::angleAxis(glm::radians(90.0f), glm::vec3{0.0f, 0.0f, 1.0f}),
                              .position = {100.0f, 100.0f, 0.0f},
                              .scale = {2.0f, 1.0f, 1.0f}});
    auto &sprite = world.Add<SpriteComponent>(e, SpriteComponent{.size = {20.0f, 10.0f}});
    sprite.screen_space = false;
    const Scene2DDesc desc{.viewport_px = {800.0f, 600.0f},
                           .camera = Camera2D{.center = {110.0f, 105.0f}, .zoom = 2.0f}};

    HudRenderer hud;
    (void)SubmitScene2D(world, hud, desc);
    REQUIRE(hud.Vertices().size() == 6u);
    /* Center is the camera center. The top left (-20,-5 once scaled) turns to (5,-20). */
    CHECK(hud.Vertices()[0].px == doctest::Approx(400.0f + 10.0f));
    CHECK(hud.Vertices()[0].py == doctest::Approx(300.0f - 40.0f));

    world.Get<SpriteComponent>(e).screen_space = true;
    hud.Clear();
    (void)SubmitScene2D(world, hud, desc);
    CHECK(hud.Vertices()[0].px == doctest::Approx(115.0f));
    CHECK(hud.Vertices()[0].py == doctest::Approx(85.0f));
  }

  TEST_CASE("Tilemaps start at world_offset scaled by pixels_per_unit") {
    World world;
    const Entity e = world.Create();
    world.Add<TilemapComponent>(e, TilemapComponent{.tile_size_px = {16.0f, 16.0f},
                                                    .grid_w = 1,
                                                    .grid_h = 1,
                                                    .tiles = {0},
                                                    .world_offset = {2.0f, 3.0f},
                                                    .pixels_per_unit = 10.0f});
    HudRenderer hud;
    (void)SubmitScene2D(world, hud, {.viewport_px = {800.0f, 600.0f}});
    REQUIRE(hud.Vertices().size() == 6u);
    CHECK(hud.Vertices()[0].px == doctest::Approx(20.0f));
    CHECK(hud.Vertices()[0].py == doctest::Approx(30.0f));
  }

  TEST_CASE("Default particles are visible pixels that leave the emitter upwards") {
    World world;
    const Entity e = world.Create();
    world.Add<ParticleEmitterComponent>(e);
    StepParticles2D(world, 0.1f);
    StepParticles2D(world, 0.1f);
    const auto &emitter = world.Get<ParticleEmitterComponent>(e);
    REQUIRE_FALSE(emitter.particles.empty());
    CHECK(emitter.particles.front().position.y < -1.0f);
    CHECK(emitter.size_over_life.Evaluate(0.0f) >= 1.0f);
  }

  TEST_CASE("Text outlines surround the text on every side") {
    World world;
    const Entity e = world.Create();
    world.Add<TextComponent>(
        e, TextComponent{.text = ".", .font_size = 8.0f, .position = {100.0f, 100.0f}});
    HudRenderer hud;
    (void)SubmitScene2D(world, hud, {.viewport_px = {800.0f, 600.0f}});
    const size_t glyph = hud.Vertices().size();
    REQUIRE(glyph > 0u);
    const f32 left = hud.Vertices()[0].px;
    const f32 top = hud.Vertices()[0].py;

    world.Get<TextComponent>(e).outline = 2.0f;
    hud.Clear();
    (void)SubmitScene2D(world, hud, {.viewport_px = {800.0f, 600.0f}});
    REQUIRE(hud.Vertices().size() == 9u * glyph);
    glm::vec2 lo{1000.0f}, hi{0.0f};
    for (size_t i = 0u; i < 9u; ++i) {
      lo = glm::min(lo, glm::vec2{hud.Vertices()[i * glyph].px, hud.Vertices()[i * glyph].py});
      hi = glm::max(hi, glm::vec2{hud.Vertices()[i * glyph].px, hud.Vertices()[i * glyph].py});
    }
    CHECK(lo == glm::vec2{left - 2.0f, top - 2.0f});
    CHECK(hi == glm::vec2{left + 2.0f, top + 2.0f});
  }

  TEST_CASE("Tilemaps draw only the tiles the camera can see") {
    World world;
    const Entity e = world.Create();
    world.Add<TransformComponent>(e);
    world.Add<TilemapComponent>(e, TilemapComponent{.tile_size_px = {16.0f, 16.0f},
                                                    .grid_w = 1000,
                                                    .grid_h = 1000,
                                                    .tiles = std::vector<i32>(1000u * 1000u, 0)});
    /* An 80x80 pixel window of the world around the centre: tiles 47.5 to 52.5 of 16 px. */
    Scene2DDesc desc{.viewport_px = {160.0f, 160.0f},
                     .camera = Camera2D{.center = {800.0f, 800.0f}, .zoom = 2.0f}};
    HudRenderer hud;
    (void)SubmitScene2D(world, hud, desc);
    CHECK(hud.QuadCount() == 36u);

    /* A turned map still fills the view, from a different block of tiles. */
    world.Get<TransformComponent>(e).rotation =
        glm::angleAxis(glm::radians(45.0f), glm::vec3{0.0f, 0.0f, 1.0f});
    desc.camera->center = {8000.0f, 8000.0f};
    hud.Clear();
    (void)SubmitScene2D(world, hud, desc);
    CHECK(hud.QuadCount() >= 25u);
    CHECK(hud.QuadCount() <= 100u);

    desc.camera->center = {-5000.0f, -5000.0f};
    hud.Clear();
    (void)SubmitScene2D(world, hud, desc);
    CHECK(hud.QuadCount() == 0u);
  }

  TEST_CASE("Additive emitters open an additive batch and restore alpha blending") {
    World world;
    const Entity e = world.Create(), label = world.Create();
    auto &emitter = world.Add<ParticleEmitterComponent>(e);
    emitter.particles.push_back(Particle{.position = {10.0f, 10.0f, 0.0f}, .life = 1.0f});
    world.Add<TextComponent>(label, TextComponent{.text = ".", .layer = 1});

    HudRenderer hud;
    (void)SubmitScene2D(world, hud, {.viewport_px = {800.0f, 600.0f}});
    REQUIRE(hud.Batches().size() == 2u);
    CHECK(hud.Batches()[0].blend == HudBlend::Additive);
    CHECK(hud.Batches()[1].blend == HudBlend::Alpha);
  }

  TEST_CASE("Text takes the font its path resolves to, scaled to font_size") {
    HudFontAtlas atlas;
    atlas.atlas_w = atlas.atlas_h = 128u;
    atlas.pixel_height = 16.0f;
    atlas.ascent = 12.0f;
    atlas.line_height = 20.0f;
    atlas.texture = rhi::TextureHandle::FromBits(1u);
    atlas.texture_slot = 11u;
    atlas.sampler_slot = 3u;
    atlas.glyphs[static_cast<size_t>('A' - 32)] =
        HudGlyphMetrics{.x1 = 10.0f, .y1 = 12.0f, .u1 = 0.1f, .v1 = 0.1f, .xadvance = 12.0f};

    World world;
    const Entity e = world.Create();
    world.Add<TextComponent>(e, TextComponent{.text = "AA",
                                              .font_path = "fonts/title.ttf",
                                              .font_size = 32.0f,
                                              .position = {100.0f, 100.0f},
                                              .pivot = {1.0f, 0.0f}});
    Scene2DDesc desc{.viewport_px = {800.0f, 600.0f}};
    desc.resolve_font = [&atlas](const mosaic::assets::AssetRef &) { return &atlas; };

    HudRenderer hud;
    (void)SubmitScene2D(world, hud, desc);
    REQUIRE(hud.Vertices().size() == 12u);
    CHECK(hud.Batches()[0].texture_slot == 11u);
    /* Two 12px advances at twice the baked size, right-aligned on x = 100. */
    CHECK(hud.Vertices()[0].px == doctest::Approx(52.0f));
    CHECK(hud.Vertices()[2].px == doctest::Approx(72.0f));
    atlas.texture = {};
  }

  TEST_CASE("SubmitScene2D renders checkbox, slider, and text input with caret and IME") {
    World world;
    const Entity cb = world.Create();
    world.Add<UICheckboxComponent>(cb, UICheckboxComponent{
                                           .checked = false,
                                           .position = {10.0f, 10.0f},
                                           .size_px = {24.0f, 24.0f},
                                           .box_color = {0.2f, 0.2f, 0.2f, 1.0f},
                                           .check_color = {0.2f, 0.8f, 0.3f, 1.0f},
                                       });
    HudRenderer hud;
    CHECK(SubmitScene2D(world, hud, {.viewport_px = {800.0f, 600.0f}}) == 1u);
    CHECK(hud.QuadCount() == 1u);

    world.Get<UICheckboxComponent>(cb).checked = true;
    hud.Clear();
    CHECK(SubmitScene2D(world, hud, {.viewport_px = {800.0f, 600.0f}}) == 1u);
    CHECK(hud.QuadCount() == 2u);

    World slider_world;
    const Entity sl = slider_world.Create();
    slider_world.Add<UISliderComponent>(sl, UISliderComponent{
                                                .value = 0.5f,
                                                .min_value = 0.0f,
                                                .max_value = 1.0f,
                                                .position = {20.0f, 50.0f},
                                                .size_px = {200.0f, 20.0f},
                                                .track_color = {0.2f, 0.2f, 0.2f, 1.0f},
                                                .fill_color = {0.2f, 0.6f, 0.9f, 1.0f},
                                                .thumb_color = {1.0f, 1.0f, 1.0f, 1.0f},
                                            });
    hud.Clear();
    CHECK(SubmitScene2D(slider_world, hud, {.viewport_px = {800.0f, 600.0f}}) == 1u);
    CHECK(hud.QuadCount() == 3u);

    World input_world;
    const Entity ti = input_world.Create();
    input_world.Add<UITextInputComponent>(ti, UITextInputComponent{
                                                  .text = "Hi",
                                                  .cursor_byte = 2u,
                                                  .position = {20.0f, 90.0f},
                                                  .size_px = {180.0f, 28.0f},
                                                  .bg_color = {0.1f, 0.1f, 0.1f, 1.0f},
                                                  .text_color = {1.0f, 1.0f, 1.0f, 1.0f},
                                                  .font_size = 16.0f,
                                              });
    hud.Clear();
    CHECK(SubmitScene2D(input_world, hud, {.viewport_px = {800.0f, 600.0f}}) == 1u);
    const u32 unfocused_quads = hud.QuadCount();
    CHECK(unfocused_quads > 1u);

    input_world.Add<UIFocusableComponent>(ti,
                                          UIFocusableComponent{.enabled = true, .focused = true});
    hud.Clear();
    (void)SubmitScene2D(input_world, hud, {.viewport_px = {800.0f, 600.0f}});
    const u32 focused_quads = hud.QuadCount();
    /* Focus adds a 4-quad outline + 1 caret quad. */
    CHECK(focused_quads == unfocused_quads + 5u);

    auto &ti_comp = input_world.Get<UITextInputComponent>(ti);
    ti_comp.composing = true;
    ti_comp.composition_text = "!";
    hud.Clear();
    (void)SubmitScene2D(input_world, hud, {.viewport_px = {800.0f, 600.0f}});
    /* Active IME composition adds composition glyph quads plus the underline bar. */
    CHECK(hud.QuadCount() > focused_quads);
  }

  TEST_CASE("SubmitScene2D clips children inside UIScrollBoxComponent to scroll viewport") {
    World world;
    const Entity scroll = world.Create();
    const Entity child = world.Create();
    world.Add<PanelComponent>(scroll, PanelComponent{.position = {50.0f, 60.0f},
                                                     .size_px = {200.0f, 100.0f},
                                                     .bg_color = {0.1f, 0.1f, 0.1f, 1.0f},
                                                     .layer = 0});
    world.Add<UIScrollBoxComponent>(scroll);
    world.Add<UINodeComponent>(scroll, UINodeComponent{.first_child = child, .depth = 0u});

    world.Add<UINodeComponent>(child, UINodeComponent{.parent = scroll, .depth = 1u});
    world.Add<ButtonComponent>(child, ButtonComponent{.normal_color = {0.3f, 0.3f, 0.8f, 1.0f},
                                                      .position = {60.0f, 70.0f},
                                                      .size_px = {120.0f, 30.0f},
                                                      .layer = 1});

    HudRenderer hud;
    CHECK(SubmitScene2D(world, hud, {.viewport_px = {800.0f, 600.0f}}) == 2u);
    bool found_scroll_scissor = false;
    for (const auto &batch : hud.Batches()) {
      if (batch.scissor.enabled && batch.scissor.x == 50 && batch.scissor.y == 60 &&
          batch.scissor.width == 200u && batch.scissor.height == 100u) {
        found_scroll_scissor = true;
      }
    }
    CHECK(found_scroll_scissor);
  }

  TEST_CASE("SubmitScene2D routes text through Scene2DDesc::unicode_font when provided") {
    FontAtlas unicode = FontAtlas::CreateBuiltinFallback();
    World world;
    const Entity e = world.Create();
    world.Add<TextComponent>(e, TextComponent{.text = "AB",
                                              .color = {1.0f, 1.0f, 1.0f, 1.0f},
                                              .font_size = 16.0f,
                                              .position = {10.0f, 20.0f}});
    HudRenderer hud;
    Scene2DDesc desc{.viewport_px = {800.0f, 600.0f}, .unicode_font = &unicode, .dpi_scale = 1.0f};
    CHECK(SubmitScene2D(world, hud, desc) == 1u);
    CHECK(unicode.CachedGlyphCount() >= 2u);
    CHECK(unicode.HasDirtyRects());
  }

} /* TEST_SUITE("Gfx2D") */
