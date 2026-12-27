#include <mosaic/animation/anim_graph.hpp>
#include <mosaic/core/module_id.hpp>

#include <algorithm>
#include <cmath>
#include <functional>

namespace mosaic::animation {

void ResolveBoneMask(const BoneMask &mask, const assets::SkeletonAsset &skel,
                     std::vector<f32> &out_weights) {
  const u32 jc = skel.JointCount();
  out_weights.assign(jc, mask.default_weight);
  for (const BoneMaskEntry &e : mask.entries) {
    i32 idx = -1;
    for (u32 j = 0; j < jc; ++j)
      if (skel.joint_names[j] == e.joint) {
        idx = static_cast<i32>(j);
        break;
      }
    if (idx < 0)
      continue;
    out_weights[static_cast<u32>(idx)] = e.weight;
    if (!e.include_descendants)
      continue;
    for (u32 j = 0; j < jc; ++j) { /* weight the whole subtree under idx */
      i32 p = skel.parent_indices[j];
      while (p >= 0) {
        if (p == idx) {
          out_weights[j] = e.weight;
          break;
        }
        p = skel.parent_indices[static_cast<u32>(p)];
      }
    }
  }
}

void AnimGraphContext::Init(const AnimGraphDef &def) {
  /* Before the first Init the entries hold what the caller set, keyed by name. */
  const auto pending = initialized ? decltype(var_index){} : std::move(var_index);
  const std::vector<glm::vec4> set_values = std::move(values);
  const std::vector<u8> set_triggers = std::move(triggers);
  values.assign(def.variables.size(), glm::vec4(0.0f));
  triggers.assign(def.variables.size(), 0);
  for (u32 i = 0; i < def.variables.size(); ++i) {
    values[i] = def.variables[i].default_value;
    const auto it = pending.find(def.variables[i].name);
    if (it == pending.end())
      continue;
    const VarType type = def.variables[i].type;
    const i32 components = type == VarType::Vec3 ? 3 : type == VarType::Vec2 ? 2 : 1;
    if (type != VarType::Trigger)
      for (i32 k = 0; k < components; ++k)
        values[i][k] = set_values[it->second][k];
    triggers[i] = set_triggers[it->second];
  }
  node_state.assign(def.nodes.size(), NodeState{});
  node_to_sm_index.assign(def.nodes.size(), U32_MAX);
  u32 sm_count = 0;
  for (u32 i = 0; i < def.nodes.size(); ++i) {
    if (def.nodes[i].kind == NodeKind::StateMachine)
      node_to_sm_index[i] = sm_count++;
  }
  sm.assign(sm_count, SmRuntime{});
  node_pose.assign(def.nodes.size(), Pose{});
  var_index.clear();
  for (u32 i = 0; i < def.variables.size(); ++i)
    var_index[def.variables[i].name] = i;
  mask_index.clear();
  for (u32 i = 0; i < def.masks.size(); ++i)
    mask_index[def.masks[i].name] = i;
  mask_weights.assign(def.masks.size(), {});
  masks_resolved = false;
  sync_phase.clear();
  sync_ticked.clear();
  foot_ik = {};
  if (initialized) {
    montage_slots.clear();
    notifies.clear();
  }
  def_id = def.id;
  initialized = true;
}

i32 AnimGraphContext::VarIndex(std::string_view name) const {
  const auto it = var_index.find(name);
  return it == var_index.end() ? -1 : static_cast<i32>(it->second);
}

i32 AnimGraphContext::SetIndex(std::string_view name) {
  if (!initialized && VarIndex(name) < 0) {
    var_index.emplace(name, static_cast<u32>(values.size()));
    values.emplace_back(0.0f);
    triggers.push_back(0);
  }
  return VarIndex(name);
}

void AnimGraphContext::SetFloat(std::string_view name, f32 v) {
  const i32 i = SetIndex(name);
  if (i >= 0)
    values[static_cast<u32>(i)].x = v;
}
void AnimGraphContext::SetBool(std::string_view name, bool v) { SetFloat(name, v ? 1.0f : 0.0f); }
void AnimGraphContext::SetVec2(std::string_view name, glm::vec2 v) {
  const i32 i = SetIndex(name);
  if (i >= 0) {
    values[static_cast<u32>(i)].x = v.x;
    values[static_cast<u32>(i)].y = v.y;
  }
}
void AnimGraphContext::SetVec3(std::string_view name, glm::vec3 v) {
  const i32 i = SetIndex(name);
  if (i >= 0) {
    auto &val = values[static_cast<u32>(i)];
    val.x = v.x;
    val.y = v.y;
    val.z = v.z;
  }
}
void AnimGraphContext::SetTrigger(std::string_view name) {
  const i32 i = SetIndex(name);
  if (i >= 0)
    triggers[static_cast<u32>(i)] = 1; /* one-shot; cleared at end of Evaluate */
}
f32 AnimGraphContext::GetFloat(std::string_view name) const {
  const i32 i = VarIndex(name);
  return i >= 0 ? values[static_cast<u32>(i)].x : 0.0f;
}
bool AnimGraphContext::GetBool(std::string_view name) const { return GetFloat(name) != 0.0f; }
bool AnimGraphContext::IsTriggerSet(std::string_view name) const {
  const i32 i = VarIndex(name);
  return i >= 0 && static_cast<u32>(i) < triggers.size() && triggers[static_cast<u32>(i)] != 0;
}
glm::vec2 AnimGraphContext::GetVec2(std::string_view name) const {
  const i32 i = VarIndex(name);
  return i >= 0 ? glm::vec2(values[static_cast<u32>(i)]) : glm::vec2(0.0f);
}
glm::vec3 AnimGraphContext::GetVec3(std::string_view name) const {
  const i32 i = VarIndex(name);
  return i >= 0 ? glm::vec3(values[static_cast<u32>(i)]) : glm::vec3(0.0f);
}

const std::vector<f32> *AnimGraphContext::MaskByName(std::string_view name) const {
  if (name.empty())
    return nullptr;
  const auto it = mask_index.find(name);
  if (it == mask_index.end() || it->second >= mask_weights.size())
    return nullptr;
  const std::vector<f32> &w = mask_weights[it->second];
  return w.empty() ? nullptr : &w;
}

void EvalBlendSpace1D(const std::vector<BlendSample1D> &samples, f32 x,
                      std::vector<f32> &out_weights) {
  const u32 n = static_cast<u32>(samples.size());
  out_weights.assign(n, 0.0f);
  if (n == 0)
    return;
  if (n == 1) {
    out_weights[0] = 1.0f;
    return;
  }

  /* Samples are pre-sorted by threshold at compile time - use consecutive
   * indices. */
  if (x <= samples[0].threshold) {
    out_weights[0] = 1.0f;
    return;
  }
  if (x >= samples[n - 1].threshold) {
    out_weights[n - 1] = 1.0f;
    return;
  }

  for (u32 k = 1; k < n; ++k) {
    const u32 lo = k - 1, hi = k;
    if (x >= samples[lo].threshold && x <= samples[hi].threshold) {
      const f32 range = samples[hi].threshold - samples[lo].threshold;
      const f32 t = range > 1e-6f ? (x - samples[lo].threshold) / range : 0.0f;
      out_weights[lo] = 1.0f - t;
      out_weights[hi] = t;
      return;
    }
  }
}

void EvalBlendSpace2D(const std::vector<BlendSample2D> &samples, f32 px, f32 py,
                      std::vector<f32> &out_weights) {
  const u32 n = static_cast<u32>(samples.size());
  out_weights.assign(n, 0.0f);
  if (n == 0)
    return;
  if (n == 1) {
    out_weights[0] = 1.0f;
    return;
  }

  const glm::vec2 p(px, py);
  f32 total = 0.0f;
  for (u32 i = 0; i < n; ++i) {
    const glm::vec2 pi(samples[i].x, samples[i].y);
    f32 wi = 1.0f;
    for (u32 j = 0; j < n; ++j) {
      if (j == i)
        continue;
      const glm::vec2 ij = glm::vec2(samples[j].x, samples[j].y) - pi;
      const f32 len2 = glm::dot(ij, ij);
      const f32 t = len2 > 1e-6f ? glm::dot(p - pi, ij) / len2 : 0.0f;
      wi = std::min(wi, std::clamp(1.0f - t, 0.0f, 1.0f));
    }
    out_weights[i] = wi;
    total += wi;
  }
  if (total <= 1e-6f) {
    out_weights.assign(n, 0.0f);
    out_weights[0] = 1.0f;
    return;
  }
  for (f32 &w : out_weights)
    w /= total;
}

u32 AnimGraphContext::OnNotify(std::string_view name, NotifyCb cb) {
  const u32 id = next_delegate_id_++;
  notify_delegates_.push_back({id, std::string(name), std::move(cb), CurrentModuleId()});
  return id;
}

void AnimGraphContext::RemoveNotifyDelegate(u32 id) {
  std::erase_if(notify_delegates_, [id](const DelegateEntry &d) { return d.id == id; });
}

void AnimGraphContext::ClearNotifyDelegates() { notify_delegates_.clear(); }

void AnimGraphContext::ClearNotifyDelegatesOfModule(u16 owner_module) {
  if (IsPermanentModule(owner_module))
    return;
  std::erase_if(notify_delegates_,
                [owner_module](const DelegateEntry &d) { return d.owner_module == owner_module; });
}

void AnimGraphContext::FireNotify(AnimNotify notify) {
  /* Callbacks may edit the list, so walk it by id (ascending) and call a copy. */
  const u32 end = next_delegate_id_;
  for (u32 last = 0;;) {
    const auto it = std::ranges::upper_bound(notify_delegates_, last, {}, &DelegateEntry::id);
    if (it == notify_delegates_.end() || it->id >= end)
      break;
    last = it->id;
    if (it->name.empty() || it->name == notify.name) {
      const NotifyCb cb = it->cb;
      cb(notify);
    }
  }
  notifies.push_back(std::move(notify));
}

} /* namespace mosaic::animation */
