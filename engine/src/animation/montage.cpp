#include <mosaic/animation/montage.hpp>

#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/animation/clip_sampling.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace mosaic::animation {

static MontageSlot *FindSlot(AnimGraphContext &ctx, std::string_view slot) {
  for (auto &s : ctx.montage_slots)
    if (s.desc.slot == slot)
      return &s;
  return nullptr;
}

static const MontageSlot *FindSlot(const AnimGraphContext &ctx, std::string_view slot) {
  for (const auto &s : ctx.montage_slots)
    if (s.desc.slot == slot)
      return &s;
  return nullptr;
}

static MontageSlot &FindOrAddSlot(AnimGraphContext &ctx, std::string_view slot) {
  if (MontageSlot *s = FindSlot(ctx, slot))
    return *s;
  ctx.montage_slots.push_back({});
  ctx.montage_slots.back().desc.slot = std::string(slot);
  return ctx.montage_slots.back();
}

void PlayMontage(AnimGraphContext &ctx, std::string_view slot, std::string_view clip, f32 blend_in,
                 f32 blend_out, f32 rate, bool loop) {
  MontageSlot &s = FindOrAddSlot(ctx, slot);
  s.desc.clip = std::string(clip);
  s.desc.slot = std::string(slot);
  s.desc.blend_in = blend_in;
  s.desc.blend_out = blend_out;
  s.desc.play_rate = rate;
  s.desc.loop = loop;
  s.time = 0.0f;
  s.blend_elapsed = 0.0f;
  s.active = true;
  s.stopping = false;
  s.cues.clear();
}

void StopMontage(AnimGraphContext &ctx, std::string_view slot, f32 blend_out) {
  MontageSlot *s = FindSlot(ctx, slot);
  if (s && s->active && !s->stopping) {
    s->desc.blend_out = blend_out;
    s->stopping = true;
    s->blend_elapsed = 0.0f;
  }
}

bool IsMontagePlaying(const AnimGraphContext &ctx, std::string_view slot) {
  const MontageSlot *s = FindSlot(ctx, slot);
  return s && s->active && !s->stopping;
}

void AddMontageNotify(AnimGraphContext &ctx, std::string_view slot, std::string name,
                      f32 trigger_time) {
  MontageSlot &s = FindOrAddSlot(ctx, slot);
  s.cues.push_back(MontageCue{std::move(name), trigger_time, false});
}

static void EmitClipEvents(std::vector<AnimNotify> &fired, const MontageSlot &s,
                           const assets::AnimationClip &clip, f32 prev_t, f32 curr_t, f32 dur,
                           bool looped) {
  for (const auto &ev : clip.events) {
    const bool hit =
        looped ? (ev.time >= prev_t && ev.time <= dur) || (ev.time >= 0.0f && ev.time < curr_t)
               : (ev.time >= prev_t && ev.time < curr_t);
    if (hit)
      fired.push_back({ev.name, ev.payload, clip.name, s.desc.slot, ev.time});
  }
}

static void EmitCues(std::vector<AnimNotify> &fired, MontageSlot &s, f32 curr_t, f32 dur,
                     bool looped) {
  const auto fire_until = [&](f32 limit) {
    for (MontageCue &cue : s.cues) {
      if (cue.fired || cue.trigger_time > limit)
        continue;
      cue.fired = true;
      fired.push_back({cue.name, {}, s.desc.clip, s.desc.slot, cue.trigger_time});
    }
  };
  if (looped) { /* finish the wrapped cycle, then re-arm for the new one */
    fire_until(dur);
    for (MontageCue &cue : s.cues)
      cue.fired = false;
  }
  fire_until(curr_t);
}

static void EnsureClipMap(AnimGraphContext &ctx, const std::vector<assets::AnimationClip> &clips) {
  if (ctx.clip_map_src != static_cast<const void *>(clips.data()) ||
      ctx.clip_map_count != clips.size()) {
    ctx.clip_map.clear();
    ctx.clip_map.reserve(clips.size());
    for (u32 i = 0; i < clips.size(); ++i)
      ctx.clip_map[clips[i].name] = static_cast<i32>(i);
    ctx.clip_map_src = clips.data();
    ctx.clip_map_count = clips.size();
  }
}

static i32 FindClipIndex(const AnimGraphContext &ctx, std::string_view name) {
  const auto it = ctx.clip_map.find(name);
  return it == ctx.clip_map.end() ? -1 : it->second;
}

