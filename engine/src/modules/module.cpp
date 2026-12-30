#include <mosaic/modules/module.hpp>

#include <mosaic/app/app.hpp>
#include <mosaic/base/detail/cycle_path.hpp>

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <queue>
#include <ranges>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "modules_log.hpp"

namespace mosaic {

namespace {

struct ReadyComparator {
  std::span<const ModuleDesc> catalog;

  bool operator()(std::size_t lhs, std::size_t rhs) const noexcept {
    if (catalog[lhs].load_order != catalog[rhs].load_order) {
      return catalog[lhs].load_order > catalog[rhs].load_order;
    }
    return catalog[lhs].id > catalog[rhs].id;
  }
};

/* Names a cycle among the modules Kahn's algorithm could not order, the same one on every run. */
std::string FindCyclePath(std::span<const ModuleDesc> catalog,
                          const std::vector<std::vector<std::size_t>> &active_deps,
                          const std::vector<u8> &active,
                          const std::vector<std::size_t> &in_degree) {
  const auto by_id = [&](std::size_t a, std::size_t b) { return catalog[a].id < catalog[b].id; };
  const auto stuck = [&](std::size_t i) { return active[i] && in_degree[i] > 0; };
  const auto sorted_stuck = [&](auto &&nodes) {
    std::vector<std::size_t> out;
    std::ranges::copy_if(nodes, std::back_inserter(out), stuck);
    std::ranges::sort(out, by_id);
    return out;
  };
  return mosaic::detail::DescribeCycle(
      "Module cycle detected: ", catalog.size(),
      sorted_stuck(std::views::iota(std::size_t{0}, catalog.size())),
      [&](std::size_t u) { return sorted_stuck(active_deps[u]); },
      [&](std::size_t u) -> const auto & { return catalog[u].id; });
}

} /* namespace */

std::vector<const ModuleDesc *> ActivationPlan::ShutdownOrder() const {
  return std::vector<const ModuleDesc *>(order.rbegin(), order.rend());
}

Result<ActivationPlan> ResolveModuleGraph(std::span<const ModuleDesc> catalog,
                                          std::span<const std::string_view> roots,
                                          SemVer host_api) {
  /* 1. Validate catalog IDs: reject empty or duplicate IDs. */
  std::unordered_map<std::string_view, std::size_t> id_to_index;
  id_to_index.reserve(catalog.size());

  for (std::size_t i = 0; i < catalog.size(); ++i) {
    const std::string_view id = catalog[i].id;
    if (id.empty()) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "Module catalog contains an entry with an empty id"});
    }
    auto [it, inserted] = id_to_index.emplace(id, i);
    if (!inserted) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "Duplicate module id in catalog: '" + std::string(id) + "'"});
    }
  }

  /* 2. Validate roots exist and seed the active set. */
  std::vector<u8> active(catalog.size(), 0);
  std::queue<std::size_t> worklist;
  std::size_t active_count = 0;

  for (std::string_view root : roots) {
    if (root.empty()) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "Root module id must not be empty"});
    }
    const auto it = id_to_index.find(root);
    if (it == id_to_index.end()) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "Missing root module: '" + std::string(root) + "'"});
    }
    if (!active[it->second]) {
      active[it->second] = 1;
      ++active_count;
      worklist.push(it->second);
    }
  }

  if (active_count == 0) {
    return ActivationPlan{};
  }

  /* 3. Compute transitive closure of required dependencies. */
  while (!worklist.empty()) {
    const std::size_t u = worklist.front();
    worklist.pop();

    for (const ModuleDep &dep : catalog[u].deps) {
      if (dep.id.empty()) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  "Module '" + catalog[u].id + "' declares a dependency with an empty id"});
      }
      if (dep.optional) {
        continue;
      }
      const auto it = id_to_index.find(dep.id);
      if (it == id_to_index.end()) {
        return std::unexpected(
            Error{ErrorCategory::InvalidArgument,
                  "Module '" + catalog[u].id + "' requires missing dependency '" + dep.id + "'"});
      }
      const std::size_t v = it->second;
      if (!active[v]) {
        active[v] = 1;
        ++active_count;
        worklist.push(v);
      }
    }
  }

  /* 4. Validate host_api range and toolchain ABI hash for every active module.
   */
  for (std::size_t u = 0; u < catalog.size(); ++u) {
    if (!active[u])
      continue;
    if (VoidResult abi = VerifyToolchainAbi(catalog[u].abi_hash); !abi) {
      return std::unexpected(
          Error{abi.error().category, "Module '" + catalog[u].id + "': " + abi.error().message});
    }
    if (!catalog[u].host_api.Contains(host_api)) {
      return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                   "Module '" + catalog[u].id + "' requires host API in range " +
                                       ToString(catalog[u].host_api) + ", but host API is " +
                                       ToString(host_api)});
    }
  }

  /* 5. Validate version ranges for all required deps and any optional deps
   * present in the active */
  /* set, while building deduplicated dependency edges for topological sorting.
   */
  std::vector<std::vector<std::size_t>> dependents(catalog.size());
  std::vector<std::vector<std::size_t>> active_deps(catalog.size());
  std::vector<std::size_t> in_degree(catalog.size(), 0);

  for (std::size_t u = 0; u < catalog.size(); ++u) {
    if (!active[u])
      continue;

    for (const ModuleDep &dep : catalog[u].deps) {
      const auto it = id_to_index.find(dep.id);
      if (it == id_to_index.end()) {
        /* Required deps were already checked in step 3; absent optional deps
         * are skipped. */
        continue;
      }
      const std::size_t v = it->second;
      if (!active[v]) {
        /* Absent optional dep (in catalog, but not active). */
        continue;
      }

      if (!dep.version.Contains(catalog[v].version)) {
        const std::string kind = dep.optional ? "optional dependency" : "dependency";
        return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                     "Module '" + catalog[u].id + "' " + kind + " '" + dep.id +
                                         "' requires version in range " + ToString(dep.version) +
                                         ", but found " + ToString(catalog[v].version)});
      }

      /* Edge v -> u means v must activate before u. Deduplicate parallel edges.
       */
      auto &u_deps = active_deps[u];
      if (std::find(u_deps.begin(), u_deps.end(), v) == u_deps.end()) {
        u_deps.push_back(v);
        dependents[v].push_back(u);
        ++in_degree[u];
      }
    }
  }

  /* 6. Validate zero conflicts (symmetric: if A lists B and both A and B are
   * active, fail). */
  for (std::size_t u = 0; u < catalog.size(); ++u) {
    if (!active[u])
      continue;
    for (const std::string &conflict_id : catalog[u].conflicts) {
      const auto it = id_to_index.find(conflict_id);
      if (it != id_to_index.end() && active[it->second]) {
        return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                     "Module conflict detected: '" + catalog[u].id +
                                         "' conflicts with '" + catalog[it->second].id + "'"});
      }
    }
  }

  /* 7. Kahn topological sort with deterministic min-heap tie-breaking by
   * (load_order, id). */
  std::priority_queue<std::size_t, std::vector<std::size_t>, ReadyComparator> ready{
      ReadyComparator{catalog}};

  for (std::size_t u = 0; u < catalog.size(); ++u) {
    if (active[u] && in_degree[u] == 0) {
      ready.push(u);
    }
  }

  ActivationPlan plan;
  plan.order.reserve(active_count);

  while (!ready.empty()) {
    const std::size_t u = ready.top();
    ready.pop();
    plan.order.push_back(&catalog[u]);

    for (std::size_t dependent : dependents[u]) {
      --in_degree[dependent];
      if (in_degree[dependent] == 0) {
        ready.push(dependent);
      }
    }
  }

  /* 8. Detect cycles and report the exact named cycle path. */
  if (plan.order.size() < active_count) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 FindCyclePath(catalog, active_deps, active, in_degree)});
  }

  return plan;
}

