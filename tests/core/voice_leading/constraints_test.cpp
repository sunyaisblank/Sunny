/**
 * @file constraints_test.cpp
 * @brief Voice-leading constraints unit tests
 *
 */

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <sunny/core/harmony/roman_numeral.hpp>
#include <sunny/core/voice_leading/constraints.hpp>

using namespace sunny::core;

namespace {

VLConstraintConfig test_config() {
    auto config = default_constraint_config();
    config.key_root = 0; // C major
    config.is_minor = false;
    return config;
}

ChordVoicing
make_voicing(PitchClass root, const std::string& quality, std::vector<MidiNote> notes) {
    ChordVoicing cv;
    cv.root = root;
    cv.quality = quality;
    cv.notes = std::move(notes);
    cv.inversion = 0;
    return cv;
}

} // namespace

TEST_CASE("default_constraint_config", "[voiceleading][core]") {
    SECTION("Config has all rules") {
        auto config = default_constraint_config();
        REQUIRE(config.severities.size() == 11);
    }

    SECTION("Parallel fifths are Error severity") {
        auto config = default_constraint_config();
        REQUIRE(config.severities.at(VLConstraintRule::NoParallelFifths) ==
                ConstraintSeverity::Error);
    }

    SECTION("SATB voice ranges are set") {
        auto config = default_constraint_config();
        REQUIRE(config.voice_ranges.size() == 4);
    }
}

TEST_CASE("NoParallelFifths", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("Parallel fifths detected") {
        // C-G moving to D-A in parallel (both voices up by whole tone)
        auto prev = make_voicing(0, "major", {48, 55, 60, 67}); // C3, G3, C4, G4
        auto next = make_voicing(2, "major", {50, 57, 62, 69}); // D3, A3, D4, A4

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::NoParallelFifths) found = true;
        }
        REQUIRE(found);
    }

    SECTION("Contrary motion to fifth is allowed") {
        // Bass goes down, upper goes up — both land on a fifth but in contrary motion
        auto prev = make_voicing(0, "major", {48, 60, 64, 67});
        auto next = make_voicing(7, "major", {43, 59, 62, 67});

        auto v = check_voice_leading(prev, next, config);
        bool found_parallel = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::NoParallelFifths) found_parallel = true;
        }
        REQUIRE_FALSE(found_parallel);
    }
}

TEST_CASE("NoParallelOctaves", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("Parallel octaves detected") {
        // C3-C4 moving to D3-D4
        auto prev = make_voicing(0, "major", {48, 60, 64, 67});
        auto next = make_voicing(2, "minor", {50, 62, 65, 69});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::NoParallelOctaves) found = true;
        }
        REQUIRE(found);
    }
}

TEST_CASE("LeadingToneResolution", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("Leading tone not resolving to tonic flagged") {
        // B4 (leading tone in C) moves to A4 instead of C5
        auto prev = make_voicing(7, "major", {43, 59, 67, 71}); // G2, B3, G4, B4
        auto next = make_voicing(0, "major", {48, 60, 64, 69}); // C3, C4, E4, A4

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::LeadingToneResolution) found = true;
        }
        REQUIRE(found);
    }

    SECTION("Leading tone resolving up to tonic is clean") {
        // B4 resolves to C5
        auto prev = make_voicing(7, "major", {43, 59, 62, 71}); // G2, B3, D4, B4
        auto next = make_voicing(0, "major", {48, 60, 64, 72}); // C3, C4, E4, C5

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::LeadingToneResolution) found = true;
        }
        REQUIRE_FALSE(found);
    }
}

TEST_CASE("SeventhResolvesDown", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("Seventh moving up flagged") {
        // G7 chord: G, B, D, F. F (seventh) should resolve down.
        // F4(65) goes to G4(67) — up
        auto prev = make_voicing(7, "7", {43, 59, 62, 65});
        auto next = make_voicing(0, "major", {48, 60, 64, 67});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::SeventhResolvesDown) found = true;
        }
        REQUIRE(found);
    }

    SECTION("Seventh resolving down is clean") {
        // F4(65) resolves down to E4(64)
        auto prev = make_voicing(7, "7", {43, 59, 62, 65});
        auto next = make_voicing(0, "major", {48, 60, 64, 64});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::SeventhResolvesDown) found = true;
        }
        REQUIRE_FALSE(found);
    }
}

