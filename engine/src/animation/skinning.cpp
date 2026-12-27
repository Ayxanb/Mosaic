#include <mosaic/animation/skinning.hpp>

#include <algorithm>

namespace mosaic::animation {

Result<glm::mat4> EvaluateBoneSocket(const assets::SkeletonAsset &skeleton, const Pose &pose,
                                     std::string_view joint, const JointTransform &offset) {
  const size_t count = skeleton.joint_names.size();
  if (count != pose.joints.size() || count != skeleton.parent_indices.size())
    return std::unexpected(
        Error{ErrorCategory::InvalidArgument, "Socket pose does not match skeleton"});
  const auto match = std::ranges::find(skeleton.joint_names, joint);
  if (match == skeleton.joint_names.end())
    return std::unexpected(Error{ErrorCategory::InvalidArgument, "Unknown bone socket joint"});
  const bool has_prefix = skeleton.node_prefix.size() == count;
  glm::mat4 transform = Compose(offset);
  size_t index = static_cast<size_t>(match - skeleton.joint_names.begin());
  for (;;) {
    const auto local = Compose(pose.joints[index]);
    transform = (has_prefix ? skeleton.node_prefix[index] * local : local) * transform;
    const i32 parent = skeleton.parent_indices[index];
    if (parent == -1)
      return skeleton.global_inverse * transform;
    if (parent < 0 || static_cast<size_t>(parent) >= index)
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "Invalid socket joint ancestry"});
    index = static_cast<size_t>(parent);
  }
}

void BuildSkinningPalette(const assets::SkeletonAsset &skel, const Pose &local_pose,
                          std::vector<glm::mat4> &out_palette) {
  const u32 jc = skel.JointCount();

  /* World-space joint matrices in one parent-before-child pass (joints are
     stored in that order, so out_palette[par] is already final when a child
     reads it). Composing the local TRS inline avoids a per-frame scratch array.
     node_prefix folds the skipped non-bone node chain (armature / wrapper) so
     the bone-only accumulation reproduces the full node-global transform
     Assimp's offset matrix was computed against. */
  if (skel.parent_indices.size() < jc || skel.inverse_bind_matrices.size() < jc) {
    out_palette.clear();
    return;
  }
  out_palette.resize(jc);
  const bool has_prefix = skel.node_prefix.size() == jc;
  for (u32 j = 0; j < jc; ++j) {
    const glm::mat4 local = (j < local_pose.Size()) ? Compose(local_pose[j]) : glm::mat4(1.0f);
    const glm::mat4 local_eff = has_prefix ? skel.node_prefix[j] * local : local;
    const i32 par = skel.parent_indices[j];
    if (par >= 0 && static_cast<u32>(par) >= j) {
      out_palette.clear();
      return;
    }
    /* Fold global_inverse into root bone transforms once so all descendants
       inherit it via matrix associativity without per-bone premultiplication. */
    out_palette[j] = (par >= 0) ? out_palette[static_cast<u32>(par)] * local_eff
                                : skel.global_inverse * local_eff;
  }

  /* Final skinning matrix: (global_inverse * boneGlobal) * inverse_bind. The
     second pass reads only its own entry, so overwriting in place is safe. */
  for (u32 j = 0; j < jc; ++j)
    out_palette[j] = out_palette[j] * skel.inverse_bind_matrices[j];
}

} /* namespace mosaic::animation */
