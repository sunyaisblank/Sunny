/**
 * @file authoring_work_test.cpp
 * @brief Guard against authoring work that grows with notes written times Score size
 */

#include "../../support/allocation_count.hpp"

#include <catch2/catch_test_macros.hpp>
#include <sunny/core/score/mutations.hpp>
#include <sunny/core/score/workflows.hpp>

using namespace sunny::core;
using sunny::test::allocations_of;

namespace {

constexpr std::uint32_t FREE_BARS = 50;

std::vector<MelodyEntry> melody(std::uint32_t first_bar, std::size_t count) {
    std::vector<MelodyEntry> entries;
    for (std::size_t index = 0; index < count; ++index)
        entries.push_back({{first_bar + static_cast<std::uint32_t>(index / 4),
                            Beat{static_cast<std::int64_t>(index % 4), 4}},
                           SpelledPitch{static_cast<std::uint8_t>(index % 7), 0, 4},
                           Beat{1, 4},
                           std::nullopt,
                           std::nullopt});
    return entries;
}

/// A Score with some empty bars, and quarter notes in all after them.
Score filled_score(std::size_t notes) {
    ScoreSpec spec;
    spec.title = "Work";
    spec.total_bars = FREE_BARS + static_cast<std::uint32_t>(notes / 4);
    spec.bpm = 96;
    spec.key_root = SpelledPitch{0, 0, 4};
    spec.parts.emplace_back();
    spec.parts.back().name = "Part";
    spec.parts.back().instrument_type = InstrumentType::Piano;
    auto score = create_score(spec);
    REQUIRE(score.has_value());
    REQUIRE(write_melody(*score, score->parts[0].id, 0, melody(FREE_BARS + 1, notes)).has_value());
    return std::move(*score);
}

/// Allocations to copy and validate a Score once.
std::size_t whole_score_work(const Score& score) {
    return allocations_of([&] {
        const Score copy = score;
        REQUIRE(is_compilable(copy));
    });
}

} // namespace

TEST_CASE("Writing more notes costs the same in a small and a large Score",
          "[score-ir][workflow][performance][regression]") {
    std::vector<std::size_t> added_work;
    for (const std::size_t size : {400U, 4000U}) {
        const Score score = filled_score(size);
        const auto work = [&](std::size_t count) {
            Score edited = score;
            UndoStack undo;
            const auto entries = melody(1, count);
            return allocations_of([&] {
                REQUIRE(write_melody(edited, edited.parts[0].id, 0, entries, &undo).has_value());
            });
        };
        const auto few = work(20);
        const auto many = work(200);
        REQUIRE(many > few);
        added_work.push_back(many - few);
        if (size == 4000) CHECK(few < 5 * whole_score_work(score));
    }
    // 180 more notes would add 180 times the larger Score if each went over all of it.
    CHECK(added_work[1] < added_work[0] + added_work[0] / 4);
}

TEST_CASE("Region and single-note edits go over the Score a fixed number of times",
          "[score-ir][workflow][performance][regression]") {
    Score score = filled_score(4000);
    const auto whole = whole_score_work(score);
    UndoStack undo;
    const ScoreRegion everything{SCORE_START, {score.metadata.total_bars + 1, Beat::zero()}, {}};
    CHECK(
        allocations_of([&] {
            REQUIRE(
                set_articulation(score, everything, ArticulationType::Staccato, &undo).has_value());
        }) < 5 * whole);

    const auto& notes = score.parts[0].measures[FREE_BARS].voices[0].events;
    const auto id = notes.front().id;
    CHECK(allocations_of([&] {
              REQUIRE(modify_note(score,
                                  id,
                                  0,
                                  SpelledPitch{1, 0, 4},
                                  std::nullopt,
                                  std::nullopt,
                                  std::nullopt,
                                  &undo)
                          .has_value());
          }) < 5 * whole);
}
