/**
 * @file roman_numeral_test.cpp
 * @brief Roman numeral parsing and chord generation unit tests
 *
 *
 * Tests Roman numeral parsing and chord generation from numerals.
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_vector.hpp>
#include <sunny/core/harmony/roman_numeral.hpp>
#include <sunny/core/scale/definitions.hpp>

using namespace sunny::core;

TEST_CASE("parse_roman_numeral basic", "[harmony][core]") {
    SECTION("Major numerals (uppercase)") {
        auto I = parse_roman_numeral("I");
        REQUIRE(I.has_value());
        REQUIRE(I->first == 0);     // Degree
        REQUIRE(I->second == true); // Is major

        auto IV = parse_roman_numeral("IV");
        REQUIRE(IV.has_value());
        REQUIRE(IV->first == 3);
        REQUIRE(IV->second == true);

        auto V = parse_roman_numeral("V");
        REQUIRE(V.has_value());
        REQUIRE(V->first == 4);
        REQUIRE(V->second == true);
    }

    SECTION("Minor numerals (lowercase)") {
        auto i = parse_roman_numeral("i");
        REQUIRE(i.has_value());
        REQUIRE(i->first == 0);
        REQUIRE(i->second == false);

        auto ii = parse_roman_numeral("ii");
        REQUIRE(ii.has_value());
        REQUIRE(ii->first == 1);
        REQUIRE(ii->second == false);

        auto vi = parse_roman_numeral("vi");
        REQUIRE(vi.has_value());
        REQUIRE(vi->first == 5);
        REQUIRE(vi->second == false);
    }

    SECTION("All seven degrees") {
        std::array<std::string_view, 7> numerals = {"I", "II", "III", "IV", "V", "VI", "VII"};
        for (int i = 0; i < 7; ++i) {
            auto result = parse_roman_numeral(numerals[i]);
            REQUIRE(result.has_value());
            REQUIRE(result->first == i);
        }
    }
}

TEST_CASE("parse_roman_numeral with modifiers", "[harmony][core]") {
    SECTION("Seventh chords") {
        auto V7 = parse_roman_numeral("V7");
        REQUIRE(V7.has_value());
        REQUIRE(V7->first == 4);

        auto ii7 = parse_roman_numeral("ii7");
        REQUIRE(ii7.has_value());
        REQUIRE(ii7->first == 1);
    }

    SECTION("Invalid numerals") {
        auto empty = parse_roman_numeral("");
        REQUIRE_FALSE(empty.has_value());

        auto invalid = parse_roman_numeral("X");
        REQUIRE_FALSE(invalid.has_value());
    }

    SECTION("Numeral with suffix parses base") {
        // "IIX" → parses "II" (degree 1), "X" is suffix
        auto iix = parse_roman_numeral("IIX");
        REQUIRE(iix.has_value());
        REQUIRE(iix->first == 1);
    }
}

TEST_CASE("generate_chord_from_numeral in C major", "[harmony][core]") {
    SECTION("I chord is C major") {
        auto result = generate_chord_from_numeral("I", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.root == 0); // C
        REQUIRE(chord.notes.size() >= 3);
        // C, E, G = 60, 64, 67
        REQUIRE(chord.notes[0] == 60);
        REQUIRE(chord.notes[1] == 64);
        REQUIRE(chord.notes[2] == 67);
    }

    SECTION("IV chord is F major") {
        auto result = generate_chord_from_numeral("IV", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.root == 5); // F
        // F, A, C = 65, 69, 72
        REQUIRE(chord.notes[0] == 65);
        REQUIRE(chord.notes[1] == 69);
        REQUIRE(chord.notes[2] == 72);
    }

    SECTION("V chord is G major") {
        auto result = generate_chord_from_numeral("V", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.root == 7); // G
        // G, B, D = 67, 71, 74
        REQUIRE(chord.notes[0] == 67);
        REQUIRE(chord.notes[1] == 71);
        REQUIRE(chord.notes[2] == 74);
    }

    SECTION("ii chord is D minor") {
        auto result = generate_chord_from_numeral("ii", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.root == 2); // D
        REQUIRE(chord.quality == "minor");
        // D, F, A = 62, 65, 69
        REQUIRE(chord.notes[0] == 62);
        REQUIRE(chord.notes[1] == 65);
        REQUIRE(chord.notes[2] == 69);
    }
}

TEST_CASE("generate_chord_from_numeral with modifiers", "[harmony][core]") {
    SECTION("V7 is dominant seventh") {
        auto result = generate_chord_from_numeral("V7", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.notes.size() >= 4);
        // G, B, D, F = 67, 71, 74, 77
        REQUIRE(chord.notes.size() == 4);
    }

    SECTION("vii° is diminished") {
        auto result = generate_chord_from_numeral("vii°", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.quality == "diminished");
        // B, D, F = 71, 74, 77
    }

    SECTION("an out-of-range inversion rejects the whole voicing") {
        // G8 dominant seventh fits, but realizing V43 would raise B8 above MIDI 127.
        const auto result = generate_chord_from_numeral("V43", 0, SCALE_MAJOR, 8);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == ErrorCode::ChordGenerationFailed);
    }
}

TEST_CASE("generate_chord basic", "[harmony][core]") {
    SECTION("C major chord") {
        auto result = generate_chord(0, "major", 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.root == 0);
        REQUIRE(chord.quality == "major");
        REQUIRE(chord.notes.size() == 3);
        REQUIRE(chord.notes[0] == 60); // C4
        REQUIRE(chord.notes[1] == 64); // E4
        REQUIRE(chord.notes[2] == 67); // G4
    }

    SECTION("C minor chord") {
        auto result = generate_chord(0, "minor", 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.quality == "minor");
        REQUIRE(chord.notes[1] == 63); // Eb4 (minor 3rd)
    }

    SECTION("C diminished chord") {
        auto result = generate_chord(0, "diminished", 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.notes[1] == 63); // Eb4 (minor 3rd)
        REQUIRE(chord.notes[2] == 66); // Gb4 (diminished 5th)
    }

    SECTION("C augmented chord") {
        auto result = generate_chord(0, "augmented", 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.notes[1] == 64); // E4 (major 3rd)
        REQUIRE(chord.notes[2] == 68); // G#4 (augmented 5th)
    }

    SECTION("an out-of-range member rejects the whole voicing") {
        // B8 is MIDI 119, but the dominant seventh member A9 would be 129.
        // A partial B-D#-F# result would falsely claim to be a seventh chord.
        const auto result = generate_chord(PitchClass{11}, "7", 8);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == ErrorCode::ChordGenerationFailed);
    }
}

TEST_CASE("generate_chord seventh chords", "[harmony][core]") {
    SECTION("C major 7") {
        auto result = generate_chord(0, "maj7", 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.notes.size() == 4);
        REQUIRE(chord.notes[3] == 71); // B4 (major 7th)
    }

    SECTION("C dominant 7") {
        auto result = generate_chord(0, "7", 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.notes.size() == 4);
        REQUIRE(chord.notes[3] == 70); // Bb4 (minor 7th)
    }

    SECTION("C minor 7") {
        auto result = generate_chord(0, "m7", 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.notes.size() == 4);
        REQUIRE(chord.notes[1] == 63); // Eb4 (minor 3rd)
        REQUIRE(chord.notes[3] == 70); // Bb4 (minor 7th)
    }

    SECTION("C diminished 7") {
        auto result = generate_chord(0, "dim7", 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.notes.size() == 4);
        REQUIRE(chord.notes[3] == 69); // A4 (diminished 7th = major 6th)
    }

    SECTION("C half-diminished") {
        auto result = generate_chord(0, "m7b5", 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.notes.size() == 4);
        REQUIRE(chord.notes[2] == 66); // Gb4 (diminished 5th)
        REQUIRE(chord.notes[3] == 70); // Bb4 (minor 7th)
    }
}

TEST_CASE("chord_quality_intervals", "[harmony][core]") {
    SECTION("Known qualities return intervals") {
        auto major = chord_quality_intervals("major");
        REQUIRE(major.has_value());
        REQUIRE(major->size() == 3);
        REQUIRE((*major)[0] == 0);
        REQUIRE((*major)[1] == 4);
        REQUIRE((*major)[2] == 7);

        auto minor = chord_quality_intervals("minor");
        REQUIRE(minor.has_value());
        REQUIRE((*minor)[1] == 3);

        auto dom7 = chord_quality_intervals("7");
        REQUIRE(dom7.has_value());
        REQUIRE(dom7->size() == 4);
    }

    SECTION("Unknown quality returns nullopt") {
        auto unknown = chord_quality_intervals("nonexistent");
        REQUIRE_FALSE(unknown.has_value());
    }

    SECTION("Case variations work") {
        auto maj1 = chord_quality_intervals("major");
        auto maj2 = chord_quality_intervals("Major");

        REQUIRE(maj1.has_value());
        REQUIRE(maj2.has_value());
    }
}

TEST_CASE("Roman numerals in transposed keys", "[harmony][core]") {
    SECTION("I chord in G major") {
        auto result = generate_chord_from_numeral("I", 7, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.root == 7); // G
        // G4, B4, D5 = 67, 71, 74
        REQUIRE(chord.notes[0] == 67);
    }

    SECTION("V chord in D major") {
        auto result = generate_chord_from_numeral("V", 2, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());

        auto& chord = *result;
        REQUIRE(chord.root == 9); // A
    }
}

TEST_CASE("Octave parameter", "[harmony][core]") {
    SECTION("Different octaves produce correct MIDI notes") {
        auto oct3 = generate_chord(0, "major", 3);
        auto oct4 = generate_chord(0, "major", 4);
        auto oct5 = generate_chord(0, "major", 5);

        REQUIRE(oct3.has_value());
        REQUIRE(oct4.has_value());
        REQUIRE(oct5.has_value());

        REQUIRE(oct3->notes[0] == 48); // C3
        REQUIRE(oct4->notes[0] == 60); // C4
        REQUIRE(oct5->notes[0] == 72); // C5
    }
}

TEST_CASE("Extended chord qualities (11th, 13th)", "[harmony][core]") {
    SECTION("Dominant 11th chord") {
        auto result = generate_chord(0, "11", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 6);
        // C, E, G, Bb, D, F = 60, 64, 67, 70, 74, 77
        REQUIRE(result->notes[0] == 60);
        REQUIRE(result->notes[1] == 64);
        REQUIRE(result->notes[2] == 67);
        REQUIRE(result->notes[3] == 70);
        REQUIRE(result->notes[4] == 74);
        REQUIRE(result->notes[5] == 77);
    }

    SECTION("Major 11th chord") {
        auto result = generate_chord(0, "maj11", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 6);
        REQUIRE(result->notes[3] == 71); // B4 (major 7th)
    }

    SECTION("Minor 11th chord") {
        auto result = generate_chord(0, "m11", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 6);
        REQUIRE(result->notes[1] == 63); // Eb4 (minor 3rd)
    }

    SECTION("Dominant 13th chord (11th omitted per §5.3)") {
        auto result = generate_chord(0, "13", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 6);
        // C, E, G, Bb, D, A = 60, 64, 67, 70, 74, 81
        REQUIRE(result->notes[0] == 60);
        REQUIRE(result->notes[5] == 81);
    }

    SECTION("Major 13th chord (11th omitted per §5.3)") {
        auto result = generate_chord(0, "maj13", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 6);
        REQUIRE(result->notes[3] == 71); // B (major 7th)
        REQUIRE(result->notes[5] == 81); // A (13th)
    }

    SECTION("Minor 13th chord (11th omitted per §5.3)") {
        auto result = generate_chord(0, "m13", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 6);
        REQUIRE(result->notes[1] == 63); // Eb (minor 3rd)
    }
}

TEST_CASE("Altered extension qualities", "[harmony][core]") {
    SECTION("dom7b9") {
        auto result = generate_chord(0, "dom7b9", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 5);
        // C, E, G, Bb, Db = 60, 64, 67, 70, 73
        REQUIRE(result->notes[4] == 73);
    }

    SECTION("dom7s9") {
        auto result = generate_chord(0, "dom7s9", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 5);
        // C, E, G, Bb, D# = 60, 64, 67, 70, 75
        REQUIRE(result->notes[4] == 75);
    }

    SECTION("dom7s11") {
        auto result = generate_chord(0, "dom7s11", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 5);
        // C, E, G, Bb, F# = 60, 64, 67, 70, 78
        REQUIRE(result->notes[4] == 78);
    }

    SECTION("dom7b13") {
        auto result = generate_chord(0, "dom7b13", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 5);
        // C, E, G, Bb, Ab = 60, 64, 67, 70, 80
        REQUIRE(result->notes[4] == 80);
    }

    SECTION("7alt chord (no P5 per spec)") {
        auto result = generate_chord(0, "7alt", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 7);
        // Altered: C, E, Bb, Db, D#, F#, Ab = 60, 64, 70, 73, 75, 78, 80
        REQUIRE(result->notes[0] == 60);
        REQUIRE(result->notes[1] == 64);
    }

    SECTION("alt alias matches 7alt") {
        auto alt = generate_chord(0, "alt", 4);
        auto alt7 = generate_chord(0, "7alt", 4);
        REQUIRE(alt.has_value());
        REQUIRE(alt7.has_value());
        REQUIRE(alt->notes == alt7->notes);
    }
}

TEST_CASE("Extended chords via numeral", "[harmony][core]") {
    SECTION("V11 in C major") {
        auto result = generate_chord_from_numeral("V11", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 6);
        // G dominant 11: G, B, D, F, A, C
        REQUIRE(result->root == 7);
    }

    SECTION("V13 in C major (11th omitted)") {
        auto result = generate_chord_from_numeral("V13", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 6);
    }

    SECTION("Vb9 in C major") {
        auto result = generate_chord_from_numeral("Vb9", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 5);
    }

    SECTION("Valt in C major (no P5 per spec)") {
        auto result = generate_chord_from_numeral("Valt", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 7);
    }
}

TEST_CASE("New chord qualities (Appendix B)", "[harmony][core]") {
    SECTION("Power chord") {
        auto result = generate_chord(0, "5", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 2);
        REQUIRE(result->notes[0] == 60); // C4
        REQUIRE(result->notes[1] == 67); // G4

        auto alias = generate_chord(0, "power", 4);
        REQUIRE(alias.has_value());
        REQUIRE(alias->notes == result->notes);
    }

    SECTION("Augmented 7th") {
        auto result = generate_chord(0, "aug7", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 4);
        // C, E, G#, Bb = 60, 64, 68, 70
        REQUIRE(result->notes[2] == 68); // G# (augmented 5th)
        REQUIRE(result->notes[3] == 70); // Bb (minor 7th)
    }

    SECTION("Augmented major 7th") {
        auto result = generate_chord(0, "augmaj7", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 4);
        // C, E, G#, B = 60, 64, 68, 71
        REQUIRE(result->notes[2] == 68); // G# (augmented 5th)
        REQUIRE(result->notes[3] == 71); // B (major 7th)
    }

    SECTION("6/9 chord") {
        auto result = generate_chord(0, "69", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 5);
        // C, E, G, A, D = 60, 64, 67, 69, 74
        REQUIRE(result->notes[3] == 69); // A (6th)
        REQUIRE(result->notes[4] == 74); // D (9th)

        auto alias = generate_chord(0, "6/9", 4);
        REQUIRE(alias.has_value());
        REQUIRE(alias->notes == result->notes);
    }

    SECTION("Altered extension aliases") {
        auto b9a = generate_chord(0, "7b9", 4);
        auto b9b = generate_chord(0, "dom7b9", 4);
        REQUIRE(b9a.has_value());
        REQUIRE(b9b.has_value());
        REQUIRE(b9a->notes == b9b->notes);

        auto s9a = generate_chord(0, "7#9", 4);
        auto s9b = generate_chord(0, "dom7s9", 4);
        REQUIRE(s9a.has_value());
        REQUIRE(s9b.has_value());
        REQUIRE(s9a->notes == s9b->notes);

        auto s11a = generate_chord(0, "7#11", 4);
        auto s11b = generate_chord(0, "dom7s11", 4);
        REQUIRE(s11a.has_value());
        REQUIRE(s11b.has_value());
        REQUIRE(s11a->notes == s11b->notes);

        auto b13a = generate_chord(0, "7b13", 4);
        auto b13b = generate_chord(0, "dom7b13", 4);
        REQUIRE(b13a.has_value());
        REQUIRE(b13b.has_value());
        REQUIRE(b13a->notes == b13b->notes);
    }

    SECTION("Add11 chord") {
        auto result = generate_chord(0, "add11", 4);
        REQUIRE(result.has_value());
        REQUIRE(result->notes.size() == 4);
        // C, E, G, F = 60, 64, 67, 77
        REQUIRE(result->notes[3] == 77);
    }
}

TEST_CASE("parse_roman_numeral_full basic", "[harmony][core]") {
    SECTION("Simple degrees") {
        auto r = parse_roman_numeral_full("I");
        REQUIRE(r.has_value());
        REQUIRE(r->degree == 0);
        REQUIRE(r->is_upper == true);
        REQUIRE(r->accidental == 0);
        REQUIRE(r->is_neapolitan == false);
        REQUIRE(r->inversion == FiguredBass::Root);
    }

    SECTION("Lowercase degree") {
        auto r = parse_roman_numeral_full("vi");
        REQUIRE(r.has_value());
        REQUIRE(r->degree == 5);
        REQUIRE(r->is_upper == false);
    }

    SECTION("Quality modifier diminished") {
        auto r = parse_roman_numeral_full("vii°");
        REQUIRE(r.has_value());
        REQUIRE(r->degree == 6);
        REQUIRE(r->quality_mod == "°");
    }

    SECTION("Quality modifier augmented") {
        auto r = parse_roman_numeral_full("III+");
        REQUIRE(r.has_value());
        REQUIRE(r->degree == 2);
        REQUIRE(r->quality_mod == "+");
    }

    SECTION("Extension parsed") {
        auto r = parse_roman_numeral_full("V7");
        REQUIRE(r.has_value());
        REQUIRE(r->degree == 4);
        REQUIRE(r->extension == "7");
    }
}

TEST_CASE("Chromatic alterations (§6.2)", "[harmony][core]") {
    SECTION("bVII parsed correctly") {
        auto r = parse_roman_numeral_full("bVII");
        REQUIRE(r.has_value());
        REQUIRE(r->degree == 6);
        REQUIRE(r->is_upper == true);
        REQUIRE(r->accidental == -1);
    }

    SECTION("#IV parsed correctly") {
        auto r = parse_roman_numeral_full("#IV");
        REQUIRE(r.has_value());
        REQUIRE(r->degree == 3);
        REQUIRE(r->is_upper == true);
        REQUIRE(r->accidental == 1);
    }

    SECTION("bVII chord in C major = Bb major") {
        auto result = generate_chord_from_numeral("bVII", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 10); // Bb
        REQUIRE(result->quality == "major");
        // Bb, D, F = 70, 74, 77
        REQUIRE(result->notes[0] == 70);
        REQUIRE(result->notes[1] == 74);
        REQUIRE(result->notes[2] == 77);
    }

    SECTION("bVI chord in C major = Ab major") {
        auto result = generate_chord_from_numeral("bVI", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 8); // Ab
    }

    SECTION("#IV in C major = F# (pitch class 6)") {
        auto result = generate_chord_from_numeral("#IV", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 6); // F#
    }
}

TEST_CASE("Neapolitan (§6.2)", "[harmony][core]") {
    SECTION("N parsed as bII") {
        auto r = parse_roman_numeral_full("N");
        REQUIRE(r.has_value());
        REQUIRE(r->is_neapolitan == true);
        REQUIRE(r->degree == 1);
        REQUIRE(r->accidental == -1);
        REQUIRE(r->is_upper == true);
    }

    SECTION("N chord in C major = Db major") {
        auto result = generate_chord_from_numeral("N", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 1); // Db
        REQUIRE(result->quality == "major");
    }

    SECTION("N6 = Neapolitan sixth (first inversion)") {
        auto r = parse_roman_numeral_full("N6");
        REQUIRE(r.has_value());
        REQUIRE(r->is_neapolitan == true);
        REQUIRE(r->inversion == FiguredBass::First);
    }

    SECTION("N6 chord is first inversion Db major") {
        auto result = generate_chord_from_numeral("N6", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->inversion == 1);
        // First inversion: F is bass note
        REQUIRE(result->notes[0] % 12 == 5); // F in bass
    }
}

TEST_CASE("Figured bass inversions (§6.2)", "[harmony][core]") {
    SECTION("I6 = first inversion") {
        auto r = parse_roman_numeral_full("I6");
        REQUIRE(r.has_value());
        REQUIRE(r->inversion == FiguredBass::First);
    }

    SECTION("I64 = second inversion") {
        auto r = parse_roman_numeral_full("I64");
        REQUIRE(r.has_value());
        REQUIRE(r->inversion == FiguredBass::Second);
    }

    SECTION("V65 = first inversion seventh") {
        auto r = parse_roman_numeral_full("V65");
        REQUIRE(r.has_value());
        REQUIRE(r->inversion == FiguredBass::First);
        REQUIRE(r->extension == "7");
    }

    SECTION("V43 = second inversion seventh") {
        auto r = parse_roman_numeral_full("V43");
        REQUIRE(r.has_value());
        REQUIRE(r->inversion == FiguredBass::Second);
    }

    SECTION("V42 = third inversion seventh") {
        auto r = parse_roman_numeral_full("V42");
        REQUIRE(r.has_value());
        REQUIRE(r->inversion == FiguredBass::Third);
    }

    SECTION("I6 chord in C major: E in bass") {
        auto result = generate_chord_from_numeral("I6", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->inversion == 1);
        REQUIRE(result->notes[0] % 12 == 4); // E in bass
    }

    SECTION("I64 chord in C major: G in bass") {
        auto result = generate_chord_from_numeral("I64", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->inversion == 2);
        REQUIRE(result->notes[0] % 12 == 7); // G in bass
    }

    SECTION("V42 chord in C major: F in bass (third inv of G7)") {
        auto result = generate_chord_from_numeral("V42", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->inversion == 3);
        // G7 = G, B, D, F. Third inversion: F in bass.
        REQUIRE(result->notes[0] % 12 == 5); // F in bass
    }
}

TEST_CASE("Extended numerals with §6.2 grammar", "[harmony][core]") {
    SECTION("Vmaj7 in C major = G major 7") {
        auto result = generate_chord_from_numeral("Vmaj7", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->root == 7); // G
        REQUIRE(result->quality == "maj7");
    }

    SECTION("imaj7 in minor = minor-major 7") {
        auto r = parse_roman_numeral_full("imaj7");
        REQUIRE(r.has_value());
        REQUIRE(r->is_upper == false);
        REQUIRE(r->extension.find("maj7") != std::string::npos);
    }

    SECTION("iiø7 = half-diminished") {
        auto result = generate_chord_from_numeral("iiø7", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->quality == "m7b5");
    }

    SECTION("III+7 = augmented seventh") {
        auto result = generate_chord_from_numeral("III+7", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->quality == "aug7");
    }

    SECTION("viio as ASCII diminished") {
        auto result = generate_chord_from_numeral("viio", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->quality == "diminished");
    }

    SECTION("viio7 = fully diminished seventh") {
        auto result = generate_chord_from_numeral("viio7", 0, SCALE_MAJOR, 4);
        REQUIRE(result.has_value());
        REQUIRE(result->quality == "dim7");
    }
}

TEST_CASE("Error handling", "[harmony][core]") {
    SECTION("Invalid numeral returns error") {
        auto result = generate_chord_from_numeral("X", 0, SCALE_MAJOR, 4);
        REQUIRE_FALSE(result.has_value());
    }

    SECTION("Empty numeral returns error") {
        auto result = generate_chord_from_numeral("", 0, SCALE_MAJOR, 4);
        REQUIRE_FALSE(result.has_value());
    }
}

// =============================================================================
// §16.1.5 Chord Recognition Round-Trip
// =============================================================================

TEST_CASE("recognize_chord (§16.1.5)", "[harmony][core]") {
    SECTION("Major triad: {0,4,7} → root=0, quality=major") {
        PitchClassSet pcs = {0, 4, 7};
        auto result = recognize_chord(pcs);
        REQUIRE(result.has_value());
        REQUIRE(result->first == 0);
        REQUIRE(result->second == "major");
    }

    SECTION("Minor triad: {0,3,7} → root=0, quality=minor") {
        PitchClassSet pcs = {0, 3, 7};
        auto result = recognize_chord(pcs);
        REQUIRE(result.has_value());
        REQUIRE(result->first == 0);
        REQUIRE(result->second == "minor");
    }

    SECTION("Transposed chord: G major {7,11,2}") {
        PitchClassSet pcs = {7, 11, 2};
        auto result = recognize_chord(pcs);
        REQUIRE(result.has_value());
        REQUIRE(result->first == 7);
        REQUIRE(result->second == "major");
    }

    SECTION("Dominant 7th: {0,4,7,10}") {
        PitchClassSet pcs = {0, 4, 7, 10};
        auto result = recognize_chord(pcs);
        REQUIRE(result.has_value());
        REQUIRE(result->first == 0);
        REQUIRE(result->second == "7");
    }

    SECTION("Diminished 7th: {0,3,6,9} — symmetric, any root valid") {
        PitchClassSet pcs = {0, 3, 6, 9};
        auto result = recognize_chord(pcs);
        REQUIRE(result.has_value());
        REQUIRE(result->second == "dim7");
        // Root can be any of {0, 3, 6, 9} — all are valid
        REQUIRE(
            (result->first == 0 || result->first == 3 || result->first == 6 || result->first == 9));
    }

    SECTION("Round-trip: generate → extract PCS → recognize") {
        // Generate a chord, extract its PCS, recognize it
        auto chord = generate_chord(0, "major", 4);
        REQUIRE(chord.has_value());

        PitchClassSet pcs;
        for (auto note : chord->notes) {
            pcs.insert(PitchClass::wrapped(note));
        }

        auto recognized = recognize_chord(pcs);
        REQUIRE(recognized.has_value());
        REQUIRE(recognized->first == 0);
        REQUIRE(recognized->second == "major");
    }

    SECTION("Round-trip for multiple qualities") {
        // Note: augmented and dim7 excluded — symmetric PCS, root is ambiguous.
        struct Case {
            PitchClass root;
            std::string_view quality;
        };
        Case cases[] = {
            {0, "major"},
            {7, "minor"},
            {5, "diminished"},
            {2, "7"},
            {9, "maj7"},
            {11, "m7"},
        };
        for (const auto& c : cases) {
            auto chord = generate_chord(c.root, c.quality, 4);
            REQUIRE(chord.has_value());

            PitchClassSet pcs;
            for (auto note : chord->notes) {
                pcs.insert(PitchClass::wrapped(note));
            }

            auto recognized = recognize_chord(pcs);
            REQUIRE(recognized.has_value());
            REQUIRE(recognized->first == c.root);
            REQUIRE(recognized->second == c.quality);
        }
    }
}

// =============================================================================
// §16.1.6 Roman Numeral Round-Trip
// =============================================================================

TEST_CASE("chord_to_numeral (§16.1.6)", "[harmony][core]") {
    SECTION("I in C major") {
        auto result = chord_to_numeral(0, "major", 0, SCALE_MAJOR);
        REQUIRE(result.has_value());
        REQUIRE(*result == "I");
    }

    SECTION("V in C major") {
        auto result = chord_to_numeral(7, "major", 0, SCALE_MAJOR);
        REQUIRE(result.has_value());
        REQUIRE(*result == "V");
    }

    SECTION("ii in C major") {
        auto result = chord_to_numeral(2, "minor", 0, SCALE_MAJOR);
        REQUIRE(result.has_value());
        REQUIRE(*result == "ii");
    }

    SECTION("V7 in C major") {
        auto result = chord_to_numeral(7, "7", 0, SCALE_MAJOR);
        REQUIRE(result.has_value());
        REQUIRE(*result == "V7");
    }

    SECTION("IV in G major") {
        // G major: key_root=7, IV = C (root=0)
        auto result = chord_to_numeral(0, "major", 7, SCALE_MAJOR);
        REQUIRE(result.has_value());
        REQUIRE(*result == "IV");
    }

    SECTION("bVII in C major") {
        // Bb major in C: root=10, not diatonic, closest is VII (11) → b
        auto result = chord_to_numeral(10, "major", 0, SCALE_MAJOR);
        REQUIRE(result.has_value());
        REQUIRE(*result == "bVII");
    }
}

// =============================================================================
// §16.1.5 Comprehensive chord recognition round-trip (all 12 roots)
// =============================================================================

TEST_CASE("chord recognition round-trip all roots (§16.1.5)", "[harmony][core]") {
    // Unambiguous qualities: exclude augmented (symmetric, root ambiguous),
    // dim7 (symmetric), 6/m6 (enharmonic with m7/mM7 of different root),
    // sus2/sus4 (Csus4 PCS == Fsus2 PCS — inversional ambiguity)
    std::string_view qualities[] = {
        "major", "minor",   "diminished", "7",     "maj7", "m7",   "m7b5", "mM7",  "5",
        "aug7",  "augmaj7", "add9",       "add11", "69",   "9",    "maj9", "m9",   "11",
        "maj11", "13",      "m13",        "7b9",   "7#9",  "7#11", "7b13", "7alt",
    };

    for (auto quality : qualities) {
        for (int root_val = 0; root_val < 12; ++root_val) {
            PitchClass root = PitchClass::wrapped(root_val);
            auto chord = generate_chord(root, quality, 4);
            REQUIRE(chord.has_value());

            PitchClassSet pcs;
            for (auto note : chord->notes) {
                pcs.insert(PitchClass::wrapped(note));
            }

            auto recognized = recognize_chord(pcs);
            REQUIRE(recognized.has_value());
            REQUIRE(recognized->first == root);
            REQUIRE(recognized->second == quality);
        }
    }
}

// =============================================================================
// Audit remediation: is_minor casing and accidental spelling
// =============================================================================

TEST_CASE("chord_to_numeral in minor keys", "[harmony][core]") {
    // A minor (key_root = 9, natural minor scale). Casing follows the chord's
    // quality; the raised leading tone is read as the seventh degree without
    // an accidental (Kostka-Payne vii°, V), the subtonic as VII. The previous
    // version of this test passed G major (VII) as "V" by substring search.
    CHECK(chord_to_numeral(4, "major", 9, SCALE_MINOR, true) == "V");
    CHECK(chord_to_numeral(4, "minor", 9, SCALE_MINOR, true) == "v");
    CHECK(chord_to_numeral(8, "diminished", 9, SCALE_MINOR, true) == "vii°");
    CHECK(chord_to_numeral(7, "major", 9, SCALE_MINOR, true) == "VII");
    CHECK(chord_to_numeral(10, "major", 9, SCALE_MINOR, true) == "bII");
    CHECK(chord_to_numeral(6, "diminished", 9, SCALE_MINOR, true) == "#vi°");
}

TEST_CASE("chord_to_numeral spells mixture chords with flats", "[harmony][core]") {
    // Intervals 1, 3, 8 and 10 above the tonic of a major key are the
    // lowered degrees of the parallel minor (and the Neapolitan).
    CHECK(chord_to_numeral(1, "major", 0, SCALE_MAJOR) == "bII");
    CHECK(chord_to_numeral(3, "major", 0, SCALE_MAJOR) == "bIII");
    CHECK(chord_to_numeral(8, "major", 0, SCALE_MAJOR) == "bVI");
    CHECK(chord_to_numeral(10, "major", 0, SCALE_MAJOR) == "bVII");
    CHECK(chord_to_numeral(3, "minor", 0, SCALE_MAJOR) == "biii");
    // C major in E major lies eight semitones above the tonic.
    CHECK(chord_to_numeral(0, "major", 4, SCALE_MAJOR) == "bVI");
}

TEST_CASE("Chromatic numerals round-trip through the parser", "[harmony][core]") {
    for (const char* numeral : {"bII", "bIII", "biii", "bVI", "bVII", "#IV", "#iv°"}) {
        INFO(numeral);
        auto parsed = parse_roman_numeral_full(numeral);
        REQUIRE(parsed.has_value());
        CHECK(parsed->extension.empty());
        auto chord = generate_chord_from_numeral(numeral, 0, SCALE_MAJOR, 4);
        REQUIRE(chord.has_value());
        auto back = chord_to_numeral(chord->root, chord->quality, 0, SCALE_MAJOR);
        CHECK(back == std::string(numeral));
    }
}

namespace {

PitchClassSet voiced_pitch_classes(const ChordVoicing& chord) {
    PitchClassSet pcs;
    for (auto note : chord.notes)
        pcs.insert(PitchClass::wrapped(note));
    return pcs;
}

} // namespace

// An applied numeral X/Y realises X in the key of Y. Expected chords from
// Kostka-Payne: V/V in C is D major, V7/V is D7, vii°7/V is F#°7, vii°7/ii
// is C#°7, V/ii is A major, V7/IV is C7; V/V/V (V of D) is A major.
TEST_CASE("generate_chord_from_numeral realises applied chords", "[harmony][core]") {
    struct Case {
        const char* numeral;
        PitchClass root;
        PitchClassSet pcs;
    };
    const Case cases[] = {
        {"V/V", 2, {2, 6, 9}},
        {"V7/V", 2, {2, 6, 9, 0}},
        {"vii°7/V", 6, {6, 9, 0, 3}},
        {"viio7/ii", 1, {1, 4, 7, 10}},
        {"V/ii", 9, {9, 1, 4}},
        {"V7/IV", 0, {0, 4, 7, 10}},
        {"V/V/V", 9, {9, 1, 4}},
        {"V/bVI", 3, {3, 7, 10}},
    };
    for (const auto& c : cases) {
        INFO(c.numeral);
        auto chord = generate_chord_from_numeral(c.numeral, 0, SCALE_MAJOR, 4);
        REQUIRE(chord.has_value());
        CHECK(chord->root == c.root);
        CHECK(voiced_pitch_classes(*chord) == c.pcs);
    }

    SECTION("An applied chord keeps its own inversion") {
        auto chord = generate_chord_from_numeral("V65/V", 0, SCALE_MAJOR, 4);
        REQUIRE(chord.has_value());
        CHECK(chord->root == 2);
        CHECK(chord->inversion == 1);
        CHECK(chord->notes.front() % 12 == 6); // F# in the bass
    }
}

TEST_CASE("Unrecognised numeral suffixes are errors", "[harmony][core]") {
    // "It+6" (Italian sixth) is not in the grammar; it was read as I6.
    for (const char* numeral :
         {"It+6", "Ger+6", "IM7", "Vsus", "V/", "/V", "V/X", "Nx", "V7/V7", "V/vii°"}) {
        INFO(numeral);
        CHECK_FALSE(generate_chord_from_numeral(numeral, 0, SCALE_MAJOR, 4).has_value());
    }
}

TEST_CASE("chord_to_numeral labels F# in C major as #IV not bV", "[harmony][core]") {
    // F# (pitch class 6) in C major: the tritone between IV and V.
    // Conventionally #IV is preferred over bV.
    auto result = chord_to_numeral(6, "major", 0, SCALE_MAJOR);
    REQUIRE(result.has_value());
    CHECK(*result == "#IV");
}

TEST_CASE("Every writable numeral suffix round-trips with its intervals", "[harmony][core]") {
    const std::pair<const char*, std::vector<int>> cases[] = {
        {"V", {0, 4, 7}},
        {"v", {0, 3, 7}},
        {"vii°", {0, 3, 6}},
        {"vii°7", {0, 3, 6, 9}},
        {"viiø7", {0, 3, 6, 10}},
        {"V+", {0, 4, 8}},
        {"V+7", {0, 4, 8, 10}},
        {"I+maj7", {0, 4, 8, 11}},
        {"V7", {0, 4, 7, 10}},
        {"Imaj7", {0, 4, 7, 11}},
        {"ii7", {0, 3, 7, 10}},
        {"imaj7", {0, 3, 7, 11}},
        {"V9", {0, 4, 7, 10, 14}},
        {"ii9", {0, 3, 7, 10, 14}},
        {"IVmaj9", {0, 4, 7, 11, 14}},
        {"V11", {0, 4, 7, 10, 14, 17}},
        {"ii11", {0, 3, 7, 10, 14, 17}},
        {"IVmaj11", {0, 4, 7, 11, 14, 17}},
        {"V13", {0, 4, 7, 10, 14, 21}},
        {"ii13", {0, 3, 7, 10, 14, 21}},
        {"IVmaj13", {0, 4, 7, 11, 14, 21}},
        {"V7b9", {0, 4, 7, 10, 13}},
        {"V7#9", {0, 4, 7, 10, 15}},
        {"V7#11", {0, 4, 7, 10, 18}},
        {"V7b13", {0, 4, 7, 10, 20}},
        {"V7alt", {0, 4, 10, 13, 15, 18, 20}},
    };
    for (const auto& [numeral, intervals] : cases) {
        INFO(numeral);
        const auto chord = generate_chord_from_numeral(numeral, 0, SCALE_MAJOR, 3);
        REQUIRE(chord.has_value());
        std::vector<int> actual;
        for (auto note : chord->notes)
            actual.push_back(static_cast<int>(note) - static_cast<int>(chord->notes.front()));
        CHECK(actual == intervals);
        CHECK(chord_to_numeral(chord->root, chord->quality, 0, SCALE_MAJOR) ==
              std::string(numeral));
    }
    // No suffix exists for these; the degree and the third's case remain.
    CHECK(chord_to_numeral(7, "sus4", 0, SCALE_MAJOR) == "V");
    CHECK(chord_to_numeral(0, "add9", 0, SCALE_MAJOR) == "I");
    CHECK(chord_to_numeral(2, "m6", 0, SCALE_MAJOR) == "ii");
    CHECK_FALSE(chord_to_numeral(7, "unregistered", 0, SCALE_MAJOR).has_value());
}

TEST_CASE("Numerals that name no registered quality are refused", "[harmony][core]") {
    for (const char* numeral : {"vii°9",
                                "viiø9",
                                "V+9",
                                "vii°maj7",
                                "viiømaj7",
                                "v7b9",
                                "v7alt",
                                "imaj9",
                                "Iv",
                                "iV",
                                "vI"}) {
        INFO(numeral);
        CHECK_FALSE(generate_chord_from_numeral(numeral, 0, SCALE_MAJOR, 4).has_value());
    }
}

TEST_CASE("figures alone turn a triad, and only the seventh figures add a seventh",
          "[harmony][core]") {
    const auto notes = [](std::string_view numeral) {
        return generate_chord_from_numeral(numeral, 0, SCALE_MAJOR, 4).value().notes;
    };
    CHECK(notes("I") == std::vector<MidiNote>{60, 64, 67});
    CHECK(notes("I6") == std::vector<MidiNote>{64, 67, 72});
    CHECK(notes("I64") == std::vector<MidiNote>{67, 72, 76});
    CHECK(notes("V65") == std::vector<MidiNote>{71, 74, 77, 79});
    CHECK(notes("V43") == std::vector<MidiNote>{74, 77, 79, 83});
    CHECK(notes("V42") == std::vector<MidiNote>{77, 79, 83, 86});
}

TEST_CASE("accidental signs and their ASCII forms name the same degrees", "[harmony][core]") {
    const auto notes = [](std::string_view numeral) {
        return generate_chord_from_numeral(numeral, 0, SCALE_MAJOR, 4).value().notes;
    };
    CHECK(notes("\u266DVII") == std::vector<MidiNote>{70, 74, 77});
    CHECK(notes("bVII") == std::vector<MidiNote>{70, 74, 77});
    CHECK(notes("\u266FIV") == std::vector<MidiNote>{66, 70, 73});
    CHECK(notes("#IV") == std::vector<MidiNote>{66, 70, 73});
}

TEST_CASE("every Appendix B name and symbol gives its tabulated intervals", "[harmony][core]") {
    // Pitch classes above the root, in the order of the table
    struct Row {
        std::vector<std::string_view> names;
        std::vector<int> classes;
    };
    const std::vector<Row> rows{
        {{"major", "M", "maj"}, {0, 4, 7}},
        {{"minor", "m", "min"}, {0, 3, 7}},
        {{"diminished", "\u00B0", "dim"}, {0, 3, 6}},
        {{"augmented", "+", "aug"}, {0, 4, 8}},
        {{"sus2"}, {0, 2, 7}},
        {{"sus4"}, {0, 5, 7}},
        {{"power", "5"}, {0, 7}},
        {{"7"}, {0, 4, 7, 10}},
        {{"maj7", "M7", "\u03947"}, {0, 4, 7, 11}},
        {{"m7", "min7", "-7"}, {0, 3, 7, 10}},
        {{"half-diminished", "\u00F87", "m7\u266D5"}, {0, 3, 6, 10}},
        {{"\u00B07", "dim7"}, {0, 3, 6, 9}},
        {{"m(maj7)", "m\u03947"}, {0, 3, 7, 11}},
        {{"+maj7", "+\u03947"}, {0, 4, 8, 11}},
        {{"+7", "aug7"}, {0, 4, 8, 10}},
        {{"9"}, {0, 4, 7, 10, 2}},
        {{"maj9"}, {0, 4, 7, 11, 2}},
        {{"m9"}, {0, 3, 7, 10, 2}},
        {{"7\u266D9"}, {0, 4, 7, 10, 1}},
        {{"7\u266F9"}, {0, 4, 7, 10, 3}},
        {{"11"}, {0, 4, 7, 10, 2, 5}},
        {{"m11"}, {0, 3, 7, 10, 2, 5}},
        {{"maj11"}, {0, 4, 7, 11, 2, 5}},
        {{"7\u266F11"}, {0, 4, 7, 10, 6}},
        {{"13"}, {0, 4, 7, 10, 2, 9}},
        {{"maj13"}, {0, 4, 7, 11, 2, 9}},
        {{"m13"}, {0, 3, 7, 10, 2, 9}},
        {{"7\u266D13"}, {0, 4, 7, 10, 8}},
        {{"add9"}, {0, 4, 7, 2}},
        {{"add11"}, {0, 4, 7, 5}},
        {{"6"}, {0, 4, 7, 9}},
        {{"m6"}, {0, 3, 7, 9}},
        {{"6/9"}, {0, 4, 7, 9, 2}},
        {{"7alt"}, {0, 4, 10, 1, 3, 6, 8}},
    };
    CHECK(rows.size() == 34);
    for (const auto& row : rows) {
        for (const auto name : row.names) {
            CAPTURE(name);
            const auto intervals = chord_quality_intervals(name);
            REQUIRE(intervals.has_value());
            std::vector<int> classes;
            for (const auto interval : *intervals)
                classes.push_back(static_cast<int>(interval) % 12);
            CHECK(classes == row.classes);
        }
    }
    // Capital M is major, so an unlisted M9 or M6 is not read as the minor chord.
    CHECK_FALSE(chord_quality_intervals("M9").has_value());
    CHECK_FALSE(chord_quality_intervals("M6").has_value());
    CHECK(chord_quality_intervals("Maj7") == chord_quality_intervals("maj7"));
}
