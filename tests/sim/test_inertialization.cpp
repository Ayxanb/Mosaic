#include <doctest.h>

#include <mosaic/animation/inertialization.hpp>

#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>

/* The subtlest math in the system: verify the cubic offset decay's boundary
   conditions and C1 continuity, the quat<->rotation-vector round trip, and that
   the per-joint Inertializer reproduces the previous pose at t=0 and reaches
   the target at the end of the blend. */

namespace anim = mosaic::animation;

TEST_CASE("Inertialize: cubic offset hits its boundary conditions") {
  const f32 x0 = 1.0f, v0 = 2.0f, T = 0.5f;
  CHECK(anim::InertializeScalar(x0, v0, 0.0f, T) == doctest::Approx(x0));       /* x(0)=x0 */
  CHECK(anim::InertializeScalar(x0, v0, T, T) == doctest::Approx(0.0f));        /* x(T)=0  */
  CHECK(anim::InertializeScalar(x0, v0, 2.0f * T, T) == doctest::Approx(0.0f)); /* clamped past T */
}

TEST_CASE("Inertialize: cubic is C1 (velocity v0 at start, 0 at end)") {
  const f32 x0 = 1.0f, v0 = 3.0f, T = 0.4f, h = 1e-4f;
  const f32 v_start =
      (anim::InertializeScalar(x0, v0, h, T) - anim::InertializeScalar(x0, v0, 0, T)) / h;
  CHECK(v_start == doctest::Approx(v0).epsilon(0.01)); /* x'(0) ≈ v0 */

  const f32 v_end =
      (anim::InertializeScalar(x0, v0, T, T) - anim::InertializeScalar(x0, v0, T - h, T)) / h;
  CHECK(v_end == doctest::Approx(0.0f).epsilon(0.02)); /* x'(T) ≈ 0 */
}

TEST_CASE("Inertialize: quat <-> rotation-vector round trips a 90° yaw") {
  const glm::quat q = glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0));
  const glm::vec3 rv = anim::QuatToRotVec(q);
  const glm::quat q2 = anim::RotVecToQuat(rv);
  const glm::vec3 a = q * glm::vec3(1, 0, 0);
  const glm::vec3 b = q2 * glm::vec3(1, 0, 0);
  CHECK(b.x == doctest::Approx(a.x).epsilon(0.001));
  CHECK(b.z == doctest::Approx(a.z).epsilon(0.001));
}

TEST_CASE("Inertialize: pose blend reproduces prev at t=0 and target at the end") {
  anim::Pose prev, prev2, target;
  prev.joints = {{glm::vec3(1, 0, 0), glm::quat(1, 0, 0, 0), glm::vec3(1)}};
  prev2.joints = {{glm::vec3(0.9f, 0, 0), glm::quat(1, 0, 0, 0), glm::vec3(1)}};
  target.joints = {{glm::vec3(0, 0, 0), glm::quat(1, 0, 0, 0), glm::vec3(1)}};

  anim::Inertializer in;
  in.Begin(prev, prev2, /*dt_prev=*/0.1f, target, /*duration=*/0.5f);
  CHECK(in.Active());

  anim::Pose out;
  in.Apply(target, 0.0f, out); /* elapsed 0 -> reproduce prev */
  CHECK(out[0].t.x == doctest::Approx(1.0f));

  in.Apply(target, 0.5f, out); /* elapsed ≥ duration -> target */
  CHECK(out[0].t.x == doctest::Approx(0.0f));
  CHECK_FALSE(in.Active());
}
