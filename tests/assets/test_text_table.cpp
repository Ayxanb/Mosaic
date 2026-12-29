#include <doctest.h>

#include <array>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <mosaic/assets/assets.hpp>
#include <mosaic/assets/text_table.hpp>

#include "fuzz/fuzz_mem_zip.hpp"

namespace {

struct File {
  std::string_view path;
  std::string_view text;
};

template <std::size_t N>
[[nodiscard]] std::vector<std::uint8_t> MakePack(const std::array<File, N> &files) {
  std::vector<mosaic::fuzz::MemZipEntry> entries;
  for (const File &file : files) {
    entries.push_back(
        {file.path,
         std::span(reinterpret_cast<const std::uint8_t *>(file.text.data()), file.text.size())});
  }
  return mosaic::fuzz::MakeStoredZip(entries);
}

} /* namespace */

TEST_CASE("TextTable reads a language over its fallback and lets a pack patch both") {
  using mosaic::assets::TextTable;
  const auto base = MakePack(std::array{
      File{"lang/en.json", R"({"quit":"Quit","score":"Coins {0} / {1}","hint":"Hint"})"},
      File{"lang/de.json", R"({"quit":"Beenden","score":"{1} M\u00FCnzen, {0} davon da {2}"})"},
      File{"lang/bad.json", R"({"quit":3})"},
      File{"lang/list.json", R"(["quit"])"},
  });
  const auto mod = MakePack(std::array{
      File{"lang/de.json", R"({"quit":"Verlassen"})"},
      File{"lang/fr.json", R"({"quit":"Quitter"})"},
  });
  mosaic::Assets assets;
  REQUIRE(assets.MountZipMemory("base", base, 0));

  const auto english = TextTable::Load(assets, "en");
  REQUIRE(english);
  CHECK(english->Get("quit") == "Quit");
  CHECK(english->Get("no.such.key") == "no.such.key");
  CHECK(english->Format("score", {"3", "8"}) == "Coins 3 / 8");

  REQUIRE(assets.MountZipMemory("mod", mod, 10));
  const auto german = TextTable::Load(assets, "de");
  REQUIRE(german);
  CHECK(german->Get("quit") == "Verlassen");
  CHECK(german->Get("hint") == "Hint");
  /* Arguments keep braces of their own, and {2} has no argument. */
  CHECK(german->Format("score", {"{1}", "8"}) == "8 M\u00FCnzen, {1} davon da {2}");
  const auto french = TextTable::Load(assets, "fr");
  REQUIRE(french);
  CHECK(french->Get("quit") == "Quitter");

  CHECK_FALSE(TextTable::Load(assets, "xx"));
  CHECK_FALSE(TextTable::Load(assets, "../en"));
  CHECK_FALSE(TextTable::Load(assets, "list"));
  const auto bad = TextTable::Load(assets, "bad");
  REQUIRE_FALSE(bad);
  CHECK(bad.error().message.find("quit") != std::string::npos);
}
