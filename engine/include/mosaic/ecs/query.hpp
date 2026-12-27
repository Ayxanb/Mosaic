#pragma once
#include <mosaic/core/module_id.hpp>

// Hybrid Archetype + SparseSet query engine with compile-time term
// classification, With/Without/Added/Changed filters, const & Mut<T> change
// tracking, per-archetype cached column-pointer iteration, hoisted SparseSet*
// lookups, contiguous ForEachTable spans, parallel chunk execution, const
// World::View<const T...> support, and graph-versioned CachedQuery.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <iterator>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <mosaic/base/check.hpp>
#include <mosaic/base/defines.hpp>
#include <mosaic/core/jobsystem.hpp>
#include <mosaic/ecs/component_id.hpp>
#include <mosaic/ecs/component_storage.hpp>
#include <mosaic/ecs/component_traits.hpp>
#include <mosaic/ecs/detail/archetype_storage.hpp>
#include <mosaic/ecs/detail/sparse_set.hpp>
#include <mosaic/ecs/profiling.hpp>

namespace mosaic::ecs {

namespace detail {

template <typename... Ts> struct TypeList {
  static constexpr size_t kSize = sizeof...(Ts);
};

template <typename List, typename T> struct TypeListContains : std::false_type {};

template <typename... Ts, typename T>
struct TypeListContains<TypeList<Ts...>, T> : std::bool_constant<(std::is_same_v<Ts, T> || ...)> {};

template <typename List, typename T> struct TypeListAppendUnique {
  using Type = List;
};

template <typename... Ts, typename T> struct TypeListAppendUnique<TypeList<Ts...>, T> {
  using Type = std::conditional_t<TypeListContains<TypeList<Ts...>, T>::value, TypeList<Ts...>,
                                  TypeList<Ts..., T>>;
};

template <typename List, typename T> struct TypeListAppend {
  using Type = List;
};

template <typename... Ts, typename T> struct TypeListAppend<TypeList<Ts...>, T> {
  using Type = TypeList<Ts..., T>;
};

template <typename ListA, typename ListB> struct TypeListConcatUnique;

template <typename ListA> struct TypeListConcatUnique<ListA, TypeList<>> {
  using Type = ListA;
};

template <typename ListA, typename Head, typename... Tail>
struct TypeListConcatUnique<ListA, TypeList<Head, Tail...>> {
  using Next = typename TypeListAppendUnique<ListA, Head>::Type;
  using Type = typename TypeListConcatUnique<Next, TypeList<Tail...>>::Type;
};

template <typename T> struct IsMutWrapper : std::false_type {};
template <typename T> struct IsMutWrapper<Mut<T>> : std::true_type {};

template <typename T> struct IsWithTag : std::false_type {};
template <typename... Ts> struct IsWithTag<With<Ts...>> : std::true_type {};

template <typename T> struct IsWithoutTag : std::false_type {};
template <typename... Ts> struct IsWithoutTag<Without<Ts...>> : std::true_type {};

template <typename T> struct IsAddedTag : std::false_type {};
template <typename T> struct IsAddedTag<Added<T>> : std::true_type {};

template <typename T> struct IsChangedTag : std::false_type {};
template <typename T> struct IsChangedTag<Changed<T>> : std::true_type {};

template <typename T>
inline constexpr bool kIsFilterTag =
    IsWithTag<T>::value || IsWithoutTag<T>::value || IsAddedTag<T>::value || IsChangedTag<T>::value;

// Strips const/Mut<T> to recover the underlying component type.
template <typename Term> struct DataTermInfo {
  using RawType = std::remove_cvref_t<Term>;
  static constexpr bool kIsConst = std::is_const_v<std::remove_reference_t<Term>>;
  static constexpr bool kIsMutProxy = false;
  static constexpr StorageMode kStorage = ComponentStorageMode<RawType>();
  using ResultType = std::conditional_t<kIsConst, const RawType &, RawType &>;
  using SpanType = std::conditional_t<kIsConst, std::span<const RawType>, std::span<RawType>>;
};

// Atomic-safe lazy change-tracking proxy backed by std::atomic<u32> summary
// ticks with monotonic CAS updates.
template <typename T> class MutProxy {
public:
  using ValueType = T;

  constexpr MutProxy(T &value, u32 *row_changed_tick, std::atomic<u32> *summary_changed_tick,
                     u32 current_tick, std::atomic<u32> *arch_changed_tick = nullptr) noexcept
      : value_(&value), row_changed_tick_(row_changed_tick),
        summary_changed_tick_(summary_changed_tick), arch_changed_tick_(arch_changed_tick),
        current_tick_(current_tick) {}

  [[nodiscard]] MOSAIC_INLINE const T &Read() const noexcept { return *value_; }
  [[nodiscard]] MOSAIC_INLINE const T *operator->() const noexcept { return value_; }
  [[nodiscard]] MOSAIC_INLINE const T &operator*() const noexcept { return *value_; }

  [[nodiscard]] MOSAIC_INLINE T &Write() noexcept {
    if (row_changed_tick_)
      *row_changed_tick_ = current_tick_;
    if (summary_changed_tick_)
      UpdateMaxChangedTick(*summary_changed_tick_, current_tick_);
    if (arch_changed_tick_)
      UpdateMaxChangedTick(*arch_changed_tick_, current_tick_);
    return *value_;
  }

  [[nodiscard]] MOSAIC_INLINE u32 ChangedTick() const noexcept {
    return row_changed_tick_ ? *row_changed_tick_ : 0u;
  }

private:
  T *value_ = nullptr;
  u32 *row_changed_tick_ = nullptr;
  std::atomic<u32> *summary_changed_tick_ = nullptr;
  std::atomic<u32> *arch_changed_tick_ = nullptr;
  u32 current_tick_ = 1u;
};

template <typename T> struct DataTermInfo<Mut<T>> {
  using RawType = std::remove_cvref_t<T>;
  static constexpr bool kIsConst = false;
  static constexpr bool kIsMutProxy = true;
  static constexpr StorageMode kStorage = ComponentStorageMode<RawType>();
  using ResultType = MutProxy<RawType>;
  using SpanType = std::span<RawType>;
};

template <typename List> struct AllDataTermsConst;

template <typename... DataTs>
struct AllDataTermsConst<TypeList<DataTs...>>
    : std::bool_constant<(DataTermInfo<DataTs>::kIsConst && ...)> {};

template <typename List, StorageMode Mode> struct FilterByStorage;

template <StorageMode Mode> struct FilterByStorage<TypeList<>, Mode> {
  using Type = TypeList<>;
};

template <typename Head, typename... Tail, StorageMode Mode>
struct FilterByStorage<TypeList<Head, Tail...>, Mode> {
  using Rest = typename FilterByStorage<TypeList<Tail...>, Mode>::Type;
  using Type = std::conditional_t<ComponentStorageMode<Head>() == Mode,
                                  typename TypeListConcatUnique<TypeList<Head>, Rest>::Type, Rest>;
};

// Accumulates all term categories in one pass over Query<Terms...>.
template <typename DataL, typename ReqL, typename ExclL, typename AddL, typename ChgL,
          typename... Remaining>
struct ParseQueryTerms {
  using DataTerms = DataL;
  using RequiredTypes = ReqL;
  using ExcludedTypes = ExclL;
  using AddedTypes = AddL;
  using ChangedTypes = ChgL;
};

template <typename DataL, typename ReqL, typename ExclL, typename AddL, typename ChgL,
          typename... Ts, typename... Rest>
struct ParseQueryTerms<DataL, ReqL, ExclL, AddL, ChgL, With<Ts...>, Rest...>
    : ParseQueryTerms<
          DataL, typename TypeListConcatUnique<ReqL, TypeList<std::remove_cvref_t<Ts>...>>::Type,
          ExclL, AddL, ChgL, Rest...> {};

template <typename DataL, typename ReqL, typename ExclL, typename AddL, typename ChgL,
          typename... Ts, typename... Rest>
struct ParseQueryTerms<DataL, ReqL, ExclL, AddL, ChgL, Without<Ts...>, Rest...>
    : ParseQueryTerms<
          DataL, ReqL,
          typename TypeListConcatUnique<ExclL, TypeList<std::remove_cvref_t<Ts>...>>::Type, AddL,
          ChgL, Rest...> {};

template <typename DataL, typename ReqL, typename ExclL, typename AddL, typename ChgL, typename T,
          typename... Rest>
struct ParseQueryTerms<DataL, ReqL, ExclL, AddL, ChgL, Added<T>, Rest...>
    : ParseQueryTerms<DataL, typename TypeListAppendUnique<ReqL, std::remove_cvref_t<T>>::Type,
                      ExclL, typename TypeListAppendUnique<AddL, std::remove_cvref_t<T>>::Type,
                      ChgL, Rest...> {};

template <typename DataL, typename ReqL, typename ExclL, typename AddL, typename ChgL, typename T,
          typename... Rest>
struct ParseQueryTerms<DataL, ReqL, ExclL, AddL, ChgL, Changed<T>, Rest...>
    : ParseQueryTerms<DataL, typename TypeListAppendUnique<ReqL, std::remove_cvref_t<T>>::Type,
                      ExclL, AddL,
                      typename TypeListAppendUnique<ChgL, std::remove_cvref_t<T>>::Type, Rest...> {
};

template <typename DataL, typename ReqL, typename ExclL, typename AddL, typename ChgL,
          typename Term, typename... Rest>
struct ParseQueryTerms<DataL, ReqL, ExclL, AddL, ChgL, Term, Rest...>
    : ParseQueryTerms<
          typename TypeListAppend<DataL, Term>::Type,
          typename TypeListAppendUnique<ReqL, typename DataTermInfo<Term>::RawType>::Type, ExclL,
          AddL, ChgL, Rest...> {};

template <typename... Terms> struct QuerySpec {
  using Parsed =
      ParseQueryTerms<TypeList<>, TypeList<>, TypeList<>, TypeList<>, TypeList<>, Terms...>;
  using DataTerms = typename Parsed::DataTerms;
  using RequiredTypes = typename Parsed::RequiredTypes;
  using ExcludedTypes = typename Parsed::ExcludedTypes;
  using AddedTypes = typename Parsed::AddedTypes;
  using ChangedTypes = typename Parsed::ChangedTypes;

  using RequiredArch = typename FilterByStorage<RequiredTypes, StorageMode::Archetype>::Type;
  using RequiredSparse = typename FilterByStorage<RequiredTypes, StorageMode::Sparse>::Type;
  using ExcludedArch = typename FilterByStorage<ExcludedTypes, StorageMode::Archetype>::Type;
  using ExcludedSparse = typename FilterByStorage<ExcludedTypes, StorageMode::Sparse>::Type;
  using AddedArch = typename FilterByStorage<AddedTypes, StorageMode::Archetype>::Type;
  using AddedSparse = typename FilterByStorage<AddedTypes, StorageMode::Sparse>::Type;
  using ChangedArch = typename FilterByStorage<ChangedTypes, StorageMode::Archetype>::Type;
  using ChangedSparse = typename FilterByStorage<ChangedTypes, StorageMode::Sparse>::Type;

  static constexpr bool kArchetypeDriven = (RequiredArch::kSize > 0u);
  static constexpr bool kHasSparseFilter =
      (RequiredSparse::kSize > 0u) || (ExcludedSparse::kSize > 0u);
  static constexpr bool kHasTickFilter = (AddedTypes::kSize > 0u) || (ChangedTypes::kSize > 0u);
  static constexpr bool kHasRowFilters = kHasSparseFilter || kHasTickFilter;
  static constexpr bool kIsReadOnly = AllDataTermsConst<DataTerms>::value;
};

template <typename List> struct TupleOfResults;

template <typename... DataTs> struct TupleOfResults<TypeList<DataTs...>> {
  using Type = std::tuple<Entity, typename DataTermInfo<DataTs>::ResultType...>;
};

template <typename List> struct AllDataTermsAreArchetype;

template <typename... DataTs>
struct AllDataTermsAreArchetype<TypeList<DataTs...>>
    : std::bool_constant<((DataTermInfo<DataTs>::kStorage == StorageMode::Archetype &&
                           !DataTermInfo<DataTs>::kIsMutProxy) &&
                          ...)> {};

template <typename Target, typename... Ts> constexpr size_t IndexInList(TypeList<Ts...>) noexcept {
  size_t idx = 0;
  const bool found = ((std::is_same_v<Target, Ts> ? true : (++idx, false)) || ...);
  (void)found;
  return idx;
}

template <size_t kReqArchCount> struct MatchedArchetypeEntry {
  u32 archetype_id = 0u;
  std::array<u32, kReqArchCount ? kReqArchCount : 1u> cols{};
};

// Inline-first list of matched archetypes (0 heap allocations for <= 16
// archetypes).
template <size_t kReqArchCount> class SmallMatchedList {
public:
  using Entry = MatchedArchetypeEntry<kReqArchCount>;
  static constexpr u32 kInline = 16u;

  void Clear() noexcept {
    count_ = 0u;
    heap_.clear();
  }

  void Push(const Entry &e) {
    if (heap_.empty() && count_ < kInline) {
      inline_[count_++] = e;
    } else {
      if (heap_.empty()) {
        heap_.reserve(kInline * 2u);
        for (u32 i = 0u; i < count_; ++i)
          heap_.push_back(inline_[i]);
      }
      heap_.push_back(e);
      ++count_;
    }
  }

  [[nodiscard]] MOSAIC_INLINE u32 Size() const noexcept { return count_; }
  [[nodiscard]] MOSAIC_INLINE bool Empty() const noexcept { return count_ == 0u; }

  [[nodiscard]] MOSAIC_INLINE const Entry &operator[](u32 idx) const noexcept {
    return heap_.empty() ? inline_[idx] : heap_[idx];
  }

  [[nodiscard]] MOSAIC_INLINE std::span<const Entry> Span() const noexcept {
    return heap_.empty() ? std::span<const Entry>(inline_.data(), count_)
                         : std::span<const Entry>(heap_.data(), heap_.size());
  }

private:
  std::array<Entry, kInline> inline_{};
  std::vector<Entry> heap_;
  u32 count_ = 0u;
};

// Movable atomic counter tracking active Query iterations on a World.
struct QueryIterationCounter {
  std::atomic<u32> count{0u};

