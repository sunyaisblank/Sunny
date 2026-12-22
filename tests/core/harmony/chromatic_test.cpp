/**
 * @file chromatic_test.cpp
 * @brief Chromatic harmony unit tests
 *
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>
#include <sunny/core/harmony/chromatic.hpp>
#include <sunny/core/pitch/pitch_class.hpp>

using namespace sunny::core;

TEST_CASE("neapolitan_sixth in C minor", "[harmony][core]") {
    SECTION("bII6 root is Db") {
        auto nea = neapolitan_sixth(0, true, 4);
        REQUIRE(nea.has_value());
        REQUIRE(nea->root == 1); // Db
        REQUIRE(nea->inversion == 1);
    }

    SECTION("First inversion: bass is not the root") {
        auto nea = neapolitan_sixth(0, true, 4);
        REQUIRE(nea.has_value());
        // In first inversion, bass should be the third (F)
        REQUIRE(nea->notes.front() % 12 == 5); // F
    }

    SECTION("Contains three notes") {
        auto nea = neapolitan_sixth(0, true, 4);
        REQUIRE(nea.has_value());
        REQUIRE(nea->notes.size() == 3);
    }

    SECTION("Neapolitan in G minor") {
        auto nea = neapolitan_sixth(7, true, 4);
        REQUIRE(nea.has_value());
        REQUIRE(nea->root == 8); // Ab
    }
}

TEST_CASE("neapolitan_sixth in C major", "[harmony][core]") {
    SECTION("Works in major key (borrowed chord)") {
        auto nea = neapolitan_sixth(0, false, 4);
        REQUIRE(nea.has_value());
        REQUIRE(nea->root == 1); // Db
    }
}

TEST_CASE("augmented_sixth Italian", "[harmony][core]") {
    SECTION("It+6 in C minor has 3 notes") {
        auto it6 = augmented_sixth(AugSixthType::Italian, 0, 4);
        REQUIRE(it6.has_value());
        REQUIRE(it6->notes.size() == 3);
        REQUIRE(it6->quality == "It+6");
    }

    SECTION("It+6 pitch classes are Ab, C, F#") {
        auto it6 = augmented_sixth(AugSixthType::Italian, 0, 4);
        REQUIRE(it6.has_value());
        auto pcs = it6->pitch_classes();
        // Should contain 8 (Ab), 0 (C), 6 (F#)
        REQUIRE(std::find(pcs.begin(), pcs.end(), 8) != pcs.end());
        REQUIRE(std::find(pcs.begin(), pcs.end(), 0) != pcs.end());
        REQUIRE(std::find(pcs.begin(), pcs.end(), 6) != pcs.end());
    }
}

TEST_CASE("augmented_sixth French", "[harmony][core]") {
    SECTION("Fr+6 in C minor has 4 notes") {
        auto fr6 = augmented_sixth(AugSixthType::French, 0, 4);
        REQUIRE(fr6.has_value());
        REQUIRE(fr6->notes.size() == 4);
        REQUIRE(fr6->quality == "Fr+6");
    }

    SECTION("Fr+6 pitch classes are Ab, C, D, F#") {
        auto fr6 = augmented_sixth(AugSixthType::French, 0, 4);
        REQUIRE(fr6.has_value());
        auto pcs = fr6->pitch_classes();
        REQUIRE(std::find(pcs.begin(), pcs.end(), 8) != pcs.end());
        REQUIRE(std::find(pcs.begin(), pcs.end(), 0) != pcs.end());
        REQUIRE(std::find(pcs.begin(), pcs.end(), 2) != pcs.end());
        REQUIRE(std::find(pcs.begin(), pcs.end(), 6) != pcs.end());
    }
}

TEST_CASE("augmented_sixth German", "[harmony][core]") {
    SECTION("Ger+6 in C minor has 4 notes") {
        auto ger6 = augmented_sixth(AugSixthType::German, 0, 4);
        REQUIRE(ger6.has_value());
        REQUIRE(ger6->notes.size() == 4);
        REQUIRE(ger6->quality == "Ger+6");
    }

    SECTION("Ger+6 pitch classes are Ab, C, Eb, F#") {
        auto ger6 = augmented_sixth(AugSixthType::German, 0, 4);
        REQUIRE(ger6.has_value());
        auto pcs = ger6->pitch_classes();
        REQUIRE(std::find(pcs.begin(), pcs.end(), 8) != pcs.end());
        REQUIRE(std::find(pcs.begin(), pcs.end(), 0) != pcs.end());
        REQUIRE(std::find(pcs.begin(), pcs.end(), 3) != pcs.end());
        REQUIRE(std::find(pcs.begin(), pcs.end(), 6) != pcs.end());
    }

    SECTION("German aug6 is enharmonic to dom7") {
        // Ger+6 in C: Ab, C, Eb, F# ≅ Ab7 (Ab, C, Eb, Gb)
        auto ger6 = augmented_sixth(AugSixthType::German, 0, 4);
        REQUIRE(ger6.has_value());
        auto pcs = ger6->pitch_classes();
        // Same pitch classes as Ab dominant 7: {8, 0, 3, 6}
        std::sort(pcs.begin(), pcs.end());
        auto unique_end = std::unique(pcs.begin(), pcs.end());
        pcs.erase(unique_end, pcs.end());
        REQUIRE(pcs.size() == 4);
    }
}

TEST_CASE("augmented_sixth in other keys", "[harmony][core]") {
    SECTION("It+6 in A minor") {
        auto it6 = augmented_sixth(AugSixthType::Italian, 9, 4);
        REQUIRE(it6.has_value());
        auto pcs = it6->pitch_classes();
        // A minor: b6=F(5), 1=A(9), #4=D#(3)
        REQUIRE(std::find(pcs.begin(), pcs.end(), 5) != pcs.end());
        REQUIRE(std::find(pcs.begin(), pcs.end(), 9) != pcs.end());
        REQUIRE(std::find(pcs.begin(), pcs.end(), 3) != pcs.end());
    }
}

TEST_CASE("tritone_substitution", "[harmony][core]") {
    SECTION("Tritone sub of G7 is Db7") {
        auto sub = tritone_substitution(7, 4); // G = pc 7
        REQUIRE(sub.has_value());
        REQUIRE(sub->root == 1); // Db
        REQUIRE(sub->quality == "7");
        REQUIRE(sub->notes.size() == 4);
    }

    SECTION("Tritone sub of C7 is F#7/Gb7") {
        auto sub = tritone_substitution(0, 4);
        REQUIRE(sub.has_value());
        REQUIRE(sub->root == 6); // F#/Gb
    }

    SECTION("Tritone sub preserves 3rd and 7th exchange") {
        // G7: G(7), B(11), D(2), F(5)  — 3rd=B(11), 7th=F(5)
        // Db7: Db(1), F(5), Ab(8), Cb(11) — 3rd=F(5), 7th=Cb=B(11)
        auto g7 = tritone_substitution(1, 4); // sub of Db7 = G7
        REQUIRE(g7.has_value());
        REQUIRE(g7->root == 7);

        auto db7 = tritone_substitution(7, 4); // sub of G7 = Db7
        REQUIRE(db7.has_value());
        REQUIRE(db7->root == 1);

        // Both share pitch classes 11 and 5
        auto g7_pcs = g7->pitch_classes();
        auto db7_pcs = db7->pitch_classes();
        bool g7_has_11 = std::find(g7_pcs.begin(), g7_pcs.end(), 11) != g7_pcs.end();
        bool g7_has_5 = std::find(g7_pcs.begin(), g7_pcs.end(), 5) != g7_pcs.end();
        bool db7_has_11 = std::find(db7_pcs.begin(), db7_pcs.end(), 11) != db7_pcs.end();
        bool db7_has_5 = std::find(db7_pcs.begin(), db7_pcs.end(), 5) != db7_pcs.end();
        REQUIRE(g7_has_11);
        REQUIRE(g7_has_5);
        REQUIRE(db7_has_11);
        REQUIRE(db7_has_5);
    }

    SECTION("Double tritone sub returns original root") {
        auto sub1 = tritone_substitution(0, 4);
        REQUIRE(sub1.has_value());
        auto sub2 = tritone_substitution(sub1->root, 4);
        REQUIRE(sub2.has_value());
        REQUIRE(sub2->root == 0);
    }
}

TEST_CASE("common_tone_diminished", "[harmony][core]") {
    // D#°7 = {D#, F#, A, C} embellishes C (Aldwell-Schachter, Kostka-Payne): the common tone is
    // the root of the embellished chord, and the diminished root is its raised second degree.
    for (int target = 0; target < 12; ++target) {
        const auto root = PitchClass::wrapped(target);
        const auto chord = common_tone_diminished(root, 4);
        REQUIRE(chord.has_value());
        CHECK(chord->root == PitchClass::wrapped(target + 3));
        CHECK(chord->quality == "dim7");
        CHECK(chord->notes.size() == 4);
        const auto pcs = chord->pitch_classes();
        CHECK(std::find(pcs.begin(), pcs.end(), root) != pcs.end());
    }
}

TEST_CASE("neapolitan_sixth is a first inversion or an error", "[harmony][core]") {
    for (int key = 0; key < 12; ++key) {
        for (int octave = -1; octave <= 9; ++octave) {
            const auto chord = neapolitan_sixth(PitchClass::wrapped(key), false, octave);
            // The highest sounding member is the root one octave up.
            const int root = 12 * (octave + 1) + (key + 1) % 12;
            INFO("key " << key << ", octave " << octave);
            REQUIRE(chord.has_value() == (root + 12 <= 127));
            if (!chord) {
                CHECK(chord.error() == ErrorCode::ChordGenerationFailed);
                continue;
            }
            CHECK(chord->inversion == 1);
            CHECK(std::vector<int>(chord->notes.begin(), chord->notes.end()) ==
                  std::vector<int>{root + 4, root + 7, root + 12});
        }
    }
}

TEST_CASE("augmented sixths stand above the flat sixth within the octave", "[harmony][core]") {
    // In C: A flat 4, C5, (D5 or E flat 5,) F sharp 5
    const auto notes = [](AugSixthType type, PitchClass key) {
        return augmented_sixth(type, key, 4).value().notes;
    };
    CHECK(notes(AugSixthType::Italian, 0) == std::vector<MidiNote>{68, 72, 78});
    CHECK(notes(AugSixthType::French, 0) == std::vector<MidiNote>{68, 72, 74, 78});
    CHECK(notes(AugSixthType::German, 0) == std::vector<MidiNote>{68, 72, 75, 78});
    // In E the flat sixth is C, below every other tone's pitch class.
    CHECK(notes(AugSixthType::German, 4) == std::vector<MidiNote>{60, 64, 67, 70});
}
