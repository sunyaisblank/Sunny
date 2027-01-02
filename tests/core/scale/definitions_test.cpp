/**
 * @file definitions_test.cpp
 * @brief Scale definitions unit tests
 *
 *
 * Tests scale definition lookup and built-in scale registry.
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>
#include <sunny/core/pitch/pitch_class_set.hpp>
#include <sunny/core/scale/definitions.hpp>

using namespace sunny::core;

TEST_CASE("Major scale definition", "[scale][core]") {
    SECTION("Major scale has correct intervals") {
        REQUIRE(SCALE_MAJOR.size() == 7);
        REQUIRE(SCALE_MAJOR[0] == 0);  // Root
        REQUIRE(SCALE_MAJOR[1] == 2);  // Major 2nd
        REQUIRE(SCALE_MAJOR[2] == 4);  // Major 3rd
        REQUIRE(SCALE_MAJOR[3] == 5);  // Perfect 4th
        REQUIRE(SCALE_MAJOR[4] == 7);  // Perfect 5th
        REQUIRE(SCALE_MAJOR[5] == 9);  // Major 6th
        REQUIRE(SCALE_MAJOR[6] == 11); // Major 7th
    }

    SECTION("Major scale whole/half pattern: W-W-H-W-W-W-H") {
        // Verify step pattern
        REQUIRE(SCALE_MAJOR[1] - SCALE_MAJOR[0] == 2); // W
        REQUIRE(SCALE_MAJOR[2] - SCALE_MAJOR[1] == 2); // W
        REQUIRE(SCALE_MAJOR[3] - SCALE_MAJOR[2] == 1); // H
        REQUIRE(SCALE_MAJOR[4] - SCALE_MAJOR[3] == 2); // W
        REQUIRE(SCALE_MAJOR[5] - SCALE_MAJOR[4] == 2); // W
        REQUIRE(SCALE_MAJOR[6] - SCALE_MAJOR[5] == 2); // W
        // Final step to octave: 12 - 11 = 1 (H)
    }
}

TEST_CASE("Minor scale definitions", "[scale][core]") {
    SECTION("Natural minor has correct intervals") {
        REQUIRE(SCALE_MINOR.size() == 7);
        REQUIRE(SCALE_MINOR[0] == 0);
        REQUIRE(SCALE_MINOR[1] == 2);
        REQUIRE(SCALE_MINOR[2] == 3); // Minor 3rd
        REQUIRE(SCALE_MINOR[3] == 5);
        REQUIRE(SCALE_MINOR[4] == 7);
        REQUIRE(SCALE_MINOR[5] == 8);  // Minor 6th
        REQUIRE(SCALE_MINOR[6] == 10); // Minor 7th
    }

    SECTION("Harmonic minor has raised 7th") {
        REQUIRE(SCALE_HARMONIC_MINOR[6] == 11); // Major 7th
        // Rest same as natural minor
        REQUIRE(SCALE_HARMONIC_MINOR[2] == 3);
        REQUIRE(SCALE_HARMONIC_MINOR[5] == 8);
    }

    SECTION("Melodic minor has raised 6th and 7th") {
        REQUIRE(SCALE_MELODIC_MINOR[5] == 9);  // Major 6th
        REQUIRE(SCALE_MELODIC_MINOR[6] == 11); // Major 7th
        REQUIRE(SCALE_MELODIC_MINOR[2] == 3);  // Minor 3rd
    }
}

TEST_CASE("Mode definitions", "[scale][core]") {
    SECTION("Dorian is minor with raised 6th") {
        REQUIRE(SCALE_DORIAN[2] == 3);  // Minor 3rd
        REQUIRE(SCALE_DORIAN[5] == 9);  // Major 6th (raised)
        REQUIRE(SCALE_DORIAN[6] == 10); // Minor 7th
    }

    SECTION("Phrygian is minor with lowered 2nd") {
        REQUIRE(SCALE_PHRYGIAN[1] == 1); // Minor 2nd (lowered)
        REQUIRE(SCALE_PHRYGIAN[2] == 3); // Minor 3rd
    }

    SECTION("Lydian is major with raised 4th") {
        REQUIRE(SCALE_LYDIAN[2] == 4); // Major 3rd
        REQUIRE(SCALE_LYDIAN[3] == 6); // Augmented 4th (raised)
    }

    SECTION("Mixolydian is major with lowered 7th") {
        REQUIRE(SCALE_MIXOLYDIAN[2] == 4);  // Major 3rd
        REQUIRE(SCALE_MIXOLYDIAN[6] == 10); // Minor 7th (lowered)
    }

    SECTION("Locrian has lowered 2nd and 5th") {
        REQUIRE(SCALE_LOCRIAN[1] == 1); // Minor 2nd
        REQUIRE(SCALE_LOCRIAN[4] == 6); // Diminished 5th
    }
}

TEST_CASE("Pentatonic scales", "[scale][core]") {
    SECTION("Pentatonic major has 5 notes") {
        REQUIRE(SCALE_PENTATONIC_MAJOR.size() == 5);
        REQUIRE(SCALE_PENTATONIC_MAJOR[0] == 0);
        REQUIRE(SCALE_PENTATONIC_MAJOR[1] == 2);
        REQUIRE(SCALE_PENTATONIC_MAJOR[2] == 4);
        REQUIRE(SCALE_PENTATONIC_MAJOR[3] == 7);
        REQUIRE(SCALE_PENTATONIC_MAJOR[4] == 9);
    }

    SECTION("Pentatonic minor has 5 notes") {
        REQUIRE(SCALE_PENTATONIC_MINOR.size() == 5);
        REQUIRE(SCALE_PENTATONIC_MINOR[0] == 0);
        REQUIRE(SCALE_PENTATONIC_MINOR[1] == 3);
        REQUIRE(SCALE_PENTATONIC_MINOR[2] == 5);
        REQUIRE(SCALE_PENTATONIC_MINOR[3] == 7);
        REQUIRE(SCALE_PENTATONIC_MINOR[4] == 10);
    }
}

TEST_CASE("Blues scale", "[scale][core]") {
    SECTION("Blues scale has blue note (b5)") {
        REQUIRE(SCALE_BLUES.size() == 6);
        REQUIRE(SCALE_BLUES[0] == 0);
        REQUIRE(SCALE_BLUES[1] == 3);  // Minor 3rd
        REQUIRE(SCALE_BLUES[2] == 5);  // Perfect 4th
        REQUIRE(SCALE_BLUES[3] == 6);  // Blue note (dim 5th)
        REQUIRE(SCALE_BLUES[4] == 7);  // Perfect 5th
        REQUIRE(SCALE_BLUES[5] == 10); // Minor 7th
    }
}

TEST_CASE("Symmetric scales", "[scale][core]") {
    SECTION("Whole tone has 6 notes, all whole steps") {
        REQUIRE(SCALE_WHOLE_TONE.size() == 6);
        for (std::size_t i = 0; i < SCALE_WHOLE_TONE.size(); ++i) {
            REQUIRE(SCALE_WHOLE_TONE[i] == static_cast<Interval>(i * 2));
        }
    }

    SECTION("Diminished half-whole has 8 notes") {
        REQUIRE(SCALE_DIMINISHED_HW.size() == 8);
        // Alternating half-whole pattern
        REQUIRE(SCALE_DIMINISHED_HW[1] - SCALE_DIMINISHED_HW[0] == 1); // H
        REQUIRE(SCALE_DIMINISHED_HW[2] - SCALE_DIMINISHED_HW[1] == 2); // W
        REQUIRE(SCALE_DIMINISHED_HW[3] - SCALE_DIMINISHED_HW[2] == 1); // H
        REQUIRE(SCALE_DIMINISHED_HW[4] - SCALE_DIMINISHED_HW[3] == 2); // W
    }

    SECTION("Diminished whole-half has 8 notes") {
        REQUIRE(SCALE_DIMINISHED_WH.size() == 8);
        // Alternating whole-half pattern
        REQUIRE(SCALE_DIMINISHED_WH[1] - SCALE_DIMINISHED_WH[0] == 2); // W
        REQUIRE(SCALE_DIMINISHED_WH[2] - SCALE_DIMINISHED_WH[1] == 1); // H
        REQUIRE(SCALE_DIMINISHED_WH[3] - SCALE_DIMINISHED_WH[2] == 2); // W
        REQUIRE(SCALE_DIMINISHED_WH[4] - SCALE_DIMINISHED_WH[3] == 1); // H
    }

    SECTION("Chromatic has all 12 notes") {
        REQUIRE(SCALE_CHROMATIC.size() == 12);
        for (int i = 0; i < 12; ++i) {
            REQUIRE(SCALE_CHROMATIC[i] == static_cast<Interval>(i));
        }
    }
}

TEST_CASE("Scale lookup by name", "[scale][core]") {
    SECTION("Find existing scales") {
        auto major = find_scale("major");
        REQUIRE(major.has_value());
        REQUIRE(major->name == "major");

        auto minor = find_scale("minor");
        REQUIRE(minor.has_value());

        auto dorian = find_scale("dorian");
        REQUIRE(dorian.has_value());
    }

    SECTION("Case-insensitive lookup") {
        auto major1 = find_scale("major");
        auto major2 = find_scale("Major");
        auto major3 = find_scale("MAJOR");

        REQUIRE(major1.has_value());
        REQUIRE(major2.has_value());
        REQUIRE(major3.has_value());
    }

    SECTION("Unknown scale returns nullopt") {
        auto unknown = find_scale("nonexistent");
        REQUIRE_FALSE(unknown.has_value());
    }
}

TEST_CASE("Scale name listing", "[scale][core]") {
    SECTION("Returns non-empty list") {
        auto names = list_scale_names();
        REQUIRE(names.size() > 0);
    }

    SECTION("Contains common scales") {
        auto names = list_scale_names();
        bool has_major = false;
        bool has_minor = false;
        bool has_dorian = false;

        for (auto name : names) {
            if (name == "major") has_major = true;
            if (name == "minor") has_minor = true;
            if (name == "dorian") has_dorian = true;
        }

        REQUIRE(has_major);
        REQUIRE(has_minor);
        REQUIRE(has_dorian);
    }
}

TEST_CASE("Melodic minor modes completeness (§4.2.3)", "[scale][core]") {
    SECTION("Dorian b2 (mode 2) has correct intervals") {
        auto scale = find_scale("dorian_b2");
        REQUIRE(scale.has_value());
        REQUIRE(scale->note_count == 7);
        auto span = scale->get_intervals();
        // {0, 1, 3, 5, 7, 9, 10} — step pattern (1,2,2,2,2,1,2)
        REQUIRE(span[0] == 0);
        REQUIRE(span[1] == 1);  // b2
        REQUIRE(span[2] == 3);  // m3
        REQUIRE(span[3] == 5);  // P4
        REQUIRE(span[4] == 7);  // P5
        REQUIRE(span[5] == 9);  // M6
        REQUIRE(span[6] == 10); // m7
    }

    SECTION("Dorian b2 step pattern sums to 12") {
        auto scale = find_scale("dorian_b2");
        REQUIRE(scale.has_value());
        auto steps = scale->step_pattern();
        int sum = 0;
        for (auto s : steps)
            sum += s;
        REQUIRE(sum == 12);
        // Verify individual steps: (1,2,2,2,2,1,2)
        REQUIRE(steps[0] == 1);
        REQUIRE(steps[1] == 2);
        REQUIRE(steps[2] == 2);
        REQUIRE(steps[3] == 2);
        REQUIRE(steps[4] == 2);
        REQUIRE(steps[5] == 1);
        REQUIRE(steps[6] == 2);
    }

    SECTION("Mixolydian b6 (mode 5) has correct intervals") {
        auto scale = find_scale("mixolydian_b6");
        REQUIRE(scale.has_value());
        REQUIRE(scale->note_count == 7);
        auto span = scale->get_intervals();
        // {0, 2, 4, 5, 7, 8, 10} — step pattern (2,2,1,2,1,2,2)
        REQUIRE(span[0] == 0);
        REQUIRE(span[1] == 2);  // M2
        REQUIRE(span[2] == 4);  // M3
        REQUIRE(span[3] == 5);  // P4
        REQUIRE(span[4] == 7);  // P5
        REQUIRE(span[5] == 8);  // m6 (b6)
        REQUIRE(span[6] == 10); // m7
    }

    SECTION("Mixolydian b6 step pattern sums to 12") {
        auto scale = find_scale("mixolydian_b6");
        REQUIRE(scale.has_value());
        auto steps = scale->step_pattern();
        int sum = 0;
        for (auto s : steps)
            sum += s;
        REQUIRE(sum == 12);
        // Verify individual steps: (2,2,1,2,1,2,2)
        REQUIRE(steps[0] == 2);
        REQUIRE(steps[1] == 2);
        REQUIRE(steps[2] == 1);
        REQUIRE(steps[3] == 2);
        REQUIRE(steps[4] == 1);
        REQUIRE(steps[5] == 2);
        REQUIRE(steps[6] == 2);
    }

    SECTION("All 7 melodic minor modes are present and derivable") {
        // All modes of melodic minor {0,2,3,5,7,9,11}
        REQUIRE(find_scale("melodic_minor").has_value());    // Mode 1
        REQUIRE(find_scale("dorian_b2").has_value());        // Mode 2
        REQUIRE(find_scale("lydian_augmented").has_value()); // Mode 3
        REQUIRE(find_scale("lydian_dominant").has_value());  // Mode 4
        REQUIRE(find_scale("mixolydian_b6").has_value());    // Mode 5
        REQUIRE(find_scale("locrian_natural2").has_value()); // Mode 6
        REQUIRE(find_scale("super_locrian").has_value());    // Mode 7
    }
}

TEST_CASE("Bebop minor intervals (§4.2.7)", "[scale][core]") {
    SECTION("Bebop minor = Dorian + natural 3rd") {
        auto scale = find_scale("bebop_minor");
        REQUIRE(scale.has_value());
        REQUIRE(scale->note_count == 8);
        auto span = scale->get_intervals();
        // Dorian {0,2,3,5,7,9,10} + natural 3rd (4) = {0,2,3,4,5,7,9,10}
        REQUIRE(span[0] == 0);
        REQUIRE(span[1] == 2);
        REQUIRE(span[2] == 3); // m3
        REQUIRE(span[3] == 4); // M3 (added passing tone)
        REQUIRE(span[4] == 5);
        REQUIRE(span[5] == 7);
        REQUIRE(span[6] == 9);
        REQUIRE(span[7] == 10);
    }

    SECTION("Bebop minor step pattern (2,1,1,1,2,2,1,2) sums to 12") {
        auto scale = find_scale("bebop_minor");
        REQUIRE(scale.has_value());
        auto steps = scale->step_pattern();
        REQUIRE(steps.size() == 8);
        int sum = 0;
        for (auto s : steps)
            sum += s;
        REQUIRE(sum == 12);
        // Verify: (2,1,1,1,2,2,1,2)
        REQUIRE(steps[0] == 2);
        REQUIRE(steps[1] == 1);
        REQUIRE(steps[2] == 1);
        REQUIRE(steps[3] == 1);
        REQUIRE(steps[4] == 2);
        REQUIRE(steps[5] == 2);
        REQUIRE(steps[6] == 1);
        REQUIRE(steps[7] == 2);
    }
}

// =============================================================================
// §16.1.4 Scale round-trip: step_pattern → reconstruct intervals → compare
// =============================================================================

TEST_CASE("step_pattern round-trip (§16.1.4)", "[scale][core]") {
    SECTION("All built-in scales: step_pattern reconstructs original intervals") {
        auto names = list_scale_names();
        for (auto name : names) {
            auto scale = find_scale(name);
            REQUIRE(scale.has_value());

            auto intervals = scale->get_intervals();
            auto steps = scale->step_pattern();

            // Reconstruct intervals from step pattern
            std::vector<Interval> reconstructed;
            reconstructed.push_back(0);
            Interval acc = 0;
            for (std::size_t i = 0; i < steps.size() - 1; ++i) {
                acc += steps[i];
                reconstructed.push_back(acc);
            }

            REQUIRE(reconstructed.size() == intervals.size());
            for (std::size_t i = 0; i < reconstructed.size(); ++i) {
                REQUIRE(reconstructed[i] == intervals[i]);
            }
        }
    }

    SECTION("All built-in scales: step pattern sums to 12") {
        auto names = list_scale_names();
        for (auto name : names) {
            auto scale = find_scale(name);
            REQUIRE(scale.has_value());
            auto steps = scale->step_pattern();
            int sum = 0;
            for (auto s : steps)
                sum += s;
            REQUIRE(sum == 12);
        }
    }
}

TEST_CASE("every catalogued scale has the interval pattern of its table row", "[scale][core]") {
    const std::vector<std::pair<std::string_view, std::vector<int>>> rows{
        {"ionian", {2, 2, 1, 2, 2, 2, 1}},
        {"major", {2, 2, 1, 2, 2, 2, 1}},
        {"dorian", {2, 1, 2, 2, 2, 1, 2}},
        {"phrygian", {1, 2, 2, 2, 1, 2, 2}},
        {"lydian", {2, 2, 2, 1, 2, 2, 1}},
        {"mixolydian", {2, 2, 1, 2, 2, 1, 2}},
        {"aeolian", {2, 1, 2, 2, 1, 2, 2}},
        {"minor", {2, 1, 2, 2, 1, 2, 2}},
        {"locrian", {1, 2, 2, 1, 2, 2, 2}},
        {"harmonic_minor", {2, 1, 2, 2, 1, 3, 1}},
        {"melodic_minor", {2, 1, 2, 2, 2, 2, 1}},
        {"dorian_b2", {1, 2, 2, 2, 2, 1, 2}},
        {"lydian_augmented", {2, 2, 2, 2, 1, 2, 1}},
        {"lydian_dominant", {2, 2, 2, 1, 2, 1, 2}},
        {"mixolydian_b6", {2, 2, 1, 2, 1, 2, 2}},
        {"locrian_natural2", {2, 1, 2, 1, 2, 2, 2}},
        {"super_locrian", {1, 2, 1, 2, 2, 2, 2}},
        {"whole_tone", {2, 2, 2, 2, 2, 2}},
        {"diminished_hw", {1, 2, 1, 2, 1, 2, 1, 2}},
        {"diminished_wh", {2, 1, 2, 1, 2, 1, 2, 1}},
        {"augmented", {3, 1, 3, 1, 3, 1}},
        {"chromatic", {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1}},
        {"tritone", {6, 6}},
        {"pentatonic_major", {2, 2, 3, 2, 3}},
        {"pentatonic_minor", {3, 2, 2, 3, 2}},
        {"blues", {3, 2, 1, 1, 3, 2}},
        {"bebop_dominant", {2, 2, 1, 2, 2, 1, 1, 1}},
        {"bebop_major", {2, 2, 1, 2, 1, 1, 2, 1}},
        {"bebop_minor", {2, 1, 1, 1, 2, 2, 1, 2}},
        {"hungarian_minor", {2, 1, 3, 1, 1, 3, 1}},
        {"double_harmonic", {1, 3, 1, 2, 1, 3, 1}},
        {"hirajoshi", {2, 1, 4, 1, 4}},
        {"in_sen", {1, 4, 2, 3, 2}},
        {"kumoi", {2, 1, 4, 2, 3}},
        {"pelog", {1, 2, 4, 1, 4}},
        {"iwato", {1, 4, 1, 4, 2}},
        {"prometheus", {2, 2, 2, 3, 1, 2}},
    };
    for (const auto& [name, pattern] : rows) {
        CAPTURE(name);
        const auto scale = find_scale(name);
        REQUIRE(scale.has_value());
        std::vector<int> found;
        const auto intervals = scale->get_intervals();
        for (std::size_t i = 0; i < intervals.size(); ++i)
            found.push_back((i + 1 < intervals.size() ? intervals[i + 1] : 12) - intervals[i]);
        CHECK(found == pattern);
    }
}

TEST_CASE("modes share one interval vector and symmetric scales repeat at their period",
          "[scale][core]") {
    const auto classes = [](std::string_view name) {
        PitchClassSet set;
        for (const auto interval : find_scale(name).value().get_intervals())
            set.insert(PitchClass::wrapped(interval));
        return set;
    };
    for (const auto mode :
         {"ionian", "dorian", "phrygian", "lydian", "mixolydian", "aeolian", "locrian"}) {
        CAPTURE(mode);
        CHECK(pcs_interval_vector(classes(mode)) == std::array<int, 6>{2, 5, 4, 3, 6, 1});
        CHECK(pcs_t_equivalent(classes(mode), classes("ionian")));
    }
    for (const auto& [name, period] : {std::pair{"whole_tone", 2},
                                       std::pair{"diminished_hw", 3},
                                       std::pair{"augmented", 4},
                                       std::pair{"tritone", 6},
                                       std::pair{"ionian", 12}}) {
        CAPTURE(name);
        const auto scale = classes(name);
        for (int shift = 1; shift <= 12; ++shift)
            CHECK((pcs_transpose(scale, shift) == scale) == (shift % period == 0));
    }
}