TEST_CASE("NoVoiceCrossing", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("Voice crossing detected") {
        auto prev = make_voicing(0, "major", {48, 60, 64, 67});
        // Next: second note is above third note
        auto next = make_voicing(5, "major", {53, 65, 60, 72});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::NoVoiceCrossing) found = true;
        }
        REQUIRE(found);
    }

    SECTION("Properly ordered voices are clean") {
        auto prev = make_voicing(0, "major", {48, 60, 64, 67});
        auto next = make_voicing(5, "major", {48, 60, 65, 69});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::NoVoiceCrossing) found = true;
        }
        REQUIRE_FALSE(found);
    }
}

TEST_CASE("NoLargeLeaps", "[voiceleading][core]") {
    auto config = test_config();
    config.max_leap = 12;
    config.max_inner_leap = 7;

    SECTION("Inner voice leap > 7 flagged") {
        // Inner voice jumps from C4(60) to B4(71) = 11 semitones
        auto prev = make_voicing(0, "major", {48, 60, 64, 67});
        auto next = make_voicing(7, "major", {43, 71, 67, 74});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::NoLargeLeaps) found = true;
        }
        REQUIRE(found);
    }

    SECTION("Bass leap of octave is allowed") {
        // Bass C3(48) to C4(60) = 12 semitones = max_leap
        auto prev = make_voicing(0, "major", {48, 60, 64, 67});
        auto next = make_voicing(0, "major", {60, 64, 67, 72});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::NoLargeLeaps) found = true;
        }
        REQUIRE_FALSE(found);
    }
}

TEST_CASE("NoDoubleLeadingTone", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("Doubled leading tone flagged") {
        // B appears twice in next chord
        auto prev = make_voicing(7, "major", {43, 59, 62, 67});
        auto next = make_voicing(0, "major", {47, 59, 64, 71}); // B2, B3, E4, B4

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::NoDoubleLeadingTone) found = true;
        }
        REQUIRE(found);
    }

    SECTION("Single leading tone is clean") {
        auto prev = make_voicing(7, "major", {43, 59, 62, 67});
        auto next = make_voicing(0, "major", {48, 60, 64, 71}); // C3, C4, E4, B4

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::NoDoubleLeadingTone) found = true;
        }
        REQUIRE_FALSE(found);
    }
}

TEST_CASE("Clean voice leading produces no violations", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("Textbook V-I resolution") {
        // V→I in C major, SATB, proper voice leading:
        // Bass: G2(43)→C3(48) up P4
        // Tenor: B2(47)→C3(48) up m2 (LT resolves to tonic — good)
        //... but that causes voice crossing with bass.
        //
        // Use a 3-voice voicing to keep it simple and avoid edge cases:
        // G4(67), B4(71), D5(74) → C5(72), C5(72), E5(76)
        // Wait — just use two chords where all rules pass.
        //
        // IV→I in C major (plagal, no leading tone concerns):
        auto prev = make_voicing(5, "major", {53, 60, 65, 69}); // F3, C4, F4, A4
        auto next = make_voicing(0, "major", {48, 60, 64, 67}); // C3, C4, E4, G4

        // Bass: F3(53)→C3(48) down P4
        // Tenor: C4(60)→C4(60) common tone
        // Alto: F4(65)→E4(64) down m2
        // Soprano: A4(69)→G4(67) down M2
        // No parallels, no voice crossing, no leading tone issues

        auto v = check_voice_leading(prev, next, config);
        REQUIRE_FALSE(has_errors(v));
    }
}