static void TickSlot(const AnimGraphContext &ctx, MontageSlot &s, f32 dt,
                     const std::vector<assets::AnimationClip> &clips,
                     std::vector<AnimNotify> &fired) {
  if (!s.active)
    return;

  const i32 ci = FindClipIndex(ctx, s.desc.clip);
  if (ci < 0 || static_cast<u32>(ci) >= clips.size()) {
    s.active = false; /* no clip to reach the end of */
    return;
  }

  const assets::AnimationClip &clip = clips[static_cast<u32>(ci)];
  const f32 dur = clip.duration;
  const f32 prev_t = s.time;
  const f32 rate = s.desc.play_rate;

  s.time += dt * rate;

  if (s.stopping) {
    s.blend_elapsed += dt;
  } else {
    if (s.blend_elapsed < s.desc.blend_in)
      s.blend_elapsed += dt;

    /* Begin blending out before clip end so blend-out completes right at `dur`
       instead of freezing on the final frame. */
    if (!s.desc.loop) {
      const f32 blend_out_clip_span = s.desc.blend_out * std::max(rate, 0.0f);
      const f32 blend_out_start = std::max(0.0f, dur - blend_out_clip_span);
      if (s.time < 0.0f) { /* played backwards to its start */
        s.time = 0.0f;
        s.stopping = true;
        s.blend_elapsed = 0.0f;
      } else if (s.time >= blend_out_start) {
        s.stopping = true;
        s.blend_elapsed = (rate > 1e-6f) ? std::max(0.0f, (s.time - blend_out_start) / rate) : 0.0f;
      }
    }
  }

  bool looped = false;
  if (s.desc.loop && dur > 1e-6f) {
    if (s.time >= dur) {
      s.time = std::fmod(s.time, dur);
      looped = true;
    } else if (s.time < 0.0f) {
      s.time = dur + std::fmod(s.time, dur);
    }
  } else if (!s.desc.loop && s.time > dur) {
    s.time = dur;
  }

  EmitClipEvents(fired, s, clip, prev_t, s.time, dur, looped);
  EmitCues(fired, s, s.time, dur, looped);

  if (s.stopping && s.blend_elapsed >= s.desc.blend_out) {
    s.active = false;
    s.stopping = false;
  }
}

void TickMontages(AnimGraphContext &ctx, f32 dt, const std::vector<assets::AnimationClip> &clips) {
  if (!ctx.montage_slots.empty())
    EnsureClipMap(ctx, clips);
  std::vector<AnimNotify> fired;
  for (auto &s : ctx.montage_slots)
    TickSlot(ctx, s, dt, clips, fired);

  std::erase_if(ctx.montage_slots, [](const MontageSlot &s) { return !s.active; });
  /* Fired last: a callback may play a montage, which can move the slots. */
  for (AnimNotify &notify : fired)
    ctx.FireNotify(std::move(notify));
}

void ApplyMontages(AnimGraphContext &ctx, const assets::SkeletonAsset &skel,
                   const std::vector<assets::AnimationClip> &clips, Pose &pose) {
  if (ctx.montage_slots.empty())
    return;
  EnsureClipMap(ctx, clips);
  for (const MontageSlot &s : ctx.montage_slots) {
    if (!s.active)
      continue;

    const i32 ci = FindClipIndex(ctx, s.desc.clip);
    if (ci < 0 || static_cast<u32>(ci) >= clips.size())
      continue;

    /* Sample into the context's reused scratch pose (no per-frame allocation).
     */
    Pose &montage_pose = ctx.montage_scratch;
    SampleClip(skel, clips[static_cast<u32>(ci)], s.time, montage_pose);

    f32 w = 1.0f;
    if (!s.stopping && s.blend_elapsed < s.desc.blend_in)
      w = std::clamp(s.blend_elapsed / s.desc.blend_in, 0.0f, 1.0f);
    else if (s.stopping && !(s.desc.blend_out > 0))
      continue;
    else if (s.stopping)
      w = 1.0f - std::clamp(s.blend_elapsed / s.desc.blend_out, 0.0f, 1.0f);

    const std::vector<f32> *mask = ctx.MaskByName(s.desc.slot);
    BlendMasked(pose, pose, montage_pose, w, mask);
  }
}

} /* namespace mosaic::animation */
