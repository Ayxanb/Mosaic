#pragma once

// Animation montage / slot system. Montages are one-shot or looping animations
// that play on top of the graph's output on a specific bone group (slot). The
// slot is defined by a bone mask - only those joints receive the montage pose.
//
// Usage (free functions taking the entity's AnimGraphContext):
// ~~~~{.cpp}
// PlayMontage(gc.context, "upper_body", "AttackSwing", 0.1f, 0.2f);
// // ... later ...
// StopMontage(gc.context, "upper_body", 0.15f);
// ~~~~
//
// Montages are applied in UpdateAnimation() after the graph evaluates, so they
// layer on top of whatever pose the graph produced.

#include <mosaic/animation/montage_types.hpp>
#include <mosaic/animation/pose.hpp>
#include <mosaic/assets/skeleton.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace mosaic::animation {

struct AnimGraphContext; // fwd

// Free functions that read/write the AnimGraphContext's `montage_slots` vector.
// State is per-context (per entity), so montages on different characters never
// interfere and multiple named slots coexist on one character.

/// Play a montage on a slot, replacing any active montage there and its cues. The slot name doubles
/// as the bone mask name; an unknown or empty mask covers the whole body. Blend times are seconds.
/// A clip that is not in the library ends the montage at the next update. A negative rate plays
/// backwards: a montage that does not loop ends when it reaches the start.
MOSAIC_ANIMATION_API void PlayMontage(AnimGraphContext &ctx, std::string_view slot,
                                      std::string_view clip, f32 blend_in = 0.1f,
                                      f32 blend_out = 0.15f, f32 rate = 1.0f, bool loop = false);

/// Begin blending out a slot's montage. Removed when blend completes.
MOSAIC_ANIMATION_API void StopMontage(AnimGraphContext &ctx, std::string_view slot,
                                      f32 blend_out = 0.15f);

/// True if the slot has an active (non-stopping) montage.
MOSAIC_ANIMATION_API bool IsMontagePlaying(const AnimGraphContext &ctx, std::string_view slot);

/// Adds a timed cue to the slot's montage, fired when playback passes `trigger_time` seconds. Call
/// after PlayMontage: the next update drops a slot that has no active montage.
MOSAIC_ANIMATION_API void AddMontageNotify(AnimGraphContext &ctx, std::string_view slot,
                                           std::string name, f32 trigger_time);

/// Advances active montages by `dt` seconds, fires their events and cues, and removes finished
/// ones.
MOSAIC_ANIMATION_API void TickMontages(AnimGraphContext &ctx, f32 dt,
                                       const std::vector<assets::AnimationClip> &clips);

/// Blend the montage poses on top of the graph output.
MOSAIC_ANIMATION_API void ApplyMontages(AnimGraphContext &ctx, const assets::SkeletonAsset &skel,
                                        const std::vector<assets::AnimationClip> &clips,
                                        Pose &pose);

} // namespace mosaic::animation