TEST_CASE("has_errors and filter_by_severity", "[voiceleading][core]") {
    SECTION("has_errors returns true when errors present") {
        std::vector<ConstraintViolation> v = {
            {VLConstraintRule::NoParallelFifths, ConstraintSeverity::Error, 0, 1, "test"},
        };
        REQUIRE(has_errors(v));
    }

    SECTION("has_errors returns false for warnings only") {
        std::vector<ConstraintViolation> v = {
            {VLConstraintRule::NoLargeLeaps, ConstraintSeverity::Warning, 0, -1, "test"},
        };
        REQUIRE_FALSE(has_errors(v));
    }

    SECTION("filter_by_severity works") {
        std::vector<ConstraintViolation> v = {
            {VLConstraintRule::NoParallelFifths, ConstraintSeverity::Error, 0, 1, "a"},
            {VLConstraintRule::NoLargeLeaps, ConstraintSeverity::Warning, 0, -1, "b"},
            {VLConstraintRule::NoParallelOctaves, ConstraintSeverity::Error, 0, 2, "c"},
        };
        auto errors = filter_by_severity(v, ConstraintSeverity::Error);
        REQUIRE(errors.size() == 2);
        auto warnings = filter_by_severity(v, ConstraintSeverity::Warning);
        REQUIRE(warnings.size() == 1);
    }

    SECTION("Empty violations") {
        std::vector<ConstraintViolation> v;
        REQUIRE_FALSE(has_errors(v));
        REQUIRE(filter_by_severity(v, ConstraintSeverity::Error).empty());
    }
}

TEST_CASE("Custom config changes rule severity", "[voiceleading][core]") {
    SECTION("Removing a rule from config falls back to warning severity") {
        auto config = test_config();
        config.severities.erase(VLConstraintRule::NoParallelFifths);

        // Same parallel fifths scenario
        auto prev = make_voicing(0, "major", {48, 55, 60, 67});
        auto next = make_voicing(2, "major", {50, 57, 62, 69});

        auto v = check_voice_leading(prev, next, config);
        auto violation = std::find_if(v.begin(), v.end(), [](const auto& item) {
            return item.rule == VLConstraintRule::NoParallelFifths;
        });
        REQUIRE(violation != v.end());
        CHECK(violation->severity == ConstraintSeverity::Warning);
    }

    SECTION("Changing severity to Preference downgrades violations") {
        auto config = test_config();
        // Downgrade all parallel motion rules to Preference
        config.severities[VLConstraintRule::NoParallelFifths] = ConstraintSeverity::Preference;
        config.severities[VLConstraintRule::NoParallelOctaves] = ConstraintSeverity::Preference;
        config.severities[VLConstraintRule::NoDoubleLeadingTone] = ConstraintSeverity::Preference;
        config.severities[VLConstraintRule::LeadingToneResolution] = ConstraintSeverity::Preference;
        config.severities[VLConstraintRule::NoVoiceCrossing] = ConstraintSeverity::Preference;

        auto prev = make_voicing(0, "major", {48, 55, 60, 67});
        auto next = make_voicing(2, "major", {50, 57, 62, 69});

        auto v = check_voice_leading(prev, next, config);
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::NoParallelFifths) {
                REQUIRE(viol.severity == ConstraintSeverity::Preference);
            }
        }
        REQUIRE_FALSE(has_errors(v));
    }
}

TEST_CASE("StepwiseAfterLeap (§7.4)", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("Stepwise motion (semitone) produces no StepwiseAfterLeap") {
        // All voices move by step: C→Db, E→F, G→Ab, C→Db
        auto prev = make_voicing(0, "major", {48, 64, 67, 72});
        auto next = make_voicing(1, "major", {49, 65, 68, 73});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::StepwiseAfterLeap) found = true;
        }
        REQUIRE_FALSE(found);
    }

    SECTION("Whole-tone motion produces no StepwiseAfterLeap") {
        // All voices move by whole step (2 semitones)
        auto prev = make_voicing(0, "major", {48, 64, 67, 72});
        auto next = make_voicing(2, "major", {50, 66, 69, 74});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::StepwiseAfterLeap) found = true;
        }
        REQUIRE_FALSE(found);
    }

    SECTION("Leap of a third (3 semitones) is flagged") {
        // Voice 0 leaps m3 (48→51)
        auto prev = make_voicing(0, "major", {48, 64, 67, 72});
        auto next = make_voicing(3, "minor", {51, 63, 66, 72});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::StepwiseAfterLeap && viol.voice_index == 0)
                found = true;
        }
        REQUIRE(found);
    }

    SECTION("StepwiseAfterLeap severity is Preference") {
        auto prev = make_voicing(0, "major", {48, 64, 67, 72});
        auto next = make_voicing(5, "major", {53, 65, 69, 72});

        auto v = check_voice_leading(prev, next, config);
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::StepwiseAfterLeap) {
                REQUIRE(viol.severity == ConstraintSeverity::Preference);
            }
        }
    }
}

