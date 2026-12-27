#pragma once

// InplaceFunction: fixed-capacity, allocation-free std::function replacement
// for job callables.
#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>

#include <mosaic/base/defines.hpp>

namespace mosaic {

namespace detail {

struct InplaceOps {
  void (*copy)(void *dst, const void *src);
  void (*move)(void *dst, void *src);
  void (*destroy)(void *);
};

template <typename Fn> void InplaceCopyFn(void *dst, const void *src) {
  new (dst) Fn(*std::launder(static_cast<const Fn *>(src)));
}

template <typename Fn> void InplaceMoveFn(void *dst, void *src) {
  new (dst) Fn(std::move(*std::launder(static_cast<Fn *>(src))));
  std::launder(static_cast<Fn *>(src))->~Fn();
}

template <typename Fn> void InplaceDestroyFn(void *s) { std::launder(static_cast<Fn *>(s))->~Fn(); }

template <typename Fn> const InplaceOps *GetInplaceOps() noexcept {
  if constexpr (std::is_copy_constructible_v<Fn>) {
    static constexpr InplaceOps kOps{&InplaceCopyFn<Fn>, &InplaceMoveFn<Fn>, &InplaceDestroyFn<Fn>};
    return &kOps;
  } else {
    static constexpr InplaceOps kOps{nullptr, &InplaceMoveFn<Fn>, &InplaceDestroyFn<Fn>};
    return &kOps;
  }
}

} // namespace detail

/// std::function replacement that stores the callable in N bytes, never allocating; a larger
/// callable is a compile error. Constructing from a null function pointer gives an empty object,
/// and calling an empty object fails MOSAIC_CHECK. Copying one that holds a non-copyable callable
/// also fails MOSAIC_CHECK. A moved-from object is empty. Not thread-safe. The `R(Args...) const`
/// form additionally requires the callable to be const-invocable.
template <typename Sig, u64 N = 64> struct InplaceFunction;

template <typename R, typename... Args, u64 N> struct InplaceFunction<R(Args...), N> {
private:
  using InvokeFn = R (*)(void *, Args...);

  alignas(alignof(std::max_align_t)) mutable std::byte storage[N];
  InvokeFn invoke = nullptr;
  const detail::InplaceOps *ops = nullptr;

public:
  InplaceFunction() noexcept = default;

  template <typename F,
            typename = std::enable_if_t<!std::is_same_v<std::decay_t<F>, InplaceFunction>>>
  InplaceFunction(F &&f) noexcept(std::is_nothrow_constructible_v<std::decay_t<F>, F>) {
    using Fn = std::decay_t<F>;
    static_assert(sizeof(Fn) <= N, "callable too large for InplaceFunction - "
                                   "increase N or reduce captures");
    static_assert(alignof(Fn) <= alignof(std::max_align_t),
                  "callable alignment exceeds InplaceFunction storage alignment");

    if constexpr (std::is_pointer_v<Fn> && !std::is_function_v<std::remove_reference_t<F>>)
      if (f == nullptr)
        return;
    new (storage) Fn(std::forward<F>(f));

    invoke = [](void *s, Args... args) -> R {
      return (*std::launder(static_cast<Fn *>(s)))(std::forward<Args>(args)...);
    };
    ops = detail::GetInplaceOps<Fn>();
  }

  ~InplaceFunction() noexcept {
    if (ops)
      ops->destroy(storage);
  }

  InplaceFunction(const InplaceFunction &o) {
    MOSAIC_CHECK(!o.invoke || (o.ops && o.ops->copy),
                 "copying InplaceFunction wrapping a non-copyable callable");
    // Non-copyable callable: degrade to an EMPTY function rather than copying
    // the dispatch pointers without constructing storage - invoking (or
    // destroying) that would run the callable on garbage bytes in release
    // builds.
    if (!o.invoke || !o.ops || !o.ops->copy)
      return;
    o.ops->copy(storage, o.storage);
    invoke = o.invoke;
    ops = o.ops;
  }

  InplaceFunction &operator=(const InplaceFunction &o) {
    if (this != &o) {
      // Construct into temporary aligned stack storage before clearing and
      // destroying *this so self-referential assignment (where `o` is owned by
      // `*this`) cannot trigger use-after-free.
      alignas(alignof(std::max_align_t)) std::byte tmp_storage[N];
      InvokeFn tmp_invoke = nullptr;
      const detail::InplaceOps *tmp_ops = nullptr;

      MOSAIC_CHECK(!o.invoke || (o.ops && o.ops->copy),
                   "copying InplaceFunction wrapping a non-copyable callable");
      if (o.invoke && o.ops && o.ops->copy) {
        o.ops->copy(tmp_storage, o.storage);
        tmp_invoke = o.invoke;
        tmp_ops = o.ops;
      }

      const detail::InplaceOps *old_ops = ops;
      invoke = nullptr;
      ops = nullptr;
      if (old_ops)
        old_ops->destroy(storage);

      if (tmp_ops) {
        tmp_ops->move(storage, tmp_storage);
        invoke = tmp_invoke;
        ops = tmp_ops;
      }
    }
    return *this;
  }

  InplaceFunction(InplaceFunction &&o) noexcept : invoke(o.invoke), ops(o.ops) {
    if (ops) {
      ops->move(storage, o.storage);
      o.invoke = nullptr;
      o.ops = nullptr;
    }
  }

  InplaceFunction &operator=(InplaceFunction &&o) noexcept {
    if (this != &o) {
      // Fast path when *this is empty: o cannot be owned by *this, so move
      // directly into storage with a single move and zero stack temporary.
      if (!ops) {
        if (o.ops) {
          o.ops->move(storage, o.storage);
          invoke = o.invoke;
          ops = o.ops;
          o.invoke = nullptr;
          o.ops = nullptr;
        }
        return *this;
      }

      // Move `o` into temporary aligned stack storage first, then clear vtable
      // and destroy `*this`, then move from temp into `storage` so assignment
      // from an object owned by `*this` is safe.
      alignas(alignof(std::max_align_t)) std::byte tmp_storage[N];
      InvokeFn tmp_invoke = o.invoke;
      const detail::InplaceOps *tmp_ops = o.ops;

      if (tmp_ops) {
        tmp_ops->move(tmp_storage, o.storage);
        o.invoke = nullptr;
        o.ops = nullptr;
      }

      const detail::InplaceOps *old_ops = ops;
      invoke = nullptr;
      ops = nullptr;
      old_ops->destroy(storage);

      if (tmp_ops) {
        tmp_ops->move(storage, tmp_storage);
        invoke = tmp_invoke;
        ops = tmp_ops;
      }
    }
    return *this;
  }

  MOSAIC_INLINE R operator()(Args... args) {
    MOSAIC_CHECK(invoke != nullptr, "Calling empty InplaceFunction");
    return invoke(storage, std::forward<Args>(args)...);
  }

  MOSAIC_INLINE R operator()(Args... args) const {
    MOSAIC_CHECK(invoke != nullptr, "Calling empty InplaceFunction");
    return invoke(storage, std::forward<Args>(args)...);
  }

  [[nodiscard]] MOSAIC_INLINE explicit operator bool() const noexcept { return invoke != nullptr; }
};

/// Strictly const-invocable specialization: enforces const-invocability of the wrapped callable at
/// compile time and never mutates storage on invocation.
template <typename R, typename... Args, u64 N> struct InplaceFunction<R(Args...) const, N> {
private:
  using InvokeFn = R (*)(const void *, Args...);

  alignas(alignof(std::max_align_t)) std::byte storage[N];
  InvokeFn invoke = nullptr;
  const detail::InplaceOps *ops = nullptr;

public:
  InplaceFunction() noexcept = default;

  template <typename F,
            typename = std::enable_if_t<!std::is_same_v<std::decay_t<F>, InplaceFunction>>>
  InplaceFunction(F &&f) noexcept(std::is_nothrow_constructible_v<std::decay_t<F>, F>) {
    using Fn = std::decay_t<F>;
    static_assert(sizeof(Fn) <= N, "callable too large for InplaceFunction - "
                                   "increase N or reduce captures");
    static_assert(alignof(Fn) <= alignof(std::max_align_t),
                  "callable alignment exceeds InplaceFunction storage alignment");
    static_assert(std::is_invocable_r_v<R, const Fn &, Args...>,
                  "callable must be const-invocable for InplaceFunction<R(Args...) const>");

    if constexpr (std::is_pointer_v<Fn> && !std::is_function_v<std::remove_reference_t<F>>)
      if (f == nullptr)
        return;
    new (storage) Fn(std::forward<F>(f));

    invoke = [](const void *s, Args... args) -> R {
      return (*std::launder(static_cast<const Fn *>(s)))(std::forward<Args>(args)...);
    };
    ops = detail::GetInplaceOps<Fn>();
  }

  ~InplaceFunction() noexcept {
    if (ops)
      ops->destroy(storage);
  }

  InplaceFunction(const InplaceFunction &o) {
    MOSAIC_CHECK(!o.invoke || (o.ops && o.ops->copy),
                 "copying InplaceFunction wrapping a non-copyable callable");
    if (!o.invoke || !o.ops || !o.ops->copy)
      return;
    o.ops->copy(storage, o.storage);
    invoke = o.invoke;
    ops = o.ops;
  }

  InplaceFunction &operator=(const InplaceFunction &o) {
    if (this != &o) {
      alignas(alignof(std::max_align_t)) std::byte tmp_storage[N];
      InvokeFn tmp_invoke = nullptr;
      const detail::InplaceOps *tmp_ops = nullptr;

      MOSAIC_CHECK(!o.invoke || (o.ops && o.ops->copy),
                   "copying InplaceFunction wrapping a non-copyable callable");
      if (o.invoke && o.ops && o.ops->copy) {
        o.ops->copy(tmp_storage, o.storage);
        tmp_invoke = o.invoke;
        tmp_ops = o.ops;
      }

      const detail::InplaceOps *old_ops = ops;
      invoke = nullptr;
      ops = nullptr;
      if (old_ops)
        old_ops->destroy(storage);

      if (tmp_ops) {
        tmp_ops->move(storage, tmp_storage);
        invoke = tmp_invoke;
        ops = tmp_ops;
      }
    }
    return *this;
  }

  InplaceFunction(InplaceFunction &&o) noexcept : invoke(o.invoke), ops(o.ops) {
    if (ops) {
      ops->move(storage, o.storage);
      o.invoke = nullptr;
      o.ops = nullptr;
    }
  }

  InplaceFunction &operator=(InplaceFunction &&o) noexcept {
    if (this != &o) {
      // Fast path when *this is empty: o cannot be owned by *this, so move
      // directly into storage with a single move and zero stack temporary.
      if (!ops) {
        if (o.ops) {
          o.ops->move(storage, o.storage);
          invoke = o.invoke;
          ops = o.ops;
          o.invoke = nullptr;
          o.ops = nullptr;
        }
        return *this;
      }

      alignas(alignof(std::max_align_t)) std::byte tmp_storage[N];
      InvokeFn tmp_invoke = o.invoke;
      const detail::InplaceOps *tmp_ops = o.ops;

      if (tmp_ops) {
        tmp_ops->move(tmp_storage, o.storage);
        o.invoke = nullptr;
        o.ops = nullptr;
      }

      const detail::InplaceOps *old_ops = ops;
      invoke = nullptr;
      ops = nullptr;
      old_ops->destroy(storage);

      if (tmp_ops) {
        tmp_ops->move(storage, tmp_storage);
        invoke = tmp_invoke;
        ops = tmp_ops;
      }
    }
    return *this;
  }

  MOSAIC_INLINE R operator()(Args... args) const {
    MOSAIC_CHECK(invoke != nullptr, "Calling empty InplaceFunction");
    return invoke(storage, std::forward<Args>(args)...);
  }

  [[nodiscard]] MOSAIC_INLINE explicit operator bool() const noexcept { return invoke != nullptr; }
};

} // namespace mosaic
