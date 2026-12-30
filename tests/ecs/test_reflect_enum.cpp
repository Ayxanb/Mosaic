#include <doctest.h>

#include <string_view>

#include <mosaic/base/defines.hpp> /* global scalar aliases (u8, ...) */
#include <mosaic/base/reflect.hpp>
#include <mosaic/serialize/component_metadata.hpp>

using mosaic::EnumName;
using mosaic::EnumReflect;
using mosaic::EnumValue;

/* Non-contiguous values on purpose: lookups must be by value, not by index. */
enum class Color : u8 { Red = 0, Green = 5, Blue = 200 };
MOSAIC_REFLECT_ENUM(Color, Red, Green, Blue)

/* An enum without MOSAIC_REFLECT_ENUM stays "not reflected". */
enum class Unregistered : u8 { A, B };

TEST_CASE("MOSAIC_REFLECT_ENUM exposes entries and reflected flag") {
  CHECK(EnumReflect<Color>::reflected);
  CHECK(EnumReflect<Color>::Entries().size() == 3);
  CHECK_FALSE(EnumReflect<Unregistered>::reflected);
}

TEST_CASE("EnumName maps values to names, including non-contiguous values") {
  CHECK(std::string_view(EnumName(Color::Red)) == "Red");
  CHECK(std::string_view(EnumName(Color::Green)) == "Green");
  CHECK(std::string_view(EnumName(Color::Blue)) == "Blue");
}

TEST_CASE("EnumName returns empty for unknown values and unreflected enums") {
  CHECK(std::string_view(EnumName(static_cast<Color>(99))).empty());
  CHECK(std::string_view(EnumName(Unregistered::A)).empty());
}

TEST_CASE("EnumValue maps names back to values") {
  Color v{};
  CHECK(EnumValue("Blue", v));
  CHECK(v == Color::Blue);
  CHECK(EnumValue("Red", v));
  CHECK(v == Color::Red);
}

TEST_CASE("EnumValue rejects unknown names and leaves the output untouched") {
  Color v = Color::Green;
  CHECK_FALSE(EnumValue("Magenta", v));
  CHECK(v == Color::Green); /* unchanged */

  Unregistered u = Unregistered::B;
  CHECK_FALSE(EnumValue("A", u));
  CHECK(u == Unregistered::B);
}

/* Two MOSAIC_REFLECT_ENUM'd types with the same enumerator NAMES but different
   ordinals - stands in for a MOSAIC_REFLECT_ENUM list reordered between builds (the
   exact scenario the REFLECTED codec's enum-by-name storage exists to survive).
 */
enum class RankA : u8 { Bronze = 0, Silver = 1, Gold = 2 };
MOSAIC_REFLECT_ENUM(RankA, Bronze, Silver, Gold)
enum class RankB : u8 { Gold = 0, Silver = 1, Bronze = 2 };
MOSAIC_REFLECT_ENUM(RankB, Gold, Silver, Bronze)

struct RankHolderA {
  RankA rank = RankA::Bronze;
};
MOSAIC_REFLECT_COMPONENT(RankHolderA, rank)
struct RankHolderB {
  RankB rank = RankB::Bronze;
};
MOSAIC_REFLECT_COMPONENT(RankHolderB, rank)

TEST_CASE("Reflected enum fields hash by name, immune to enumerator reordering") {
  using mosaic::serialize::ComponentFieldType;
  using mosaic::serialize::ComponentNameHash;
  using mosaic::serialize::DescribeComponent;

  const auto descA = DescribeComponent<RankHolderA>("rank_holder_a", "RankHolderA", "Test", 0);
  REQUIRE(descA.fields.size() == 1);
  REQUIRE(descA.fields[0].type == ComponentFieldType::Enum);
  REQUIRE(descA.fields[0].enum_hash != nullptr);

  RankA gold_a = RankA::Gold;
  const u64 hash = descA.fields[0].enum_hash(&gold_a);
  CHECK(hash == ComponentNameHash("Gold"));

  const auto descB = DescribeComponent<RankHolderB>("rank_holder_b", "RankHolderB", "Test", 0);
  REQUIRE(descB.fields[0].enum_from_hash != nullptr);

  /* RankB::Gold's ordinal (0) differs from RankA::Gold's (2) - decoding the
     SAME hash through RankB must still land on Gold, proving the wire value is
     name-derived, not ordinal-derived. */
  RankB decoded = RankB::Bronze;
  descB.fields[0].enum_from_hash(&decoded, hash);
  CHECK(decoded == RankB::Gold);
}

TEST_CASE("Reflected enum fields with no matching name leave the field untouched") {
  using mosaic::serialize::DescribeComponent;

  const auto descA = DescribeComponent<RankHolderA>("rank_holder_a2", "RankHolderA", "Test", 0);
  RankA unknown_value = static_cast<RankA>(99);
  const u64 hash = descA.fields[0].enum_hash(&unknown_value);
  CHECK(hash == 0u); /* no registered name for 99 */

  const auto descB = DescribeComponent<RankHolderB>("rank_holder_b2", "RankHolderB", "Test", 0);
  RankB decoded = RankB::Silver;
  descB.fields[0].enum_from_hash(&decoded, hash);
  CHECK(decoded == RankB::Silver); /* unmatched hash: field keeps its prior value */
}