TEST_CASE("CompleteChords (§7.4)", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("Complete major triad produces no CompleteChords violation") {
        // C major: C, E, G, C — root, 3rd, 5th all present
        auto prev = make_voicing(5, "major", {53, 60, 65, 69});
        auto next = make_voicing(0, "major", {48, 60, 64, 67});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::CompleteChords) found = true;
        }
        REQUIRE_FALSE(found);
    }

    SECTION("Missing third is flagged") {
        // Power chord C, G, C, G — no 3rd
        auto prev = make_voicing(5, "major", {53, 60, 65, 69});
        auto next = make_voicing(0, "5", {48, 55, 60, 67});

        auto v = check_voice_leading(prev, next, config);
        bool found_third = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::CompleteChords &&
                viol.description.find("third") != std::string::npos) {
                found_third = true;
            }
        }
        REQUIRE(found_third);
    }

    SECTION("Missing fifth is flagged for triads") {
        // C, E, E, C — no 5th, and not a 7th chord
        auto prev = make_voicing(5, "major", {53, 60, 65, 69});
        auto next = make_voicing(0, "major", {48, 60, 64, 72});

        auto v = check_voice_leading(prev, next, config);
        bool found_fifth = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::CompleteChords &&
                viol.description.find("fifth") != std::string::npos) {
                found_fifth = true;
            }
        }
        REQUIRE(found_fifth);
    }

    SECTION("Missing fifth allowed for 7th chords") {
        // G7 without 5th: G, B, F, G — 7th present, 5th omitted
        auto prev = make_voicing(0, "major", {48, 60, 64, 67});
        auto next = make_voicing(7, "7", {43, 59, 65, 67});

        auto v = check_voice_leading(prev, next, config);
        bool found_fifth = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::CompleteChords &&
                viol.description.find("fifth") != std::string::npos) {
                found_fifth = true;
            }
        }
        REQUIRE_FALSE(found_fifth);
    }
}

TEST_CASE("DoubleTheRoot (§7.4)", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("Root doubled in root position is clean") {
        // C, C, E, G — root doubled
        auto prev = make_voicing(5, "major", {53, 60, 65, 69});
        auto next = make_voicing(0, "major", {48, 60, 64, 67});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::DoubleTheRoot) found = true;
        }
        REQUIRE_FALSE(found);
    }

    SECTION("Root not doubled in root position 4-voice is flagged") {
        // C, E, G, B — root appears once, 4 voices, root position
        auto prev = make_voicing(5, "major", {53, 60, 65, 69});
        auto next = make_voicing(0, "major", {48, 64, 67, 71});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::DoubleTheRoot) found = true;
        }
        REQUIRE(found);
    }

    SECTION("Inversion chords skip DoubleTheRoot check") {
        // First inversion: E, G, C, E — root not doubled but inversion != 0
        ChordVoicing prev_cv = make_voicing(5, "major", {53, 60, 65, 69});
        ChordVoicing next_cv;
        next_cv.root = 0;
        next_cv.quality = "major";
        next_cv.notes = {52, 55, 60, 64}; // E3, G3, C4, E4
        next_cv.inversion = 1;

        auto v = check_voice_leading(prev_cv, next_cv, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::DoubleTheRoot) found = true;
        }
        REQUIRE_FALSE(found);
    }

    SECTION("3-voice chords skip DoubleTheRoot check") {
        // Only 3 voices — doubling rule applies to 4+ voices
        auto prev = make_voicing(5, "major", {53, 60, 65});
        auto next = make_voicing(0, "major", {48, 64, 67});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::DoubleTheRoot) found = true;
        }
        REQUIRE_FALSE(found);
    }

    SECTION("DoubleTheRoot severity is Preference") {
        auto prev = make_voicing(5, "major", {53, 60, 65, 69});
        auto next = make_voicing(0, "major", {48, 64, 67, 71});

        auto v = check_voice_leading(prev, next, config);
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::DoubleTheRoot) {
                REQUIRE(viol.severity == ConstraintSeverity::Preference);
            }
        }
    }
}

