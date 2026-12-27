#include <array>
#include <cmath>
#include <limits>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <doctest.h>

#include <mosaic/core/simd.hpp>

using namespace mosaic;
namespace simd = core::simd;

TEST_CASE("SIMD batch frustum and AABB overlap agree with their scalar tails") {
  constexpr size_t count = 19;
  std::array<f32, count + 1> min_x{}, min_y{}, min_z{}, max_x{}, max_y{}, max_z{};
  const auto span = [](const auto &values) { return std::span(values).subspan(1); };
  const simd::AabbSoA bounds{
      .min = {span(min_x), span(min_y), span(min_z)},
      .max = {span(max_x), span(max_y), span(max_z)},
  };
  std::array<f32, count> low, high;
  low.fill(-1.0f);
  high.fill(1.0f);
  const simd::AabbSoA cube{.min = {low, low, low}, .max = {high, high, high}};
  const simd::FrustumPlanes planes{
      {{1, 0, 0, 1}, {-1, 0, 0, 1}, {0, 1, 0, 1}, {0, -1, 0, 1}, {0, 0, 1, 1}, {0, 0, -1, 1}}};
  for (size_t index = 0; index < count; ++index) {
    min_x[index + 1] = static_cast<f32>(index) - 9.0f;
    max_x[index + 1] = min_x[index + 1] + 0.5f;
  }
  min_x[1] = 5.0f;
  max_x[1] = 4.0f;
  min_x[2] = 1.0f;
  max_x[2] = 1.5f;
  min_x[3] = std::numeric_limits<f32>::quiet_NaN();

  std::array<u8, count> outside{}, overlap{};
  simd::CullFrustum(bounds, planes, outside);
  simd::OverlapAabbs(bounds, cube, overlap);
  CHECK(outside[0] == 0);
  CHECK(overlap[0] == 0);
  CHECK(outside[1] == 0);
  CHECK(overlap[1] == 1);
  CHECK(overlap[2] == 0);
  for (size_t index = 0; index < count; ++index) {
    simd::AabbSoA one_box, one_cube;
    for (size_t axis = 0; axis < 3; ++axis) {
      one_box.min[axis] = bounds.min[axis].subspan(index, 1);
      one_box.max[axis] = bounds.max[axis].subspan(index, 1);
      one_cube.min[axis] = cube.min[axis].first(1);
      one_cube.max[axis] = cube.max[axis].first(1);
    }
    u8 scalar_outside{}, scalar_overlap{};
    simd::CullFrustum(one_box, planes, {&scalar_outside, 1});
    simd::OverlapAabbs(one_box, one_cube, {&scalar_overlap, 1});
    CAPTURE(index);
    CHECK(outside[index] == scalar_outside);
    CHECK(overlap[index] == scalar_overlap);
  }
  simd::CullFrustum({}, planes, {});
  simd::OverlapAabbs({}, {}, {});
}

TEST_CASE("SIMD batch transforms compose strided records and preserve "
          "unrelated fields") {
  struct Input {
    glm::quat rotation;
    f32 sentinel = 123.0f;
    glm::vec3 scale;
    glm::vec3 position;
  };
  struct Output {
    u32 before = 7;
    glm::mat4 matrix;
    u32 after = 9;
  };
  std::array<Input, 19> input;
  std::array<Output, input.size()> output;
  for (size_t index = 0; index < input.size(); ++index) {
    const auto value = static_cast<f32>(index);
    input[index].rotation = glm::angleAxis(value * 0.1f, glm::normalize(glm::vec3(1, 2, 3)));
    input[index].scale = {-1.0f, 2.0f, value * 0.25f};
    input[index].position = {value, value + 1.0f, 3.0f - value};
  }
  simd::ComposeTrs(
      {std::as_bytes(std::span(input)), sizeof(Input), offsetof(Input, position),
       offsetof(Input, rotation), offsetof(Input, scale)},
      {std::as_writable_bytes(std::span(output)), sizeof(Output), offsetof(Output, matrix)});
  for (size_t index = 0; index < input.size(); ++index) {
    const auto &source = input[index];
    auto expected = glm::mat4_cast(source.rotation);
    expected[0] *= source.scale.x;
    expected[1] *= source.scale.y;
    expected[2] *= source.scale.z;
    expected[3] = glm::vec4(source.position, 1.0f);
    CAPTURE(index);
    CHECK(output[index].before == 7);
    CHECK(output[index].after == 9);
    for (int column = 0; column < 4; ++column) {
      for (int row = 0; row < 4; ++row)
        CHECK(std::abs(expected[column][row] - output[index].matrix[column][row]) < 0.000001f);
    }
  }
  simd::ComposeTrs({}, {});
}