  QueryIterationCounter() noexcept = default;
  QueryIterationCounter(const QueryIterationCounter &) = delete;
  QueryIterationCounter &operator=(const QueryIterationCounter &) = delete;

  QueryIterationCounter(QueryIterationCounter &&other) noexcept
      : count(other.count.exchange(0u, std::memory_order_acq_rel)) {
    MOSAIC_ASSERT(count.load(std::memory_order_acquire) == 0u,
                  "Cannot move ecs::World while Query iterations are active");
  }

  QueryIterationCounter &operator=(QueryIterationCounter &&other) noexcept {
    if (this != &other) {
      MOSAIC_ASSERT(count.load(std::memory_order_acquire) == 0u,
                    "Cannot move-assign ecs::World while Query iterations are active");
      count.store(other.count.exchange(0u, std::memory_order_acq_rel), std::memory_order_release);
      MOSAIC_ASSERT(count.load(std::memory_order_acquire) == 0u,
                    "Cannot move from ecs::World while Query iterations are active");
    }
    return *this;
  }

  [[nodiscard]] MOSAIC_INLINE u32 Load() const noexcept {
    return count.load(std::memory_order_acquire);
  }
};

// RAII guard that increments the owning World's active query counter while
// a Query iteration (Each, ForEachTable, ForEachParallel, or active Iterator)
// is in progress. Copyable and movable so Query::Iterator preserves standard
// forward-iterator semantics.
class QueryGuard {
public:
  QueryGuard() noexcept = default;

