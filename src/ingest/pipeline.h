#pragma once

// Planning and running an import or a conversion (was
// crates/ingest/src/pipeline.rs and pipeline/workers.rs). Threads take the
// place of tokio tasks: at most two assets at once, one worker per lane, and
// only the calling thread writes the journal.

#include "ingest/jobs.h"
#include "ingest/model.h"

#include <condition_variable>
#include <memory>
#include <mutex>

namespace ghostrun::ingest::pipeline {

/// A counting semaphore that can be shared and held across threads.
class Semaphore {
public:
    explicit Semaphore(int permits)
        : m_permits(permits)
    {
    }
    class Permit {
    public:
        Permit() = default;
        explicit Permit(std::shared_ptr<Semaphore> owner)
            : m_owner(std::move(owner))
        {
        }
        ~Permit() { release(); }
        Permit(Permit &&other) noexcept = default;
        Permit &operator=(Permit &&other) noexcept
        {
            if (this != &other) {
                release();
                m_owner = std::move(other.m_owner);
            }
            return *this;
        }
        Permit(const Permit &) = delete;
        Permit &operator=(const Permit &) = delete;
        void release();

    private:
        std::shared_ptr<Semaphore> m_owner;
    };
    /// Waits for a permit from `semaphore`.
    static Permit acquire(const std::shared_ptr<Semaphore> &semaphore);

private:
    std::mutex m_mutex;
    std::condition_variable m_freed;
    int m_permits;
};

/// One worker each: archive copies, local copies, conversions.
struct Lanes {
    std::shared_ptr<Semaphore> archive = std::make_shared<Semaphore>(1);
    std::shared_ptr<Semaphore> local = std::make_shared<Semaphore>(1);
    std::shared_ptr<Semaphore> editing = std::make_shared<Semaphore>(1);

    /// Conversion batches can overlap independent FFmpeg jobs. Ingest keeps a single
    /// editing lane because local staging, conversion, and archive publication are
    /// coordinated around the same bounded two-asset pipeline.
    static Lanes forWorkflow(Workflow workflow);
};

/// A batch for the selected candidates, checked against the destinations.
Result<Batch> plan(const Settings &settings, const std::vector<Candidate> &candidates, const Cancel &cancel);
/// Runs the batch (or only item `only`), journaling every change.
Result<void> run(
    Jobs &jobs, Batch &batch, std::optional<std::size_t> only, const Cancel &cancel, const Events &events);
/// `run` with the given lanes (tests hold them to order the work).
Result<void> runWithLanes(Jobs &jobs, Batch &batch, std::optional<std::size_t> only, const Cancel &cancel,
    const Events &events, const Lanes &lanes);

struct Partial {
    bool archive = false;
    QString path;
    std::uint64_t size = 0;
};
/// Temporary files the batch's attempts left behind.
Result<std::vector<Partial>> stalePartials(const Batch &batch);
/// Removes them; the bytes freed.
Result<std::uint64_t> cleanup(const Jobs &jobs, const Batch &batch);
/// Explicitly request an editing copy for a previously archive-only item, using its verified archive.
Result<void> prepareArchivedEditing(
    Jobs &jobs, Batch &batch, std::size_t index, const Cancel &cancel, const Events &events);

} // namespace ghostrun::ingest::pipeline