TEST_CASE("Empty chord handling", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("Empty prev returns no violations") {
        ChordVoicing empty;
        auto next = make_voicing(0, "major", {60, 64, 67});
        auto v = check_voice_leading(empty, next, config);
        REQUIRE(v.empty());
    }

    SECTION("Empty next returns no violations") {
        auto prev = make_voicing(0, "major", {60, 64, 67});
        ChordVoicing empty;
        auto v = check_voice_leading(prev, empty, config);
        REQUIRE(v.empty());
    }
}

// =============================================================================
// Cardinality mismatch detection (audit RC-F remediation)
// =============================================================================

TEST_CASE("check_voice_leading reports mismatched voice counts", "[voiceleading][core]") {
    auto config = test_config();

    SECTION("3-voice to 4-voice transition reports CardinalityMismatch") {
        auto prev = make_voicing(0, "major", {48, 64, 67});     // 3 notes
        auto next = make_voicing(5, "major", {53, 60, 65, 69}); // 4 notes

        auto v = check_voice_leading(prev, next, config);
        REQUIRE_FALSE(v.empty());

        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::CardinalityMismatch) {
                found = true;
                REQUIRE(viol.severity == ConstraintSeverity::Error);
                REQUIRE(viol.description.find("3") != std::string::npos);
                REQUIRE(viol.description.find("4") != std::string::npos);
            }
        }
        REQUIRE(found);
    }

    SECTION("4-voice to 3-voice transition reports CardinalityMismatch") {
        auto prev = make_voicing(0, "major", {48, 60, 64, 67}); // 4 notes
        auto next = make_voicing(5, "major", {53, 65, 69});     // 3 notes

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::CardinalityMismatch) found = true;
        }
        REQUIRE(found);
    }

    SECTION("CardinalityMismatch is the only violation reported") {
        auto prev = make_voicing(0, "major", {48, 64, 67});
        auto next = make_voicing(5, "major", {53, 60, 65, 69});

        auto v = check_voice_leading(prev, next, config);
        // Early return means no other rules are checked
        REQUIRE(v.size() == 1);
        REQUIRE(v[0].rule == VLConstraintRule::CardinalityMismatch);
    }

    SECTION("Equal cardinalities produce no CardinalityMismatch") {
        auto prev = make_voicing(0, "major", {48, 60, 64, 67});
        auto next = make_voicing(5, "major", {53, 60, 65, 69});

        auto v = check_voice_leading(prev, next, config);
        bool found = false;
        for (const auto& viol : v) {
            if (viol.rule == VLConstraintRule::CardinalityMismatch) found = true;
        }
        REQUIRE_FALSE(found);
    }
}

TEST_CASE("Default severities follow the constraint table", "[voiceleading][core]") {
    const auto severities = default_constraint_config().severities;
    const std::pair<VLConstraintRule, ConstraintSeverity> table[] = {
        {VLConstraintRule::NoParallelFifths, ConstraintSeverity::Error},
        {VLConstraintRule::NoParallelOctaves, ConstraintSeverity::Error},
        {VLConstraintRule::NoDirectFifthsOctaves, ConstraintSeverity::Warning},
        {VLConstraintRule::LeadingToneResolution, ConstraintSeverity::Warning},
        {VLConstraintRule::SeventhResolvesDown, ConstraintSeverity::Warning},
        {VLConstraintRule::NoVoiceCrossing, ConstraintSeverity::Warning},
        {VLConstraintRule::NoLargeLeaps, ConstraintSeverity::Preference},
        {VLConstraintRule::StepwiseAfterLeap, ConstraintSeverity::Preference},
        {VLConstraintRule::CompleteChords, ConstraintSeverity::Preference},
        {VLConstraintRule::DoubleTheRoot, ConstraintSeverity::Preference},
        {VLConstraintRule::NoDoubleLeadingTone, ConstraintSeverity::Error},
    };
    CHECK(severities.size() == std::size(table));
    for (const auto& [rule, severity] : table)
        CHECK(severities.at(rule) == severity);
}