  explicit QueryGuard(std::atomic<u32> *counter) noexcept : counter_(counter) {
    if (counter_)
      counter_->fetch_add(1u, std::memory_order_acq_rel);
  }

  QueryGuard(const QueryGuard &other) noexcept : counter_(other.counter_) {
    if (counter_)
      counter_->fetch_add(1u, std::memory_order_acq_rel);
  }

  QueryGuard &operator=(const QueryGuard &other) noexcept {
    if (this != &other) {
      Release();
      counter_ = other.counter_;
      if (counter_)
        counter_->fetch_add(1u, std::memory_order_acq_rel);
    }
    return *this;
  }

  QueryGuard(QueryGuard &&other) noexcept : counter_(std::exchange(other.counter_, nullptr)) {}

  QueryGuard &operator=(QueryGuard &&other) noexcept {
    if (this != &other) {
      Release();
      counter_ = std::exchange(other.counter_, nullptr);
    }
    return *this;
  }

  ~QueryGuard() noexcept { Release(); }

  void Release() noexcept {
    if (counter_) {
      counter_->fetch_sub(1u, std::memory_order_acq_rel);
      counter_ = nullptr;
    }
  }

private:
  std::atomic<u32> *counter_ = nullptr;
};

} // namespace detail

/// Iterates entities matching the terms: `T` (mutable), `const T`, `Mut<T>`, and the filters With,
/// Without, Added, Changed. A mutable `T` marks the rows it visits as changed, so use `const T` for
/// reads.
///
/// A query is a snapshot of one World: use it before the next structural change and do not let it
/// outlive the World. Iteration forbids structural changes.
template <typename... Terms> class Query {
public:
  using Spec = detail::QuerySpec<Terms...>;
  using DataTerms = typename Spec::DataTerms;
  using RequiredArch = typename Spec::RequiredArch;
  using RequiredSparse = typename Spec::RequiredSparse;
  using ExcludedArch = typename Spec::ExcludedArch;
  using ExcludedSparse = typename Spec::ExcludedSparse;
  using AddedArch = typename Spec::AddedArch;
  using AddedSparse = typename Spec::AddedSparse;
  using ChangedArch = typename Spec::ChangedArch;
  using ChangedSparse = typename Spec::ChangedSparse;
  using MatchedEntry = detail::MatchedArchetypeEntry<RequiredArch::kSize>;
  using ResultTuple = typename detail::TupleOfResults<DataTerms>::Type;

  using ArchetypeStoragePtr =
      std::conditional_t<Spec::kIsReadOnly, const detail::ArchetypeStorage *,
                         detail::ArchetypeStorage *>;
  using ComponentStoragePtr =
      std::conditional_t<Spec::kIsReadOnly, const ComponentStorage *, ComponentStorage *>;
  using ArchetypeRef =
      std::conditional_t<Spec::kIsReadOnly, const detail::Archetype &, detail::Archetype &>;
  using ArchetypePtr =
      std::conditional_t<Spec::kIsReadOnly, const detail::Archetype *, detail::Archetype *>;
  using BaseSparsePtr =
      std::conditional_t<Spec::kIsReadOnly, const BaseSparseSet *, BaseSparseSet *>;
  template <typename T>
  using SparseSetPtr = std::conditional_t<Spec::kIsReadOnly, const SparseSet<T> *, SparseSet<T> *>;

private:
  template <typename List> struct SparsePtrTuple;
  template <typename... Ts> struct SparsePtrTuple<detail::TypeList<Ts...>> {
    using Type = std::tuple<SparseSetPtr<Ts>...>;
  };

  // Per-archetype cached column/sparse cursor: bound once per archetype step
  // so inner-loop entity access is direct pointer indexing with zero map or
  // column lookups.
  template <typename Term> struct CachedTermCursor {
    using Info = detail::DataTermInfo<Term>;
    using Raw = typename Info::RawType;

    std::conditional_t<Info::kStorage == StorageMode::Archetype,
                       std::conditional_t<Info::kIsConst, const Raw *, Raw *>, SparseSetPtr<Raw>>
        ptr = nullptr;
    u32 *changed_ticks = nullptr;
    std::atomic<u32> *col_max_changed = nullptr;
    std::atomic<u32> *arch_max_changed = nullptr;

    void BindArchetype(const MatchedEntry &entry, ArchetypeRef arch,
                       const typename SparsePtrTuple<RequiredSparse>::Type &req_sparse) noexcept {
      if constexpr (Info::kStorage == StorageMode::Archetype) {
        constexpr size_t idx = detail::IndexInList<Raw>(RequiredArch{});
        auto &col = arch.columns[entry.cols[idx]];
        ptr = col.template Data<Raw>();
        if constexpr (!Info::kIsConst) {
          changed_ticks = col.ChangedTicksData();
          col_max_changed = col.MaxChangedTickPtr();
          arch_max_changed = arch.MaxChangedTickPtr();
        }
      } else {
        constexpr size_t idx = detail::IndexInList<Raw>(RequiredSparse{});
        ptr = std::get<idx>(req_sparse);
      }
    }

    [[nodiscard]] MOSAIC_INLINE typename Info::ResultType
    FetchArchetype(Entity e, u32 row, u32 current_tick, bool summary_premarked) const noexcept {
      if constexpr (Info::kStorage == StorageMode::Archetype) {
        if constexpr (Info::kIsConst) {
          return ptr[row];
        } else if constexpr (Info::kIsMutProxy) {
          return detail::MutProxy<Raw>(ptr[row], &changed_ticks[row], col_max_changed, current_tick,
                                       arch_max_changed);
        } else {
          changed_ticks[row] = current_tick;
          if (!summary_premarked) {
            detail::UpdateMaxChangedTick(*col_max_changed, current_tick);
            detail::UpdateMaxChangedTick(*arch_max_changed, current_tick);
          }
          return ptr[row];
        }
      } else {
        const u64 di = ptr->GetDenseIndex(e);
        if constexpr (Info::kIsConst) {
          return ptr->dense[di];
        } else if constexpr (Info::kIsMutProxy) {
          return detail::MutProxy<Raw>(ptr->dense[di], ptr->ChangedTickPtrAtDense(di),
                                       ptr->MaxChangedTickPtr(), current_tick);
        } else {
          ptr->TouchDense(di, current_tick);
          return ptr->dense[di];
        }
      }
    }
  };

  template <typename List> struct CursorTuple;
  template <typename... DataTs> struct CursorTuple<detail::TypeList<DataTs...>> {
    using Type = std::tuple<CachedTermCursor<DataTs>...>;
  };

  using QueryPtr = std::conditional_t<Spec::kIsReadOnly, const Query *, Query *>;

public:
  Query(ArchetypeStoragePtr archetypes, ComponentStoragePtr sparse, u32 current_tick,
        u32 since_tick = 0u, std::atomic<u32> *active_queries = nullptr)
      : archetypes_(archetypes), sparse_(sparse), active_queries_(active_queries),
        current_tick_(current_tick), since_tick_(since_tick) {
    BuildMatch();
  }

  /// Constructor used by CachedQuery to reuse pre-matched archetype entries.
  Query(ArchetypeStoragePtr archetypes, ComponentStoragePtr sparse, u32 current_tick,
        u32 since_tick, std::span<const MatchedEntry> prematched,
        std::atomic<u32> *active_queries = nullptr)
      : archetypes_(archetypes), sparse_(sparse), active_queries_(active_queries),
        current_tick_(current_tick), since_tick_(since_tick) {
    InitFromPrematched(prematched);
  }

  class Iterator {
  public:
    using iterator_concept = std::forward_iterator_tag;
    using iterator_category = std::input_iterator_tag;
    using difference_type = std::ptrdiff_t;
    using value_type = ResultTuple;
    using reference = ResultTuple;

    Iterator() noexcept = default;

    Iterator(QueryPtr query, u32 outer, u32 inner, bool acquire_guard = false)
        : query_(query), outer_(outer), inner_(inner),
          guard_(acquire_guard && query ? query->active_queries_ : nullptr) {
      Advance();
    }

    Iterator &operator++() {
      ++inner_;
      if constexpr (Spec::kArchetypeDriven && !Spec::kHasRowFilters) {
        if (inner_ < row_count_)
          return *this;
      }
      Advance();
      return *this;
    }

    Iterator operator++(int) {
      Iterator tmp = *this;
      ++(*this);
      return tmp;
    }

    [[nodiscard]] bool operator==(const Iterator &other) const noexcept {
      return outer_ == other.outer_ && inner_ == other.inner_;
    }

    [[nodiscard]] bool operator!=(const Iterator &other) const noexcept {
      return !(*this == other);
    }

    [[nodiscard]] ResultTuple operator*() const {
      if constexpr (Spec::kArchetypeDriven) {
        return DerefArchetype(std::make_index_sequence<DataTerms::kSize>{});
      } else {
        return query_->FetchSparseRow(inner_);
      }
    }

  private:
    template <size_t... Is>
    void BindCursors(const MatchedEntry &entry, ArchetypeRef arch,
                     std::index_sequence<Is...>) noexcept {
      (std::get<Is>(cursors_).BindArchetype(entry, arch, query_->req_sparse_sets_), ...);
    }

    template <size_t... Is>
    [[nodiscard]] MOSAIC_INLINE ResultTuple
    DerefArchetype(std::index_sequence<Is...>) const noexcept {
      const Entity e = entities_[inner_];
      return ResultTuple(
          e, std::get<Is>(cursors_).FetchArchetype(e, inner_, query_->current_tick_, false)...);
    }

    void BindCurrentArchetype() noexcept {
      const auto &entry = query_->matches_[outer_];
      ArchetypeRef arch = query_->archetypes_->ArchetypeAt(entry.archetype_id);
      current_arch_ = &arch;
      entities_ = arch.entities.data();
      row_count_ = arch.Count();
      bound_outer_ = outer_;
      BindCursors(entry, arch, std::make_index_sequence<DataTerms::kSize>{});
    }

    void Advance() {
      if constexpr (Spec::kArchetypeDriven) {
        while (outer_ < query_->matches_.Size()) {
          if (bound_outer_ != outer_)
            BindCurrentArchetype();
          if constexpr (!Spec::kHasRowFilters) {
            if (inner_ < row_count_)
              return;
          } else {
            const auto &entry = query_->matches_[outer_];
            while (inner_ < row_count_) {
              if (query_->PassesArchetypeRowFilters(entry, *current_arch_, inner_))
                return;
              ++inner_;
            }
          }
          ++outer_;
          inner_ = 0u;
        }
        guard_.Release();
      } else {
        if (!query_->base_sparse_) {
          guard_.Release();
          return;
        }
        const auto &ents = query_->base_sparse_->GetEntities();
        const u32 cnt = static_cast<u32>(ents.size());
        while (inner_ < cnt) {
          if (query_->PassesSparseRowFilters(ents[inner_]))
            return;
          ++inner_;
        }
        guard_.Release();
      }
    }

    QueryPtr query_ = nullptr;
    u32 outer_ = 0u;
    u32 inner_ = 0u;
    u32 bound_outer_ = U32_MAX;
    u32 row_count_ = 0u;
    const Entity *entities_ = nullptr;
    ArchetypePtr current_arch_ = nullptr;
    typename CursorTuple<DataTerms>::Type cursors_{};
    detail::QueryGuard guard_{};
  };

  [[nodiscard]] Iterator begin() { return Iterator(this, 0u, 0u, true); }
  [[nodiscard]] Iterator begin() const
    requires Spec::kIsReadOnly
  {
    return Iterator(this, 0u, 0u, true);
  }

  [[nodiscard]] Iterator end() {
    if constexpr (Spec::kArchetypeDriven) {
      return Iterator(this, matches_.Size(), 0u);
    } else {
      return Iterator(this, 0u,
                      base_sparse_ ? static_cast<u32>(base_sparse_->GetEntities().size()) : 0u);
    }
  }

  [[nodiscard]] Iterator end() const
    requires Spec::kIsReadOnly
  {
    if constexpr (Spec::kArchetypeDriven) {
      return Iterator(this, matches_.Size(), 0u);
    } else {
      return Iterator(this, 0u,
                      base_sparse_ ? static_cast<u32>(base_sparse_->GetEntities().size()) : 0u);
    }
  }

  [[nodiscard]] bool Empty() {
    if constexpr (Spec::kArchetypeDriven && !Spec::kHasRowFilters) {
      return total_entities_ == 0u;
    } else {
      return !(begin() != end());
    }
  }

  [[nodiscard]] bool Empty() const
    requires Spec::kIsReadOnly
  {
    if constexpr (Spec::kArchetypeDriven && !Spec::kHasRowFilters) {
      return total_entities_ == 0u;
    } else {
      return !(begin() != end());
    }
  }

  /// Exact number of matches; iterates when the query has row filters.
  [[nodiscard]] u64 Count() {
    if constexpr (Spec::kArchetypeDriven && !Spec::kHasRowFilters) {
      return total_entities_;
    } else {
      u64 n = 0u;
      for (auto it = begin(); it != end(); ++it)
        ++n;
      return n;
    }
  }

  [[nodiscard]] u64 Count() const
    requires Spec::kIsReadOnly
  {
    if constexpr (Spec::kArchetypeDriven && !Spec::kHasRowFilters) {
      return total_entities_;
    } else {
      u64 n = 0u;
      for (auto it = begin(); it != end(); ++it)
        ++n;
      return n;
    }
  }

  /// Upper bound on matches in O(1): exact without sparse or tick filters on archetype queries,
  /// otherwise the size of the set driving iteration.
  [[nodiscard]] u64 EntityCount() const noexcept {
    if constexpr (Spec::kArchetypeDriven) {
      return total_entities_;
    } else {
      return base_sparse_ ? static_cast<u64>(base_sparse_->GetEntities().size()) : 0u;
    }
  }

  /// Calls `fn(Entity, data...)` for every match on the calling thread.
  template <typename Fn> void Each(Fn &&fn) { EachImpl(this, fn); }

  template <typename Fn>
  void Each(Fn &&fn) const
    requires Spec::kIsReadOnly
  {
    EachImpl(this, fn);
  }

  /// Calls `fn(span<const Entity>, spans of data...)` once per matched archetype. Only for queries
  /// of archetype components without sparse or per-row tick filters; marks every row of the mutable
  /// spans changed.
  template <typename Fn> void ForEachTable(Fn &&fn) {
    static_assert(Spec::kArchetypeDriven && detail::AllDataTermsAreArchetype<DataTerms>::value &&
                      !Spec::kHasRowFilters,
                  "ForEachTable requires an all-Archetype query without "
                  "Mut<T>, sparse, or "
                  "per-row tick filters");
    const detail::QueryGuard guard(active_queries_);
    for (u32 m = 0u; m < matches_.Size(); ++m) {
      const auto &entry = matches_[m];
      ArchetypeRef arch = archetypes_->ArchetypeAt(entry.archetype_id);
      if (arch.Empty())
        continue;
      InvokeTableFn(fn, entry, arch, DataTerms{});
    }
  }

  template <typename Fn>
  void ForEachTable(Fn &&fn) const
    requires Spec::kIsReadOnly
  {
    static_assert(Spec::kArchetypeDriven && detail::AllDataTermsAreArchetype<DataTerms>::value &&
                      !Spec::kHasRowFilters,
                  "ForEachTable requires an all-Archetype query without "
                  "Mut<T>, sparse, or "
                  "per-row tick filters");
    const detail::QueryGuard guard(active_queries_);
    for (u32 m = 0u; m < matches_.Size(); ++m) {
      const auto &entry = matches_[m];
      ArchetypeRef arch = archetypes_->ArchetypeAt(entry.archetype_id);
      if (arch.Empty())
        continue;
      InvokeTableFn(fn, entry, arch, DataTerms{});
    }
  }

  /// Each() over chunks on the job system, returning when all are done. `fn` is called concurrently
  /// and must be thread-safe. Small queries (MOSAIC_QUERY_PARALLEL_MIN, default 4096) run inline.
  template <typename Fn> void ForEachParallel(Fn &&fn) { ForEachParallelImpl(this, fn); }

  template <typename Fn>
  void ForEachParallel(Fn &&fn) const
    requires Spec::kIsReadOnly
  {
    ForEachParallelImpl(this, fn);
  }

private:
  template <typename SelfPtr, typename Fn> static void EachImpl(SelfPtr self, Fn &fn) {
    const detail::QueryGuard guard(self->active_queries_);
    if constexpr (Spec::kArchetypeDriven) {
      if constexpr (!Spec::kIsReadOnly)
        self->MarkMutableColumnSummaries();
      for (u32 m = 0u; m < self->matches_.Size(); ++m) {
        const u32 rows = self->archetypes_->ArchetypeAt(self->matches_[m].archetype_id).Count();
        self->ForEachArchetypeChunk(fn, m, 0u, rows, nullptr);
      }
    } else {
      if (!self->base_sparse_)
        return;
      const u32 count = static_cast<u32>(self->base_sparse_->GetEntities().size());
      self->ForEachSparseChunk(fn, 0u, count, nullptr);
    }
  }

  template <typename SelfPtr, typename Fn> static void ForEachParallelImpl(SelfPtr self, Fn &fn) {
    const detail::QueryGuard guard(self->active_queries_);
    const u64 count = self->EntityCount();
    if (count == 0u)
      return;

    detail::QueryProfileSession session;
    const bool profile =
        detail::SystemProfilingEnabled() && detail::CurrentNodeParallelAccum() != nullptr;
    detail::QueryProfileSession *prof = profile ? &session : nullptr;

    if constexpr (Spec::kArchetypeDriven) {
      // Pre-mark column & archetype summary ticks on the calling thread for
      // mutable T terms before workers run on disjoint row ranges.
      if constexpr (!Spec::kIsReadOnly)
        self->MarkMutableColumnSummaries();

      if (count <= detail::ParallelQueryMinEntities()) {
        for (u32 m = 0u; m < self->matches_.Size(); ++m) {
          const u32 rows = self->archetypes_->ArchetypeAt(self->matches_[m].archetype_id).Count();
          self->ForEachArchetypeChunk(fn, m, 0u, rows, prof);
        }
        if (prof)
          *detail::CurrentNodeParallelAccum() += session.Sum();
        return;
      }

      struct ChunkTask {
        u32 match_idx = 0u;
        u32 begin = 0u;
        u32 end = 0u;
      };
      static constexpr size_t kInlineChunkTasks = 64u;
      const u32 chunk = detail::ParallelQueryChunkEntities();
      std::array<ChunkTask, kInlineChunkTasks> inline_tasks{};
      std::vector<ChunkTask> heap_tasks;
      size_t task_count = 0u;

      for (u32 m = 0u; m < self->matches_.Size(); ++m) {
        const u32 rows = self->archetypes_->ArchetypeAt(self->matches_[m].archetype_id).Count();
        for (u32 b = 0u; b < rows; b += chunk) {
          const ChunkTask task{m, b, std::min(b + chunk, rows)};
          if (heap_tasks.empty() && task_count < kInlineChunkTasks) {
            inline_tasks[task_count++] = task;
          } else {
            if (heap_tasks.empty()) {
              heap_tasks.reserve(
                  std::max<size_t>(kInlineChunkTasks * 2u,
                                   static_cast<size_t>(count / chunk) + self->matches_.Size()));
              for (size_t i = 0u; i < task_count; ++i)
                heap_tasks.push_back(inline_tasks[i]);
            }
            heap_tasks.push_back(task);
            ++task_count;
          }
        }
      }
      if (task_count == 0u)
        return;

      const ChunkTask *tasks_ptr = heap_tasks.empty() ? inline_tasks.data() : heap_tasks.data();

      Fn *fn_ptr = std::addressof(fn);
      jobsystem::Counter counter = {};
      for (size_t t = 0u; t + 1u < task_count; ++t) {
        const ChunkTask task = tasks_ptr[t];
        counter.Submit(
            [self, fn_ptr, task, prof, owner = CurrentModuleId()](const jobsystem::JobArgs &) {
              ModuleScope scope(owner);
              self->ForEachArchetypeChunk(*fn_ptr, task.match_idx, task.begin, task.end, prof);
            });
      }
      const ChunkTask &last = tasks_ptr[task_count - 1u];
      self->ForEachArchetypeChunk(fn, last.match_idx, last.begin, last.end, prof);
      counter.Wait();

      if (prof)
        *detail::CurrentNodeParallelAccum() += session.Sum();
    } else {
      if (count <= detail::ParallelQueryMinEntities()) {
        self->ForEachSparseChunk(fn, 0u, static_cast<u32>(count), prof);
        if (prof)
          *detail::CurrentNodeParallelAccum() += session.Sum();
        return;
      }

      const u32 chunk = detail::ParallelQueryChunkEntities();
      const u32 nchunks = static_cast<u32>((count + chunk - 1u) / chunk);
      Fn *fn_ptr = std::addressof(fn);
      jobsystem::Counter counter = {};
      for (u32 c = 0u; c + 1u < nchunks; ++c) {
        const u32 begin = c * chunk;
        const u32 end = static_cast<u32>(std::min<u64>(static_cast<u64>(c + 1u) * chunk, count));
        counter.Submit([self, fn_ptr, begin, end, prof,
                        owner = CurrentModuleId()](const jobsystem::JobArgs &) {
          ModuleScope scope(owner);
          self->ForEachSparseChunk(*fn_ptr, begin, end, prof);
        });
      }
      self->ForEachSparseChunk(fn, (nchunks - 1u) * chunk, static_cast<u32>(count), prof);
      counter.Wait();

      if (prof)
        *detail::CurrentNodeParallelAccum() += session.Sum();
    }
  }

  template <typename... Ts>
  void CacheSparseTuple(std::tuple<SparseSetPtr<Ts>...> &out, detail::TypeList<Ts...>) noexcept {
    if (!sparse_) {
      out = {};
      return;
    }
    out = std::tuple<SparseSetPtr<Ts>...>(sparse_->template TryGet<Ts>(ComponentIdFor<Ts>())...);
  }

  void CacheSparsePointers() noexcept {
    CacheSparseTuple(req_sparse_sets_, RequiredSparse{});
    CacheSparseTuple(excl_sparse_sets_, ExcludedSparse{});
    CacheSparseTuple(added_sparse_sets_, AddedSparse{});
    CacheSparseTuple(changed_sparse_sets_, ChangedSparse{});
  }

  template <size_t... Is>
  [[nodiscard]] bool SparseSetsAvailableImpl(std::index_sequence<Is...>) const noexcept {
    return ((std::get<Is>(req_sparse_sets_) != nullptr &&
             std::get<Is>(req_sparse_sets_)->size() > 0u) &&
            ...);
  }

  [[nodiscard]] bool SparseSetsAvailableAndPassSummary() const noexcept {
    if constexpr (RequiredSparse::kSize == 0u) {
      return true;
    } else {
      return SparseSetsAvailableImpl(std::make_index_sequence<RequiredSparse::kSize>{});
    }
  }

  template <size_t... Is>
  [[nodiscard]] bool SparseAddedSummaryPassesImpl(std::index_sequence<Is...>) const noexcept {
    return ((std::get<Is>(added_sparse_sets_) != nullptr &&
             IsTickNewer(std::get<Is>(added_sparse_sets_)->MaxAddedTick(), since_tick_)) &&
            ...);
  }

  template <size_t... Is>
  [[nodiscard]] bool SparseChangedSummaryPassesImpl(std::index_sequence<Is...>) const noexcept {
    return ((std::get<Is>(changed_sparse_sets_) != nullptr &&
             IsTickNewer(std::get<Is>(changed_sparse_sets_)->MaxChangedTick(), since_tick_)) &&
            ...);
  }

  template <typename... ReqTs> void MatchArchetypesImpl(detail::TypeList<ReqTs...>) {
    if (!archetypes_)
      return;
    if (!SparseSetsAvailableAndPassSummary())
      return;
    if constexpr (AddedSparse::kSize > 0u) {
      if (!SparseAddedSummaryPassesImpl(std::make_index_sequence<AddedSparse::kSize>{}))
        return;
    }
    if constexpr (ChangedSparse::kSize > 0u) {
      if (!SparseChangedSummaryPassesImpl(std::make_index_sequence<ChangedSparse::kSize>{}))
        return;
    }

    const std::array<ComponentId, sizeof...(ReqTs)> req_ids = {ComponentIdFor<ReqTs>()...};

    // Pick the required component appearing in the fewest archetypes.
    std::span<const detail::ArchetypeColumnRef> smallest{};
    bool have_smallest = false;
    for (const ComponentId cid : req_ids) {
      const auto refs = archetypes_->ArchetypesWithComponent(cid);
      if (refs.empty())
        return;
      if (!have_smallest || refs.size() < smallest.size()) {
        smallest = refs;
        have_smallest = true;
      }
    }

    for (const detail::ArchetypeColumnRef ref : smallest) {
      const detail::Archetype &arch = archetypes_->ArchetypeAt(ref.archetype_id);
      if (arch.retired || arch.Empty())
        continue;

      // Fast-skip entire unchanged archetype before inspecting columns.
      if constexpr (ChangedArch::kSize > 0u) {
        if (!IsTickNewer(arch.MaxChangedTick(), since_tick_))
          continue;
      }

      MatchedEntry entry{};
      entry.archetype_id = ref.archetype_id;

      bool all_present = true;
      for (size_t i = 0u; i < req_ids.size(); ++i) {
        const u32 col = arch.FindColumn(req_ids[i]);
        if (col == U32_MAX) {
          all_present = false;
          break;
        }
        entry.cols[i] = col;
      }
      if (!all_present)
        continue;

      if (!ArchetypePassesExclusions(arch, ExcludedArch{}))
        continue;
      if (!ArchetypePassesSummaryTicks(entry, arch))
        continue;

      matches_.Push(entry);
      total_entities_ += arch.Count();
    }
  }

  template <typename... ExTs>
  [[nodiscard]] bool ArchetypePassesExclusions(const detail::Archetype &arch,
                                               detail::TypeList<ExTs...>) const noexcept {
    return ((!arch.Has(ComponentIdFor<ExTs>())) && ...);
  }

  template <typename... AddTs>
  [[nodiscard]] bool ArchetypePassesAddedSummary(const MatchedEntry &entry,
                                                 const detail::Archetype &arch,
                                                 detail::TypeList<AddTs...>) const noexcept {
    return ((IsTickNewer(
                arch.columns[entry.cols[detail::IndexInList<AddTs>(RequiredArch{})]].MaxAddedTick(),
                since_tick_)) &&
            ...);
  }

  template <typename... ChgTs>
  [[nodiscard]] bool ArchetypePassesChangedSummary(const MatchedEntry &entry,
                                                   const detail::Archetype &arch,
                                                   detail::TypeList<ChgTs...>) const noexcept {
    return (
        (IsTickNewer(
            arch.columns[entry.cols[detail::IndexInList<ChgTs>(RequiredArch{})]].MaxChangedTick(),
            since_tick_)) &&
        ...);
  }

  [[nodiscard]] bool ArchetypePassesSummaryTicks(const MatchedEntry &entry,
                                                 const detail::Archetype &arch) const noexcept {
    if constexpr (AddedArch::kSize > 0u) {
      if (!ArchetypePassesAddedSummary(entry, arch, AddedArch{}))
        return false;
    }
    if constexpr (ChangedArch::kSize > 0u) {
      if (!IsTickNewer(arch.MaxChangedTick(), since_tick_))
        return false;
      if (!ArchetypePassesChangedSummary(entry, arch, ChangedArch{}))
        return false;
    }
    return true;
  }

  void InitFromPrematched(std::span<const MatchedEntry> prematched) {
    CacheSparsePointers();
    if (!archetypes_)
      return;
    if (!SparseSetsAvailableAndPassSummary())
      return;
    if constexpr (AddedSparse::kSize > 0u) {
      if (!SparseAddedSummaryPassesImpl(std::make_index_sequence<AddedSparse::kSize>{}))
        return;
    }
    if constexpr (ChangedSparse::kSize > 0u) {
      if (!SparseChangedSummaryPassesImpl(std::make_index_sequence<ChangedSparse::kSize>{}))
        return;
    }
    for (const MatchedEntry &entry : prematched) {
      const detail::Archetype &arch = archetypes_->ArchetypeAt(entry.archetype_id);
      if (arch.retired || arch.Empty())
        continue;
      if (!ArchetypePassesSummaryTicks(entry, arch))
        continue;
      matches_.Push(entry);
      total_entities_ += arch.Count();
    }
  }

  template <size_t... Is> void PickSmallestSparseImpl(std::index_sequence<Is...>) noexcept {
    ((base_sparse_ = !base_sparse_ || std::get<Is>(req_sparse_sets_)->size() < base_sparse_->size()
                         ? static_cast<BaseSparsePtr>(std::get<Is>(req_sparse_sets_))
                         : base_sparse_),
     ...);
  }

  void PickSmallestSparse() noexcept {
    if (!sparse_)
      return;
    if (!SparseSetsAvailableAndPassSummary())
      return;
    if constexpr (AddedSparse::kSize > 0u) {
      if (!SparseAddedSummaryPassesImpl(std::make_index_sequence<AddedSparse::kSize>{}))
        return;
    }
    if constexpr (ChangedSparse::kSize > 0u) {
      if (!SparseChangedSummaryPassesImpl(std::make_index_sequence<ChangedSparse::kSize>{}))
        return;
    }
    PickSmallestSparseImpl(std::make_index_sequence<RequiredSparse::kSize>{});
  }

  void BuildMatch() {
    CacheSparsePointers();
    if constexpr (Spec::kArchetypeDriven) {
      MatchArchetypesImpl(RequiredArch{});
    } else {
      PickSmallestSparse();
    }
  }

  template <size_t... Is>
  [[nodiscard]] MOSAIC_INLINE bool CheckSparseRequired(u32 entity_index,
                                                       std::index_sequence<Is...>) const noexcept {
    return ((std::get<Is>(req_sparse_sets_)->Has(entity_index)) && ...);
  }

  template <size_t... Is>
  [[nodiscard]] MOSAIC_INLINE bool CheckSparseExcluded(u32 entity_index,
                                                       std::index_sequence<Is...>) const noexcept {
    return (
        (!std::get<Is>(excl_sparse_sets_) || !std::get<Is>(excl_sparse_sets_)->Has(entity_index)) &&
        ...);
  }

  template <typename... Ts>
  [[nodiscard]] bool CheckArchExcluded(Entity e, detail::TypeList<Ts...>) const noexcept {
    if (!archetypes_)
      return true;
    return ((!archetypes_->Has(e, ComponentIdFor<Ts>())) && ...);
  }

  template <typename... Ts>
  [[nodiscard]] bool CheckArchAddedRow(const MatchedEntry &entry, const detail::Archetype &arch,
                                       u32 row, detail::TypeList<Ts...>) const noexcept {
    return ((IsTickNewer(
                arch.columns[entry.cols[detail::IndexInList<Ts>(RequiredArch{})]].AddedTick(row),
                since_tick_)) &&
            ...);
  }

  template <typename... Ts>
  [[nodiscard]] bool CheckArchChangedRow(const MatchedEntry &entry, const detail::Archetype &arch,
                                         u32 row, detail::TypeList<Ts...>) const noexcept {
    return ((IsTickNewer(
                arch.columns[entry.cols[detail::IndexInList<Ts>(RequiredArch{})]].ChangedTick(row),
                since_tick_)) &&
            ...);
  }

  template <size_t... Is>
  [[nodiscard]] MOSAIC_INLINE bool CheckSparseAddedRow(u32 entity_index,
                                                       std::index_sequence<Is...>) const noexcept {
    return ((IsTickNewer(std::get<Is>(added_sparse_sets_)->AddedTickForEntity(entity_index),
                         since_tick_)) &&
            ...);
  }

  template <size_t... Is>
  [[nodiscard]] MOSAIC_INLINE bool
  CheckSparseChangedRow(u32 entity_index, std::index_sequence<Is...>) const noexcept {
    return ((IsTickNewer(std::get<Is>(changed_sparse_sets_)->ChangedTickForEntity(entity_index),
                         since_tick_)) &&
            ...);
  }

  [[nodiscard]] bool PassesArchetypeRowFilters(const MatchedEntry &entry,
                                               const detail::Archetype &arch,
                                               u32 row) const noexcept {
    const Entity e = arch.entities[row];
    if constexpr (RequiredSparse::kSize > 0u) {
      if (!CheckSparseRequired(e.index, std::make_index_sequence<RequiredSparse::kSize>{}))
        return false;
    }
    if constexpr (ExcludedSparse::kSize > 0u) {
      if (!CheckSparseExcluded(e.index, std::make_index_sequence<ExcludedSparse::kSize>{}))
        return false;
    }
    if constexpr (AddedArch::kSize > 0u) {
      if (!CheckArchAddedRow(entry, arch, row, AddedArch{}))
        return false;
    }
    if constexpr (ChangedArch::kSize > 0u) {
      if (!CheckArchChangedRow(entry, arch, row, ChangedArch{}))
        return false;
    }
    if constexpr (AddedSparse::kSize > 0u) {
      if (!CheckSparseAddedRow(e.index, std::make_index_sequence<AddedSparse::kSize>{}))
        return false;
    }
    if constexpr (ChangedSparse::kSize > 0u) {
      if (!CheckSparseChangedRow(e.index, std::make_index_sequence<ChangedSparse::kSize>{}))
        return false;
    }
    return true;
  }

  [[nodiscard]] bool PassesSparseRowFilters(Entity e) const noexcept {
    if constexpr (RequiredSparse::kSize > 0u) {
      if (!CheckSparseRequired(e.index, std::make_index_sequence<RequiredSparse::kSize>{}))
        return false;
    }
    if constexpr (ExcludedSparse::kSize > 0u) {
      if (!CheckSparseExcluded(e.index, std::make_index_sequence<ExcludedSparse::kSize>{}))
        return false;
    }
    if constexpr (ExcludedArch::kSize > 0u) {
      if (!CheckArchExcluded(e, ExcludedArch{}))
        return false;
    }
    if constexpr (AddedSparse::kSize > 0u) {
      if (!CheckSparseAddedRow(e.index, std::make_index_sequence<AddedSparse::kSize>{}))
        return false;
    }
    if constexpr (ChangedSparse::kSize > 0u) {
      if (!CheckSparseChangedRow(e.index, std::make_index_sequence<ChangedSparse::kSize>{}))
        return false;
    }
    return true;
  }

  template <typename Term>
  [[nodiscard]] MOSAIC_INLINE typename detail::DataTermInfo<Term>::ResultType
  FetchTermForSparse(Entity e) const noexcept {
    using Info = detail::DataTermInfo<Term>;
    using Raw = typename Info::RawType;
    constexpr size_t idx = detail::IndexInList<Raw>(RequiredSparse{});
    auto *set = std::get<idx>(req_sparse_sets_);
    const u64 densei = set->GetDenseIndex(e);
    if constexpr (Info::kIsConst) {
      return set->dense[densei];
    } else if constexpr (Info::kIsMutProxy) {
      return detail::MutProxy<Raw>(set->dense[densei], set->ChangedTickPtrAtDense(densei),
                                   set->MaxChangedTickPtr(), current_tick_);
    } else {
      set->TouchDense(densei, current_tick_);
      return set->dense[densei];
    }
  }

  template <typename... DataTs>
  [[nodiscard]] MOSAIC_INLINE ResultTuple
  FetchSparseRowImpl(Entity e, detail::TypeList<DataTs...>) const noexcept {
    return ResultTuple(e, FetchTermForSparse<DataTs>(e)...);
  }

  [[nodiscard]] MOSAIC_INLINE ResultTuple FetchSparseRow(u32 row) const noexcept {
    const Entity e = base_sparse_->GetEntities()[row];
    return FetchSparseRowImpl(e, DataTerms{});
  }

  template <typename Term>
  [[nodiscard]] MOSAIC_INLINE typename detail::DataTermInfo<Term>::SpanType
  FetchColumnSpan(const MatchedEntry &entry, ArchetypeRef arch) const noexcept {
    using Info = detail::DataTermInfo<Term>;
    using Raw = typename Info::RawType;
    constexpr size_t idx = detail::IndexInList<Raw>(RequiredArch{});
    auto &col = arch.columns[entry.cols[idx]];
    if constexpr (!Info::kIsConst) {
      col.MarkAllChanged(current_tick_);
      arch.NotifyChanged(current_tick_);
    }
    return typename Info::SpanType(col.template Data<Raw>(), arch.Count());
  }

  template <typename Fn, typename... DataTs>
  void InvokeTableFn(Fn &fn, const MatchedEntry &entry, ArchetypeRef arch,
                     detail::TypeList<DataTs...>) const {
    fn(std::span<const Entity>(arch.entities.data(), arch.Count()),
       FetchColumnSpan<DataTs>(entry, arch)...);
  }

  template <typename Term>
  void MarkSummaryIfMutable(const MatchedEntry &entry, detail::Archetype &arch) noexcept {
    using Info = detail::DataTermInfo<Term>;
    using Raw = typename Info::RawType;
    if constexpr (Info::kStorage == StorageMode::Archetype && !Info::kIsConst &&
                  !Info::kIsMutProxy) {
      constexpr size_t idx = detail::IndexInList<Raw>(RequiredArch{});
      arch.columns[entry.cols[idx]].MarkSummaryChanged(current_tick_);
      arch.NotifyChanged(current_tick_);
    }
  }

  template <typename... DataTs>
  void MarkMutableColumnSummariesImpl(detail::TypeList<DataTs...>) noexcept {
    for (u32 m = 0u; m < matches_.Size(); ++m) {
      const auto &entry = matches_[m];
      auto &arch = archetypes_->ArchetypeAt(entry.archetype_id);
      (MarkSummaryIfMutable<DataTs>(entry, arch), ...);
    }
  }

  void MarkMutableColumnSummaries() noexcept { MarkMutableColumnSummariesImpl(DataTerms{}); }

  template <size_t... Is>
  void BindChunkCursors(typename CursorTuple<DataTerms>::Type &cursors, const MatchedEntry &entry,
                        ArchetypeRef arch, std::index_sequence<Is...>) const noexcept {
    (std::get<Is>(cursors).BindArchetype(entry, arch, req_sparse_sets_), ...);
  }

  template <typename Fn, size_t... Is>
  void InvokeArchetypeRowWithCursors(Fn &fn, const typename CursorTuple<DataTerms>::Type &cursors,
                                     Entity e, u32 row, std::index_sequence<Is...>) const {
    fn(e, std::get<Is>(cursors).FetchArchetype(e, row, current_tick_, true)...);
  }

  template <typename Fn>
  void ForEachArchetypeChunk(Fn &fn, u32 match_idx, u32 begin, u32 end,
                             detail::QueryProfileSession *prof) const {
    const auto t0 =
        prof ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const auto &entry = matches_[match_idx];
    ArchetypeRef arch = archetypes_->ArchetypeAt(entry.archetype_id);
    const Entity *entities = arch.entities.data();
    typename CursorTuple<DataTerms>::Type cursors{};
    BindChunkCursors(cursors, entry, arch, std::make_index_sequence<DataTerms::kSize>{});
    for (u32 row = begin; row < end; ++row) {
      if constexpr (Spec::kHasRowFilters) {
        if (!PassesArchetypeRowFilters(entry, arch, row))
          continue;
      }
      InvokeArchetypeRowWithCursors(fn, cursors, entities[row], row,
                                    std::make_index_sequence<DataTerms::kSize>{});
    }
    if (prof) {
      const f64 ms =
          std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
      const u32 wi = jobsystem::GetCurrentWorkerIndex();
      prof->Add(wi == U32_MAX ? 0u : wi, ms);
    }
  }

  template <typename Fn, typename... DataTs>
  void InvokeSparseRow(Fn &fn, Entity e, detail::TypeList<DataTs...>) const {
    fn(e, FetchTermForSparse<DataTs>(e)...);
  }

  template <typename Fn>
  void ForEachSparseChunk(Fn &fn, u32 begin, u32 end, detail::QueryProfileSession *prof) const {
    const auto t0 =
        prof ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const auto &ents = base_sparse_->GetEntities();
    for (u32 idx = begin; idx < end; ++idx) {
      const Entity e = ents[idx];
      if (!PassesSparseRowFilters(e))
        continue;
      InvokeSparseRow(fn, e, DataTerms{});
    }
    if (prof) {
      const f64 ms =
          std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
      const u32 wi = jobsystem::GetCurrentWorkerIndex();
      prof->Add(wi == U32_MAX ? 0u : wi, ms);
    }
  }

  ArchetypeStoragePtr archetypes_ = nullptr;
  ComponentStoragePtr sparse_ = nullptr;
  std::atomic<u32> *active_queries_ = nullptr;
  u32 current_tick_ = 1u;
  u32 since_tick_ = 0u;
  detail::SmallMatchedList<RequiredArch::kSize> matches_;
  u64 total_entities_ = 0u;
  BaseSparsePtr base_sparse_ = nullptr;
  typename SparsePtrTuple<RequiredSparse>::Type req_sparse_sets_{};
  typename SparsePtrTuple<ExcludedSparse>::Type excl_sparse_sets_{};
  typename SparsePtrTuple<AddedSparse>::Type added_sparse_sets_{};
  typename SparsePtrTuple<ChangedSparse>::Type changed_sparse_sets_{};
};

/// Keeps the matching archetypes between frames and rematches only after archetypes are created or
/// retired.
template <typename... Terms> class CachedQuery {
public:
  using QueryType = Query<Terms...>;
  using Spec = typename QueryType::Spec;
  using RequiredArch = typename QueryType::RequiredArch;
  using ExcludedArch = typename QueryType::ExcludedArch;
  using MatchedEntry = typename QueryType::MatchedEntry;
  using ArchetypeStoragePtr = typename QueryType::ArchetypeStoragePtr;
  using ComponentStoragePtr = typename QueryType::ComponentStoragePtr;

  CachedQuery(ArchetypeStoragePtr archetypes, ComponentStoragePtr sparse,
              std::atomic<u32> *active_queries = nullptr)
      : archetypes_(archetypes), sparse_(sparse), active_queries_(active_queries) {
    Refresh();
  }

  /// Rematches now; View() does this when needed.
  void Refresh() {
    if (!archetypes_)
      return;
    cached_version_ = archetypes_->GraphVersion();
    cached_.clear();
    if constexpr (Spec::kArchetypeDriven) {
      MatchAllArchetypes(RequiredArch{});
    }
  }

  /// A Query over the cached archetypes. Pass World::CurrentTick().
  [[nodiscard]] QueryType View(u32 current_tick, u32 since_tick = 0u) {
    if (archetypes_ && cached_version_ != archetypes_->GraphVersion())
      Refresh();
    if constexpr (Spec::kArchetypeDriven) {
      return QueryType(archetypes_, sparse_, current_tick, since_tick, cached_, active_queries_);
    } else {
      return QueryType(archetypes_, sparse_, current_tick, since_tick, active_queries_);
    }
  }

  [[nodiscard]] u64 CachedGraphVersion() const noexcept { return cached_version_; }
  [[nodiscard]] u32 CachedArchetypeCount() const noexcept {
    return static_cast<u32>(cached_.size());
  }

private:
  template <typename... ExTs>
  [[nodiscard]] static bool PassesExclusions(const detail::Archetype &arch,
                                             detail::TypeList<ExTs...>) noexcept {
    return ((!arch.Has(ComponentIdFor<ExTs>())) && ...);
  }

  template <typename... ReqTs> void MatchAllArchetypes(detail::TypeList<ReqTs...>) {
    const std::array<ComponentId, sizeof...(ReqTs)> req_ids = {ComponentIdFor<ReqTs>()...};

    std::span<const detail::ArchetypeColumnRef> smallest{};
    bool have_smallest = false;
    for (const ComponentId cid : req_ids) {
      const auto refs = archetypes_->ArchetypesWithComponent(cid);
      if (refs.empty())
        return;
      if (!have_smallest || refs.size() < smallest.size()) {
        smallest = refs;
        have_smallest = true;
      }
    }

    for (const detail::ArchetypeColumnRef ref : smallest) {
      const detail::Archetype &arch = archetypes_->ArchetypeAt(ref.archetype_id);
      if (arch.retired)
        continue;

      MatchedEntry entry{};
      entry.archetype_id = ref.archetype_id;
      bool ok = true;
      for (size_t i = 0u; i < req_ids.size(); ++i) {
        const u32 col = arch.FindColumn(req_ids[i]);
        if (col == U32_MAX) {
          ok = false;
          break;
        }
        entry.cols[i] = col;
      }
      if (!ok)
        continue;
      if (!PassesExclusions(arch, ExcludedArch{}))
        continue;
      cached_.push_back(entry);
    }
  }

  ArchetypeStoragePtr archetypes_ = nullptr;
  ComponentStoragePtr sparse_ = nullptr;
  std::atomic<u32> *active_queries_ = nullptr;
  u64 cached_version_ = 0u;
  std::vector<MatchedEntry> cached_;
};

} // namespace mosaic::ecs
