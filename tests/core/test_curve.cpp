#include <doctest.h>

#include <mosaic/core/curve.hpp>

using namespace mosaic::core;

TEST_CASE("Curve: empty and single-key evaluate to a flat value") {
  Curve c;
  CHECK(c.Evaluate(0.5f) == doctest::Approx(0.0f));

  c.AddKey(1.0f, 5.0f);
  CHECK(c.Evaluate(-10.0f) == doctest::Approx(5.0f));
  CHECK(c.Evaluate(10.0f) == doctest::Approx(5.0f));
}

TEST_CASE("Curve: AddKey keeps keys sorted regardless of insertion order") {
  Curve c;
  c.AddKey(1.0f, 10.0f);
  c.AddKey(0.0f, 0.0f);
  c.AddKey(0.5f, 5.0f);

  REQUIRE(c.keys.size() == 3);
  CHECK(c.keys[0].time == doctest::Approx(0.0f));
  CHECK(c.keys[1].time == doctest::Approx(0.5f));
  CHECK(c.keys[2].time == doctest::Approx(1.0f));
}

TEST_CASE("Curve: linear interpolation") {
  Curve c;
  c.AddKey(0.0f, 0.0f, CurveInterp::Linear);
  c.AddKey(2.0f, 10.0f, CurveInterp::Linear);

  CHECK(c.Evaluate(0.0f) == doctest::Approx(0.0f));
  CHECK(c.Evaluate(1.0f) == doctest::Approx(5.0f));
  CHECK(c.Evaluate(2.0f) == doctest::Approx(10.0f));
  /* out of range clamps to the endpoint value */
  CHECK(c.Evaluate(-5.0f) == doctest::Approx(0.0f));
  CHECK(c.Evaluate(5.0f) == doctest::Approx(10.0f));
}

TEST_CASE("Curve: constant interpolation holds the segment-start value") {
  Curve c;
  c.AddKey(0.0f, 1.0f, CurveInterp::Constant);
  c.AddKey(1.0f, 9.0f, CurveInterp::Constant);

  CHECK(c.Evaluate(0.0f) == doctest::Approx(1.0f));
  CHECK(c.Evaluate(0.99f) == doctest::Approx(1.0f));
  CHECK(c.Evaluate(1.0f) == doctest::Approx(9.0f)); /* at/after the second key, that key wins */
}

TEST_CASE("Curve: cubic Hermite passes through keys and honors zero tangents "
          "as flat") {
  Curve c;
  c.AddKey(0.0f, 0.0f, CurveInterp::Cubic);
  c.AddKey(1.0f, 1.0f, CurveInterp::Cubic);

  /* Both tangents default to 0 - this degenerates to an S-curve
     (ease-in/ease-out), still passing exactly through both endpoints and
     staying within [0,1] between them. */
  CHECK(c.Evaluate(0.0f) == doctest::Approx(0.0f));
  CHECK(c.Evaluate(1.0f) == doctest::Approx(1.0f));
  const f32 mid = c.Evaluate(0.5f);
  CHECK(mid > 0.0f);
  CHECK(mid < 1.0f);
}

TEST_CASE("Curve: RemoveKey drops exactly the requested index") {
  Curve c;
  c.AddKey(0.0f, 0.0f);
  c.AddKey(1.0f, 1.0f);
  c.AddKey(2.0f, 2.0f);

  c.RemoveKey(1);
  REQUIRE(c.keys.size() == 2);
  CHECK(c.keys[0].time == doctest::Approx(0.0f));
  CHECK(c.keys[1].time == doctest::Approx(2.0f));
}

TEST_CASE("Curve: SortKeys recovers order after an out-of-order external edit") {
  Curve c;
  c.AddKey(0.0f, 0.0f);
  c.AddKey(1.0f, 1.0f);
  c.keys[0].time = 5.0f; /* simulate a drag in the host widget moving a key past
                            its neighbor */
  c.SortKeys();

  CHECK(c.keys[0].time == doctest::Approx(1.0f));
  CHECK(c.keys[1].time == doctest::Approx(5.0f));
}
