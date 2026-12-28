/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/loading/detail.hpp"

namespace chart {

namespace chart_loading {

#ifdef CHART_API_BACKGROUND_PUBLICATION

namespace {

// A group starts with this many finished cells or at this age, and takes every
// cell that has finished by then. More cells collect while the card is slow.
// Waiting for more saves few further flushes, and keeps them unpublished.
constexpr std::size_t groupCells = 4;
constexpr std::chrono::seconds groupAge{2};

} // namespace

BackgroundPublication::BackgroundPublication(const ChartCompiler& compiler, std::size_t cells)
    : compiler_(compiler), directory_(compiler.cacheDirectory()), cells_(cells) {
    results_.reserve(cells);
    compiler_.featureStore()->relaxCommitSync(true);
    try {
        thread_ = std::thread([this] { run(); });
    } catch (...) {
        compiler_.featureStore()->relaxCommitSync(false);
        throw;
    }
}

BackgroundPublication::~BackgroundPublication() {
    {
        const std::lock_guard lock(mutex_);
        closing_ = true;
    }
    changed_.notify_all();
    thread_.join();
}

InitialCell* BackgroundPublication::stage(std::size_t index, const std::string& identity) {
    if (compiler_.inventory().active("installed", identity, /*includeCoverage=*/false)) return nullptr;
    auto& cell = cells_[index] = std::make_unique<InitialCell>();
    cell->stagingRoot = directory_.path();
    return cell.get();
}

BackgroundPublication::Unstaged BackgroundPublication::discard(std::size_t index, const std::string& identity,
                                                               const std::exception& failure) {
    const auto* error = dynamic_cast<const std::system_error*>(&failure);
    const bool busy = !cells_[index]->lock && error && error->code().value() == EWOULDBLOCK;
    cells_[index].reset();
    if (busy) return Unstaged::busy;
    return compiler_.inventory().active("installed", identity, /*includeCoverage=*/false) ? Unstaged::installed
                                                                                          : Unstaged::failed;
}

void BackgroundPublication::add(std::size_t index) {
    {
        const std::lock_guard lock(mutex_);
        ready_.push_back(index);
        if (ready_.size() == 1) oldest_ = std::chrono::steady_clock::now();
    }
    changed_.notify_all();
}

void BackgroundPublication::run() {
    std::unique_lock lock(mutex_);
    for (;;) {
        changed_.wait(lock, [&] { return closing_ || !ready_.empty(); });
        if (ready_.empty()) break;
        changed_.wait_until(lock, oldest_ + groupAge, [&] { return closing_ || ready_.size() >= groupCells; });
        std::vector<std::size_t> group;
        group.swap(ready_);
        lock.unlock();
        publish(group);
        lock.lock();
        if (ready_.empty() && !closing_) {
            lock.unlock();
            checkpoint();
            lock.lock();
        }
    }
    published_ = true;
    changed_.notify_all();
    lock.unlock();
    checkpoint();
    // Rows of cells that were never published stay for their next attempt.
    try {
        compiler_.featureStore()->relaxCommitSync(false);
    } catch (const std::exception& error) {
        std::osyncstream(std::clog) << "Chart feature index: " << error.what() << '\n';
    }
    lock.lock();
    done_ = true;
}

void BackgroundPublication::checkpoint() const {
    try {
        compiler_.featureStore()->checkpoint();
    } catch (const std::exception& error) {
        std::osyncstream(std::clog) << "Chart feature index: " << error.what() << '\n';
    }
}

// Everything an inventory head refers to must be durable before the head.
void BackgroundPublication::flush(std::span<const std::size_t> group) {
    std::vector<fs::path> artifacts;
    for (const auto index : group) {
        const auto& cell = *cells_[index];
        // Artifacts of an existing bundle were synced one by one.
        if (cell.stagingRoot.empty()) continue;
        const auto bundle = cell.stagingRoot / cell.generation->bundle().filename();
        for (fs::recursive_directory_iterator entry(bundle), end; entry != end; ++entry) {
            // A later portrayal rebuilds unusable area triangulations.
            if (entry->is_directory() && entry->path().filename() == areaGeometryDirectory) {
                entry.disable_recursion_pending();
            } else if (entry->is_regular_file()) {
                artifacts.push_back(entry->path());
            }
        }
    }
    syncGenerationArtifacts(artifacts, directory_.path());
    compiler_.featureStore()->syncCommits();
    for (const auto index : group) {
        auto& cell = *cells_[index];
        if (cell.stagingRoot.empty()) continue;
        const auto& target = cell.generation->bundle();
        fs::rename(cell.stagingRoot / target.filename(), target);
        cell.stagingRoot.clear();
    }
    syncGenerationDirectory(compiler_.cacheDirectory() / generationDirectory, compiler_.cacheDirectory());
}

bool BackgroundPublication::activate(std::span<const std::size_t> group) const {
    prep::Timer timer(prep::activate);
    std::vector<InventoryStore::Activation> activations;
    activations.reserve(group.size());
    for (const auto index : group) {
        const auto& cell = *cells_[index];
        activations.push_back({cell.revision, 0, cell.coverage, cell.observations});
    }
    return compiler_.inventory().activateGroup(activations);
}

// Reports every failure as a cell's result, so it never throws.
void BackgroundPublication::publish(std::span<const std::size_t> group) {
    std::exception_ptr failure;
    bool active = false;
    try {
        flush(group);
        active = activate(group);
    } catch (const std::exception&) {
        failure = std::current_exception();
    }
    for (const auto& index : group) {
        auto error = failure;
        if (!active && (!failure || group.size() > 1)) {
            // One superseded cell must not discard the others.
            try {
                flush({&index, 1});
                if (!activate({&index, 1})) throw std::runtime_error("A newer chart generation superseded this cell");
                error = nullptr;
            } catch (const std::exception&) {
                error = std::current_exception();
            }
        }
        if (error) recordFailure(*cells_[index], error);
        cells_[index].reset();
        const std::lock_guard lock(mutex_);
        results_.emplace_back(index, error);
    }
}

void BackgroundPublication::recordFailure(const InitialCell& cell, const std::exception_ptr& error) const {
    const InventoryGenerationKey key{"installed", cell.revision.identity, cell.revision.cell.fingerprint};
    for (const auto& state : cell.observations) observeLifecycle(compiler_.inventory(), key, state);
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& reason) {
        observeLifecycle(compiler_.inventory(), key, {ActivationState::failed, {}, reason.what()});
    }
}

void BackgroundPublication::deliver(const Finished& finished) {
    for (;;) {
        std::unique_lock lock(mutex_);
        if (results_.empty()) return;
        const auto [index, error] = std::move(results_.back());
        results_.pop_back();
        lock.unlock();
        finished(index, error);
    }
}

void BackgroundPublication::finish(const Finished& finished, std::stop_token stop) {
    {
        std::unique_lock lock(mutex_);
        closing_ = true;
        changed_.notify_all();
        changed_.wait(lock, stop, [&] { return published_; });
    }
    deliver(finished);
}

bool BackgroundPublication::done() {
    const std::lock_guard lock(mutex_);
    return done_;
}

void OvertakenPublications::keep(std::unique_ptr<BackgroundPublication> publication) {
    std::erase_if(publications_, [](const auto& old) { return old->done(); });
    if (publication && !publication->done()) publications_.push_back(std::move(publication));
}

#endif

} // namespace chart_loading

} // namespace chart
