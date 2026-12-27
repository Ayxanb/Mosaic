#pragma once

/* Bridges Jolt Physics' JPH::JobSystemWithBarrier directly onto the central
   engine Chase-Lev job pool so physics never spawns a redundant thread pool. */

/* clang-format off */
#include <Jolt/Jolt.h>
#include <Jolt/Core/FixedSizeFreeList.h>
#include <Jolt/Core/JobSystemWithBarrier.h>
/* clang-format on */

#include <atomic>
#include <mutex>
#include <unordered_set>
#include <mosaic/base/defines.hpp>
#include <mosaic/core/jobsystem.hpp>

namespace mosaic::physics::detail {

class JoltJobSystemAdapter final : public JPH::JobSystemWithBarrier {
public:
  JoltJobSystemAdapter(u32 max_jobs, u32 max_barriers, i32 max_concurrency_override = 0);
  ~JoltJobSystemAdapter() override;

  int GetMaxConcurrency() const override;
  JobHandle CreateJob(const char *inName, JPH::ColorArg inColor, const JobFunction &inJobFunction,
                      JPH::uint32 inNumDependencies = 0) override;

protected:
  void QueueJob(Job *inJob) override;
  void QueueJobs(Job **inJobs, JPH::uint inNumJobs) override;
  void FreeJob(Job *inJob) override;

private:
  using AvailableJobs = JPH::FixedSizeFreeList<Job>;
  AvailableJobs m_jobs;
  std::mutex overflow_mutex_;
  std::unordered_set<Job *> overflow_;
  std::atomic<u32> overflow_count_{0u};
  jobsystem::Counter m_active_jobs;
  i32 m_max_concurrency_override = 0;
};

} /* namespace mosaic::physics::detail */