TEST_CASE("Leading tone and chordal seventh resolve by their own step", "[voiceleading][core]") {
    const auto config = default_constraint_config(); // C major
    const auto broken =
        [&](const ChordVoicing& from, const ChordVoicing& to, VLConstraintRule rule) {
            const auto violations = check_voice_leading(from, to, config);
            return std::any_of(violations.begin(), violations.end(), [&](const auto& violation) {
                return violation.rule == rule;
            });
        };
    constexpr auto LEADING = VLConstraintRule::LeadingToneResolution;
    constexpr auto SEVENTH = VLConstraintRule::SeventhResolvesDown;
    const auto v7 = make_voicing(7, "7", {43, 59, 62, 65});

    // V7 → I: B rises to C, F falls to E.
    CHECK_FALSE(broken(v7, make_voicing(0, "major", {48, 60, 60, 64}), LEADING));
    CHECK_FALSE(broken(v7, make_voicing(0, "major", {48, 60, 60, 64}), SEVENTH));
    // B falling a major seventh to C is not the resolution, nor is F leaping down to C.
    CHECK(broken(v7, make_voicing(0, "major", {48, 48, 55, 64}), LEADING));
    CHECK(broken(v7, make_voicing(0, "major", {48, 60, 60, 60}), SEVENTH));
    // iii → IV and the like: the mediant's fifth is not a leading tone there.
    CHECK_FALSE(broken(make_voicing(4, "minor", {52, 59, 64, 67}),
                       make_voicing(5, "major", {53, 57, 65, 69}),
                       LEADING));
    // The diminished seventh of vii°7 falls too: A flat to G.
    const auto vii = make_voicing(11, "dim7", {47, 62, 65, 68});
    CHECK_FALSE(broken(vii, make_voicing(0, "major", {48, 60, 64, 67}), SEVENTH));
    CHECK(broken(vii, make_voicing(0, "major", {48, 60, 64, 72}), SEVENTH));
}

TEST_CASE("Direct fifths, a falling seventh and a doubled leading tone follow the constraint table",
          "[voiceleading][core]") {
    const auto broken =
        [](const ChordVoicing& from, const ChordVoicing& to, VLConstraintRule rule) {
            const auto violations = check_voice_leading(from, to, test_config());
            return std::ranges::any_of(violations, [&](const auto& v) { return v.rule == rule; });
        };
    constexpr auto DIRECT = VLConstraintRule::NoDirectFifthsOctaves;
    const auto two = [](PitchClass root, MidiNote bass, MidiNote soprano) {
        return make_voicing(root, "major", {bass, soprano});
    };
    // Both rise into the twelfth F3-C5: a leap in the soprano is a fault, a semitone is not.
    CHECK(broken(two(0, 48, 64), two(5, 53, 72), DIRECT));
    CHECK_FALSE(broken(two(0, 48, 71), two(5, 53, 72), DIRECT));
    CHECK(broken(two(0, 48, 69), two(5, 53, 72), DIRECT));       // a minor third is already a leap
    CHECK_FALSE(broken(two(5, 53, 64), two(0, 48, 67), DIRECT)); // contrary motion

    // In V7 to i the seventh falls a whole tone, F to E flat.
    const auto v7 = make_voicing(7, "7", {43, 59, 62, 65});
    CHECK_FALSE(broken(
        v7, make_voicing(0, "minor", {48, 60, 60, 63}), VLConstraintRule::SeventhResolvesDown));
    CHECK(broken(
        v7, make_voicing(0, "minor", {48, 60, 60, 67}), VLConstraintRule::SeventhResolvesDown));

    constexpr auto DOUBLED = VLConstraintRule::NoDoubleLeadingTone;
    const auto tonic = make_voicing(0, "major", {48, 60, 67, 72});
    CHECK(broken(tonic, make_voicing(7, "major", {47, 62, 67, 71}), DOUBLED));
    CHECK_FALSE(broken(tonic, make_voicing(7, "major", {43, 62, 67, 71}), DOUBLED));
}
