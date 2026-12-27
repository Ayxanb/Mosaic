#pragma once

#include <string_view>

#include <mosaic_internal/json_access.hpp>

namespace mosaic::detail {
/* Enforce budgets before allocating each DOM node. Root containers count as
   depth one. Keys are charged through their corresponding values. */
class BoundedDom final : public nlohmann::detail::json_sax_dom_parser<nlohmann::json> {
  using Base = nlohmann::detail::json_sax_dom_parser<nlohmann::json>;
  size_t depth = 0, left;
  const size_t limit;
  bool take() {
    if (!left)
      return false;
    --left;
    return true;
  }

public:
  BoundedDom(nlohmann::json &out, size_t max_depth, size_t max_nodes)
      : Base(out, false), left(max_nodes), limit(max_depth) {}
  bool null() { return take() && Base::null(); }
  bool boolean(bool v) { return take() && Base::boolean(v); }
  bool number_integer(number_integer_t v) { return take() && Base::number_integer(v); }
  bool number_unsigned(number_unsigned_t v) { return take() && Base::number_unsigned(v); }
  bool number_float(number_float_t v, const string_t &s) {
    return take() && Base::number_float(v, s);
  }
  bool string(string_t &s) { return take() && Base::string(s); }
  bool binary(binary_t &b) { return take() && Base::binary(b); }
  bool start_object(size_t n) { return ++depth <= limit && take() && Base::start_object(n); }
  bool start_array(size_t n) { return ++depth <= limit && take() && Base::start_array(n); }
  bool end_object() {
    --depth;
    return Base::end_object();
  }
  bool end_array() {
    --depth;
    return Base::end_array();
  }
  [[nodiscard]] size_t Remaining() const noexcept { return left; }
};

inline nlohmann::json ParseBoundedJson(std::string_view text, size_t max_depth = 128,
                                       size_t max_nodes = 1'000'000,
                                       size_t *out_remaining_nodes = nullptr) {
  nlohmann::json root;
  BoundedDom parser(root, max_depth, max_nodes);
  if (text.size() > 64u * 1024 * 1024 ||
      !nlohmann::json::sax_parse(text.begin(), text.end(), &parser))
    return nlohmann::json::value_t::discarded;
  if (out_remaining_nodes)
    *out_remaining_nodes = parser.Remaining();
  return root;
}
} /* namespace mosaic::detail */
