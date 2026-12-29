#include <mosaic/assets/text_table.hpp>

#include <cstddef>
#include <optional>

namespace mosaic::assets {

namespace {

[[nodiscard]] VoidResult ReadInto(base::StringMap<std::string> &texts, const Assets &assets,
                                  std::string_view language) {
  const std::string path = "lang/" + std::string(language) + ".json";
  MOSAIC_TRY_ASSIGN(const PatchedJsonResult file, assets.ResolvePatchedJson(path));
  if (!file.value.IsObject()) {
    return std::unexpected(Error{ErrorCategory::ParseFailure, path + ": expected an object"});
  }
  std::optional<std::string> wrong_key;
  file.value.View().ForEachMember([&](std::string_view key, JsonView value) {
    if (const auto text = value.AsString()) {
      texts.insert_or_assign(std::string(key), std::string(*text));
    } else if (!wrong_key) {
      wrong_key = std::string(key);
    }
  });
  if (wrong_key) {
    return std::unexpected(
        Error{ErrorCategory::ParseFailure, path + ": '" + *wrong_key + "' is not a string"});
  }
  return {};
}

} /* namespace */

Result<TextTable> TextTable::Load(const Assets &assets, std::string_view language,
                                  std::string_view fallback) {
  TextTable table;
  MOSAIC_TRY(ReadInto(table.texts_, assets, fallback));
  if (language != fallback) {
    MOSAIC_TRY(ReadInto(table.texts_, assets, language));
  }
  return table;
}

std::string TextTable::Get(std::string_view key) const {
  const auto found = texts_.find(key);
  return found != texts_.end() ? found->second : std::string(key);
}

std::string TextTable::Format(std::string_view key,
                              std::initializer_list<std::string_view> args) const {
  const std::string text = Get(key);
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0u; i < text.size(); ++i) {
    if (text[i] == '{' && i + 2u < text.size() && text[i + 2u] == '}' && text[i + 1u] >= '0' &&
        text[i + 1u] <= '9') {
      const auto index = static_cast<std::size_t>(text[i + 1u] - '0');
      if (index < args.size()) {
        out += args.begin()[index];
        i += 2u;
        continue;
      }
    }
    out += text[i];
  }
  return out;
}

} // namespace mosaic::assets
