#include <doctest.h>

#include <mosaic/base/inplace_function.hpp>

using mosaic::InplaceFunction;

namespace {

struct DtorCounter {
  int *destroyed = nullptr;
  explicit DtorCounter(int *d) : destroyed(d) {}
  DtorCounter(const DtorCounter &) = default;
  DtorCounter &operator=(const DtorCounter &) = default;
  DtorCounter(DtorCounter &&o) noexcept : destroyed(o.destroyed) { o.destroyed = nullptr; }
  ~DtorCounter() {
    if (destroyed)
      ++*destroyed;
  }
  int operator()() const { return 7; }
};

} /* namespace */

TEST_CASE("InplaceFunction: invokes the wrapped callable with captures") {
  int x = 41;
  InplaceFunction<int(int)> f = [x](int add) { return x + add; };
  REQUIRE(static_cast<bool>(f));
  CHECK(f(1) == 42);
}

TEST_CASE("InplaceFunction: default-constructed is empty") {
  InplaceFunction<void()> f;
  CHECK(!static_cast<bool>(f));
}

TEST_CASE("InplaceFunction: move leaves the source empty and the target callable") {
  int x = 10;
  InplaceFunction<int(int)> a = [x](int add) { return x + add; };
  InplaceFunction<int(int)> b = std::move(a);

  CHECK(!static_cast<bool>(a)); /* moved-from must be empty, not double-destroy */
  REQUIRE(static_cast<bool>(b));
  CHECK(b(5) == 15);

  InplaceFunction<int(int)> c;
  c = std::move(b);
  CHECK(!static_cast<bool>(b));
  REQUIRE(static_cast<bool>(c));
  CHECK(c(0) == 10);
}

TEST_CASE("InplaceFunction: destruction runs the callable's destructor exactly "
          "once") {
  int destroyed = 0;
  {
    InplaceFunction<int()> f = DtorCounter(&destroyed);
    destroyed = 0; /* ignore temporaries from construction */
    CHECK(f() == 7);

    InplaceFunction<int()> g = std::move(f);
    CHECK(g() == 7);
    /* move transfers ownership; the moved-from slot must not also count */
  }
  CHECK(destroyed == 1);
}

TEST_CASE("InplaceFunction: copy duplicates the callable") {
  int x = 3;
  InplaceFunction<int()> a = [x]() { return x * 2; };
  InplaceFunction<int()> b = a;
  REQUIRE(static_cast<bool>(a));
  REQUIRE(static_cast<bool>(b));
  CHECK(a() == 6);
  CHECK(b() == 6);
}
