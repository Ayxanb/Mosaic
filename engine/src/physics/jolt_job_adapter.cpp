#include "jolt_job_adapter.hpp"

/* clang-format off */
#include <Jolt/Jolt.h>
#include <Jolt/Core/FixedSizeFreeList.h>
#include <Jolt/Core/JobSystemWithBarrier.h>
/* clang-format on */

#include <algorithm>

#include <mosaic/core/jobsystem.hpp>

namespace mosaic::physics::detail {

JoltJobSystemAdapter::JoltJobSystemAdapter(u32 max_jobs, u32 max_barriers,
                                           i32 max_concurrency_override)
    : JPH::JobSystemWithBarrier(max_barriers),
      m_max_concurrency_override(max_concurrency_override) {
  m_jobs.Init(max_jobs, max_jobs);
}

JoltJobSystemAdapter::~JoltJobSystemAdapter() { m_active_jobs.Wait(); }

int JoltJobSystemAdapter::GetMaxConcurrency() const {
  const i32 workers = static_cast<i32>(jobsystem::GetWorkerCount());
  const i32 avail = std::max(1, workers);
  if (m_max_concurrency_override > 0)
    return std::min(avail, m_max_concurrency_override);
  return avail;
}

JPH::JobHandle JoltJobSystemAdapter::CreateJob(const char *inName, JPH::ColorArg inColor,
                                               const JobFunction &inJobFunction,
                                               JPH::uint32 inNumDependencies) {
  const auto index =
      m_jobs.ConstructObject(inName, inColor, this, inJobFunction, inNumDependencies);
  Job *job;
  if (index == AvailableJobs::cInvalidObjectIndex) {
    /* Waiting for a dependent job to finish here can deadlock construction. */
    job = new Job(inName, inColor, this, inJobFunction, inNumDependencies);
    {
      std::lock_guard lock(overflow_mutex_);
      overflow_.insert(job);
      overflow_count_.fetch_add(1u, std::memory_order_release);
    }
  } else {
    job = &m_jobs.Get(index);
  }
  /* Hold a JobHandle before QueueJob so the job stays alive if it runs
   * immediately. */
  JobHandle handle(job);
  if (inNumDependencies == 0)
    QueueJob(job);
  return handle;
}

void JoltJobSystemAdapter::QueueJob(Job *inJob) {
  inJob->AddRef();
  if (jobsystem::GetWorkerCount() == 0) {
    inJob->Execute();
    inJob->Release();
    return;
  }

  m_active_jobs.Submit(
      [inJob](const jobsystem::JobArgs &) {
        inJob->Execute();
        inJob->Release();
      },
      jobsystem::Priority::High);
}

void JoltJobSystemAdapter::QueueJobs(Job **inJobs, JPH::uint inNumJobs) {
  for (JPH::uint i = 0; i < inNumJobs; ++i)
    QueueJob(inJobs[i]);
}

void JoltJobSystemAdapter::FreeJob(Job *inJob) {
  bool heap = false;
  if (overflow_count_.load(std::memory_order_acquire) != 0u) {
    std::lock_guard lock(overflow_mutex_);
    if (overflow_.erase(inJob) != 0u) {
      overflow_count_.fetch_sub(1u, std::memory_order_release);
      heap = true;
    }
  }
  if (heap)
    delete inJob;
  else
    m_jobs.DestructObject(inJob);
}

} /* namespace mosaic::physics::detail */
