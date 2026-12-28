/**
 * @file document.hpp
 * @brief Corpus IR document model — IngestedWork, ComposerProfile, CorpusDatabase
 *
 *
 * The document model holds the complete corpus state: ingested works,
 * per-composer profiles with aggregated style analyses, and the indices
 * needed for composition-time queries.
 *
 * Hierarchy:
 *   CorpusDatabase
 *     └── ComposerProfile[]
 *           ├── IngestedWork[]
 *           │     ├── WorkMetadata
 *           │     ├── IngestionConfidence
 *           │     └── WorkAnalysis
 *           ├── StyleProfile (aggregated)
 *           └── PeriodProfile[]
 *                 ├── IngestedWork refs
 *                 └── StyleProfile (aggregated)
 *
 * Invariants:
 * - Every IngestedWork belongs to at most one ComposerProfile; composer id 0
 *   denotes an intentionally unassigned work
 * - Period assignments are non-overlapping
 * - Composer and period StyleProfiles are derived from their underlying
 *   WorkAnalysis records by corpus lifecycle workflows
 */

#pragma once

#include <memory>
#include <mutex>
#include <sunny/core/corpus/types.hpp>
#include <sunny/core/score/document.hpp>

namespace sunny::core {

// =============================================================================
// §1.5 IngestedWork
// =============================================================================

struct IngestedWork {
    IngestedWorkId id{};
    WorkMetadata metadata;
    IngestionConfidence ingestion_confidence;
    WorkAnalysis analysis;
    bool analysis_complete = false;
    std::optional<Score> score;
};

// =============================================================================
// Stored work
// =============================================================================

/** The text a work value is stored as, and the SHA-256 of that text. */
struct WorkRecord {
    std::string text;
    std::string sha256;
};

/**
 * One ingested work of a corpus, held as an immutable shared value.
 *
 * Reading is by const access only. revise() copies the work, changes the copy
 * and holds it as a new value, so a record kept beside a value cannot outlive a
 * change to it. Copies of a StoredWork share one value; revising one leaves the
 * others unchanged.
 */
class StoredWork {
  public:
    StoredWork() : StoredWork(IngestedWork{}) {}
    StoredWork(IngestedWork work) : value_(std::make_shared<const Value>(std::move(work))) {}
    // Moves copy, so that no StoredWork is ever without a value.
    StoredWork(const StoredWork&) = default;
    StoredWork& operator=(const StoredWork&) = default;

    /** A value read from the record that stores it. The caller has decoded
     * `work` from `record.text`. */
    [[nodiscard]] static StoredWork decoded(IngestedWork work, WorkRecord record) {
        StoredWork stored{std::move(work)};
        stored.value_->record = std::make_shared<const WorkRecord>(std::move(record));
        return stored;
    }

    [[nodiscard]] const IngestedWork& operator*() const noexcept { return value_->work; }
    [[nodiscard]] const IngestedWork* operator->() const noexcept { return &value_->work; }
    operator const IngestedWork&() const noexcept { return value_->work; }

    template <class Change> void revise(Change&& change) {
        IngestedWork next = value_->work;
        std::forward<Change>(change)(next);
        value_ = std::make_shared<const Value>(std::move(next));
    }

    /** The record of this value, made by `encode` the first time it is asked for.
     * One encoding is kept per value: the workspace record. */
    template <class Encode>
    [[nodiscard]] std::shared_ptr<const WorkRecord> record(Encode&& encode) const {
        if (auto kept = kept_record()) return kept;
        auto made = std::make_shared<const WorkRecord>(std::forward<Encode>(encode)(value_->work));
        const std::lock_guard lock(value_->mutex);
        if (!value_->record) value_->record = std::move(made);
        return value_->record;
    }

    [[nodiscard]] std::shared_ptr<const WorkRecord> kept_record() const {
        const std::lock_guard lock(value_->mutex);
        return value_->record;
    }

  private:
    struct Value {
        explicit Value(IngestedWork initial) : work(std::move(initial)) {}
        const IngestedWork work;
        mutable std::mutex mutex;
        mutable std::shared_ptr<const WorkRecord> record;
    };
    std::shared_ptr<const Value> value_;
};

// =============================================================================
// §3.3 PeriodProfile
// =============================================================================

struct PeriodProfile {
    std::string label;
    std::uint16_t year_start = 0;
    std::uint16_t year_end = 0;
    std::vector<IngestedWorkId> works;
    StyleProfile profile;
};

// =============================================================================
// §3.2 ComposerProfile
// =============================================================================

struct ComposerProfile {
    ComposerProfileId id{};
    std::string name;
    std::optional<std::uint16_t> birth_year;
    std::optional<std::uint16_t> death_year;
    std::optional<std::pair<std::uint16_t, std::uint16_t>> active_period;
    std::optional<std::string> tradition;
    std::vector<IngestedWorkId> works;
    StyleProfile style_profile;
    std::vector<PeriodProfile> period_profiles;
    std::vector<std::string> tags;
};

// =============================================================================
// §4.2 EvolutionaryAnalysis
// =============================================================================

struct EvolutionaryAnalysis {
    ComposerProfileId composer{};
    std::vector<PeriodProfile> periods;
    std::vector<EvolutionaryTrend> trends;
};

// =============================================================================
// CorpusDatabase (root object)
// =============================================================================

struct CorpusDatabase {
    std::map<std::uint64_t, ComposerProfile> composers;
    std::map<std::uint64_t, StoredWork> works;
};

} // namespace sunny::core