VoidResult ModuleManager::Activate(App &app, const ActivationPlan &plan) {
  if (!active_.empty()) {
    return std::unexpected(Error{ErrorCategory::InvalidArgument,
                                 "ModuleManager already has active modules; "
                                 "call DeactivateAll before Activate"});
  }

  for (const ModuleDesc *mod : plan.order) {
    if (mod == nullptr) {
      return std::unexpected(
          Error{ErrorCategory::InvalidArgument, "ActivationPlan contains a null ModuleDesc entry"});
    }
  }

  owned_.reserve(plan.order.size());
  active_.reserve(plan.order.size());
  ids_.reserve(plan.order.size());

  for (std::size_t i = 0; i < plan.order.size(); ++i) {
    const ModuleDesc *mod = plan.order[i];
    const ModuleId id = app.AllocateModuleId();
    if (mod->activate != nullptr) {
      const ModuleScope scope(id);
      VoidResult res = mod->activate(app);
      if (!res) {
        Error primary = std::move(res.error());

        /* Immediately roll back already-activated modules [i-1 .. 0] in strict
         * reverse order. */
        for (std::size_t j = active_.size(); j > 0; --j) {
          const ModuleDesc *rollback_mod = active_[j - 1];
          if (rollback_mod->deactivate != nullptr) {
            const ModuleScope rollback_scope(ids_[j - 1]);
            VoidResult rb = rollback_mod->deactivate(app);
            if (!rb) {
              primary.message +=
                  " [rollback error in '" + rollback_mod->id + "': " + rb.error().message + "]";
            }
          }
        }
        active_.clear();
        owned_.clear();
        ids_.clear();
        return std::unexpected(std::move(primary));
      }
    }
    owned_.push_back(std::make_unique<ModuleDesc>(*mod));
    active_.push_back(owned_.back().get());
    ids_.push_back(id);
    MOSAIC_LOG_INFO(logcat::LogModules, "Activated module '{}' v{}", mod->id,
                    ToString(mod->version));
  }

  return {};
}

