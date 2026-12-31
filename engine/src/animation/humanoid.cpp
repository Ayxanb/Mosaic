#include <mosaic/animation/humanoid.hpp>

#include <array>
#include <string>
#include <utility>

namespace mosaic::animation {

namespace {

/* The letters of a joint name in lower case, without a namespace such as "mixamorig:". */
std::string Letters(std::string_view name) {
  std::string letters;
  letters.reserve(name.size());
  for (const char c : name.substr(name.rfind(':') + 1u)) {
    if (c >= 'A' && c <= 'Z')
      letters += static_cast<char>(c - 'A' + 'a');
    else if (c >= 'a' && c <= 'z')
      letters += c;
  }
  return letters;
}

} /* namespace */

BodyPart ClassifyJoint(std::string_view name) {
  const std::string plain = Letters(name);
  /* The first match wins, so a word comes before the shorter ones that it contains. */
  static constexpr std::array<std::pair<std::string_view, BodyPart>, 41> kWords{{
      {"twist", BodyPart::None},        {"thumb", BodyPart::None},
      {"index", BodyPart::None},        {"middle", BodyPart::None},
      {"ring", BodyPart::None},         {"pinky", BodyPart::None},
      {"little", BodyPart::None},       {"finger", BodyPart::None},
      {"toe", BodyPart::None},          {"heel", BodyPart::None},
      {"armature", BodyPart::None},     {"headtop", BodyPart::None},
      {"end", BodyPart::None},          {"ik", BodyPart::None},
      {"pole", BodyPart::None},         {"upperleg", BodyPart::UpperLeg},
      {"upleg", BodyPart::UpperLeg},    {"thigh", BodyPart::UpperLeg},
      {"calf", BodyPart::LowerLeg},     {"shin", BodyPart::LowerLeg},
      {"knee", BodyPart::LowerLeg},     {"leg", BodyPart::LowerLeg},
      {"foot", BodyPart::Foot},         {"ankle", BodyPart::Foot},
      {"forearm", BodyPart::LowerArm},  {"lowerarm", BodyPart::LowerArm},
      {"elbow", BodyPart::LowerArm},    {"shoulder", BodyPart::Shoulder},
      {"clavicle", BodyPart::Shoulder}, {"collar", BodyPart::Shoulder},
      {"arm", BodyPart::UpperArm},      {"hand", BodyPart::Hand},
      {"wrist", BodyPart::Hand},        {"hips", BodyPart::Pelvis},
      {"pelvis", BodyPart::Pelvis},     {"spine", BodyPart::Spine},
      {"chest", BodyPart::Spine},       {"torso", BodyPart::Spine},
      {"neck", BodyPart::Neck},         {"head", BodyPart::Head},
      {"hip", BodyPart::UpperLeg},
  }};
  for (const auto &[word, part] : kWords) {
    if (plain.find(word) != std::string::npos)
      return part;
  }
  return BodyPart::None;
}

u32 FindLegs(const assets::SkeletonAsset &skeleton, LegJoints (&legs)[2]) {
  legs[0] = legs[1] = {};
  const u32 count = skeleton.JointCount();
  if (skeleton.parent_indices.size() < count)
    return 0u;
  u32 found = 0u;
  for (u32 joint = 0u; joint < count && found < 2u; ++joint) {
    if (ClassifyJoint(skeleton.joint_names[joint]) != BodyPart::Foot)
      continue;
    LegJoints leg{.foot = joint};
    /* Some rigs split a bone, as in "shin.L" and "shin.L.001". The upper one turns. */
    const auto is_split = [&](u32 upper, u32 lower) {
      return Letters(skeleton.joint_names[upper]) == Letters(skeleton.joint_names[lower]);
    };
    i32 above = skeleton.parent_indices[joint];
    for (u32 steps = 0u; above >= 0 && static_cast<u32>(above) < count && steps < count; ++steps) {
      const u32 at = static_cast<u32>(above);
      const BodyPart part = ClassifyJoint(skeleton.joint_names[at]);
      if (leg.hip != U32_MAX && !is_split(at, leg.hip))
        break;
      if (part == BodyPart::LowerLeg && (leg.knee == U32_MAX || is_split(at, leg.knee)))
        leg.knee = at;
      if (part == BodyPart::UpperLeg)
        leg.hip = at;
      above = skeleton.parent_indices[at];
    }
    if (leg.IsValid())
      legs[found++] = leg;
  }
  return found;
}

} /* namespace mosaic::animation */