VoidResult ModuleManager::ActivateModules(App &app, std::span<const ModuleDesc> modules,
                                          SemVer host_api) {
  std::vector<std::string_view> roots;
  roots.reserve(modules.size());
  for (const ModuleDesc &mod : modules) {
    roots.push_back(mod.id);
  }
  auto plan = ResolveModuleGraph(modules, roots, host_api);
  if (!plan) {
    return std::unexpected(std::move(plan.error()));
  }
  return Activate(app, *plan);
}

VoidResult ModuleManager::DeactivateAll(App &app) {
  std::vector<std::unique_ptr<ModuleDesc>> to_release = std::move(owned_);
  std::vector<const ModuleDesc *> to_deactivate = std::move(active_);
  const std::vector<ModuleId> ids = std::move(ids_);
  owned_.clear();
  active_.clear();
  ids_.clear();

  VoidResult first_error{};
  for (std::size_t i = to_deactivate.size(); i > 0; --i) {
    const ModuleDesc *mod = to_deactivate[i - 1];
    if (mod != nullptr && mod->deactivate != nullptr) {
      const ModuleScope scope(ids[i - 1]);
      VoidResult res = mod->deactivate(app);
      if (!res && first_error.has_value()) {
        first_error = std::move(res);
      } else if (!res) {
        /* Only the first error is returned; later ones would be lost. */
        MOSAIC_LOG_WARN(logcat::LogModules, "Deactivating module '{}' failed: {}", mod->id,
                        res.error().message);
      }
    }
  }
  if (!to_deactivate.empty()) {
    MOSAIC_LOG_INFO(logcat::LogModules, "Deactivated {} modules", to_deactivate.size());
  }

  return first_error;
}

std::span<const ModuleDesc *const> ModuleManager::ActiveModules() const noexcept {
  return std::span<const ModuleDesc *const>(active_.data(), active_.size());
}

} /* namespace mosaic */
