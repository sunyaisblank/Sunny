/**
 * @file musicxml_timeline_test.cpp
 * @brief MusicXML ingestion of the timeline of real scores
 *
 * Expected positions, lengths and counts follow the MusicXML 4.0 element
 * definitions: duration is counted in divisions per quarter note, backup and
 * forward move the cursor, chord members do not, grace notes have no duration,
 * cue notes are silent, and mode is optional within key.
 */

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <regex>
#include <string>
#include <sunny/core/corpus/analysis.hpp>
#include <sunny/core/score/midi_compiler.hpp>
#include <sunny/core/score/mutations.hpp>
#include <sunny/core/score/serialization.hpp>
#include <sunny/core/score/time.hpp>
#include <sunny/core/score/validation.hpp>
#include <sunny/infrastructure/corpus/ingestion.hpp>
#include <sunny/infrastructure/formats/ableton_score.hpp>
#include <sunny/infrastructure/formats/musicxml.hpp>
#include <sunny/infrastructure/formats/score_to_lilypond.hpp>
#include <sunny/infrastructure/formats/score_to_musicxml.hpp>
#include <sunny/infrastructure/mcp/corpus_tools.hpp>
#include <sunny/infrastructure/mcp/server.hpp>

using namespace sunny::core;
using namespace sunny::infrastructure;
using namespace sunny::infrastructure::formats;
using namespace sunny::infrastructure::corpus;

namespace {

std::string score_xml(const std::string& parts, int part_count = 1) {
    std::string list;
    for (int i = 1; i <= part_count; ++i)
        list += "<score-part id=\"P" + std::to_string(i) +
                "\"><part-name>Part</part-name>"
                "</score-part>";
    return "<score-partwise version=\"4.0\"><part-list>" + list + "</part-list>" + parts +
           "</score-partwise>";
}

std::string part(const std::string& measures, int number = 1) {
    return "<part id=\"P" + std::to_string(number) + "\">" + measures + "</part>";
}

std::string measure(const std::string& label, const std::string& content) {
    return "<measure number=\"" + label + "\">" + content + "</measure>";
}

/// Opening attributes in 4/4 with `divisions` per quarter note.
std::string opening(int divisions = 1,
                    const std::string& extra = "",
                    const std::string& key = "<fifths>0</fifths><mode>major</mode>") {
    return "<attributes><divisions>" + std::to_string(divisions) + "</divisions><key>" + key +
           "</key><time><beats>4</beats><beat-type>4</beat-type></time>" + extra + "</attributes>";
}

std::string note(const std::string& step,
                 int duration,
                 const std::string& extra = "",
                 int voice = 1,
                 int octave = 4,
                 const std::string& lead = "") {
    return "<note>" + lead + "<pitch><step>" + step + "</step><octave>" + std::to_string(octave) +
           "</octave></pitch><duration>" + std::to_string(duration) + "</duration><voice>" +
           std::to_string(voice) + "</voice>" + extra + "</note>";
}

std::string backup(int duration) {
    return "<backup><duration>" + std::to_string(duration) + "</duration></backup>";
}

std::string forward(int duration) {
    return "<forward><duration>" + std::to_string(duration) + "</duration></forward>";
}

IngestedWork ingest(const std::string& xml) {
    MusicXmlDiagnostic diagnostic;
    auto work = ingest_musicxml(xml, IngestedWorkId{1}, IngestionOptions{}, &diagnostic);
    INFO(diagnostic.reason << " part " << diagnostic.part << " measure " << diagnostic.measure);
    REQUIRE(work.has_value());
    REQUIRE(work->score.has_value());
    CHECK(is_compilable(*work->score));
    return std::move(*work);
}

MusicXmlDiagnostic refusal(const std::string& xml) {
    MusicXmlDiagnostic diagnostic;
    const auto work = ingest_musicxml(xml, IngestedWorkId{1}, IngestionOptions{}, &diagnostic);
    REQUIRE_FALSE(work.has_value());
    CHECK(work.error() == ErrorCode::IngestionFailed);
    return diagnostic;
}

const ManualCorrection* correction(const IngestedWork& work, const std::string& field) {
    const auto& all = work.ingestion_confidence.manual_corrections;
    const auto found = std::ranges::find(all, field, &ManualCorrection::field);
    return found == all.end() ? nullptr : &*found;
}

/// The count a correction opens with, or zero where there is none.
int lost(const IngestedWork& work, const std::string& field) {
    const auto* found = correction(work, field);
    return found ? std::stoi(found->description) : 0;
}

struct Sounding {
    int voice;
    std::uint32_t bar;
    Beat offset;
    Beat duration;
    Beat absolute;
    std::size_t notes;
};

std::vector<Sounding> sounding(const Score& score, std::size_t part_index = 0) {
    std::vector<Sounding> result;
    for (const auto& bar : score.parts.at(part_index).measures)
        for (const auto& voice : bar.voices)
            for (const auto& event : voice.events) {
                const auto* group = event.as_note_group();
                if (!group) continue;
                const auto absolute =
                    score_time_to_absolute_beat({bar.bar_number, event.offset}, score.time_map);
                REQUIRE(absolute.has_value());
                result.push_back({voice.voice_index,
                                  bar.bar_number,
                                  event.offset,
                                  group->duration,
                                  *absolute,
                                  group->notes.size()});
            }
    return result;
}

const Voice& voice_of(const Score& score, std::uint32_t bar, int index) {
    const auto& voices = score.parts.at(0).measures.at(bar - 1).voices;
    const auto found = std::ranges::find(voices, index, &Voice::voice_index);
    REQUIRE(found != voices.end());
    return *found;
}

} // namespace

TEST_CASE("MusicXML refusal names the reason, part, measure and element",
          "[corpus-ir][ingestion][musicxml][diagnostics]") {
    const auto unpitched = "<note><unpitched/><duration>4</duration></note>";
    const auto found = refusal(score_xml(part(measure("1", opening() + note("C", 4))) +
                                             part(measure("X7", opening() + unpitched), 2),
                                         2));
    CHECK(found.reason == "unpitched note");
    CHECK(found.part == "P2");
    CHECK(found.measure == "X7");
    CHECK(found.element == "unpitched");

    const auto overlap = refusal(
        score_xml(part(measure("12", opening() + note("C", 4) + backup(2) + note("E", 1)))));
    CHECK(overlap.reason == "notes overlap in voice 1");
    CHECK(overlap.part == "P1");
    CHECK(overlap.measure == "12");

    const auto metres = refusal(
        score_xml(part(measure("1", opening() + note("C", 4))) +
                      part(measure("1",
                                   "<attributes><divisions>1</divisions><time><beats>3</beats>"
                                   "<beat-type>4</beat-type></time></attributes>" +
                                       note("C", 3)),
                           2),
                  2));
    CHECK(metres.reason == "parts differ in time signature and in the length of the bar, and the "
                           "source states no ratio between their note values");
    CHECK(metres.part == "P2");
    CHECK(metres.measure == "1");
    CHECK(metres.element == "time");
}

TEST_CASE("MCP reports where a MusicXML score was refused",
          "[mcp][corpus][ingestion][diagnostics]") {
    auto session = std::make_shared<CorpusSession>();
    McpServer server;
    register_corpus_tools(server, session);
    const auto call = [&](const char* tool, const nlohmann::json& arguments) {
        const nlohmann::json request{{"jsonrpc", "2.0"},
                                     {"id", 1},
                                     {"method", "tools/call"},
                                     {"params", {{"name", tool}, {"arguments", arguments}}}};
        const auto response = server.process_request(request);
        return nlohmann::json::parse(
            response.at("result").at("content").at(0).at("text").get<std::string>());
    };
    const auto composer = call("create_composer_profile", {{"name", "Composer"}});
    const auto reply =
        call("ingest_musicxml",
             {{"composer_id", composer.at("composer_id")},
              {"title", "Refused"},
              {"musicxml",
               score_xml(part(
                   measure("9", opening() + "<note><unpitched/><duration>4</duration></note>")))}});
    CHECK(reply.at("message").get<std::string>().ends_with(
        "unpitched note (part P1, measure 9, element unpitched)"));
    CHECK(reply.at("part") == "P1");
    CHECK(reply.at("measure") == "9");
    CHECK(reply.at("element") == "unpitched");
    CHECK(session->corpus.works.empty());
}

TEST_CASE("A MusicXML key without a mode is estimated and recorded as an estimate",
          "[corpus-ir][ingestion][musicxml][key]") {
    // No sharps or flats, around the A minor triad.
    const auto minor_bar =
        note("A", 1) + note("C", 1, "", 1, 5) + note("E", 1, "", 1, 5) + note("A", 1);
    const auto work = ingest(score_xml(part(
        measure("1", opening(1, "", "<fifths>0</fifths>") + minor_bar) + measure("2", minor_bar))));
    const auto& key = work.score->key_map.at(0).key;
    CHECK(key.mode.name == "minor");
    CHECK(key.root == SpelledPitch{5, 0, 4});
    CHECK(key.accidentals == 0);
    CHECK(work.ingestion_confidence.key_confidence < 1.0F);
    CHECK(lost(work, "musicxml.key_mode") == 1);
    CHECK(correction(work, "musicxml.key_mode")->description.find("estimate") != std::string::npos);

    const auto major_bar = note("C", 1) + note("E", 1) + note("G", 1) + note("C", 1, "", 1, 5);
    const auto major =
        ingest(score_xml(part(measure("1", opening(1, "", "<fifths>0</fifths>") + major_bar))));
    CHECK(major.score->key_map.at(0).key.mode.name == "major");
    CHECK(major.score->key_map.at(0).key.root == SpelledPitch{0, 0, 4});

    // A stated mode is read, whatever the notes suggest.
    const auto stated = ingest(score_xml(part(measure("1", opening() + minor_bar))));
    CHECK(stated.score->key_map.at(0).key.mode.name == "major");
    CHECK(stated.ingestion_confidence.key_confidence == 1.0F);
    CHECK(correction(stated, "musicxml.key_mode") == nullptr);
}

TEST_CASE("MusicXML backup, forward and chord place notes on the timeline",
          "[corpus-ir][ingestion][musicxml][timeline]") {
    // Two divisions per quarter note.
    const auto work = ingest(score_xml(part(measure(
        "1",
        opening(2) + note("C", 2) + "<forward><duration>6</duration></forward>" + backup(8) +
            note("E", 2, "", 2) + backup(2) + forward(2) + note("G", 2, "", 3) +
            note("B", 2, "<tie type=\"start\"/>", 3, 4, "<chord/>") + note("D", 4, "", 3)))));
    const auto notes = sounding(*work.score);
    REQUIRE(notes.size() == 4);
    CHECK(notes[0].offset == Beat::zero()); // voice 1
    CHECK(notes[1].offset == Beat::zero()); // voice 2, after backup
    CHECK(notes[2].offset == Beat{1, 4});   // voice 3, after forward
    CHECK(notes[2].notes == 2);             // the chord member did not move the cursor
    CHECK(notes[3].offset == Beat{1, 2});
    CHECK(notes[3].duration == Beat{1, 2});
    // What forward skipped is silent and unprinted.
    const auto& upper = voice_of(*work.score, 1, 2);
    REQUIRE(upper.events.size() == 3);
    REQUIRE(upper.events[0].as_rest());
    CHECK_FALSE(upper.events[0].as_rest()->visible);
    CHECK(upper.events[0].duration() == Beat{1, 4});
}

TEST_CASE("MusicXML divisions apply from where they are declared",
          "[corpus-ir][ingestion][musicxml][timeline]") {
    const auto work = ingest(
        score_xml(part(measure("1", opening(1) + note("C", 4)) +
                       measure("2",
                               note("D", 2) + "<attributes><divisions>8</divisions></attributes>" +
                                   note("E", 16)))));
    const auto notes = sounding(*work.score);
    REQUIRE(notes.size() == 3);
    CHECK(notes[2].offset == Beat{1, 2});
    CHECK(notes[2].duration == Beat{1, 2});
}

TEST_CASE("MusicXML staves and clefs come from the file",
          "[corpus-ir][ingestion][musicxml][staves]") {
    const std::string clefs =
        "<staves>2</staves><clef number=\"1\"><sign>G</sign><line>2</line></clef>"
        "<clef number=\"2\"><sign>F</sign><line>4</line></clef>";
    const auto upper = note("C", 4, "<staff>1</staff>", 1, 5);
    const auto lower = note("C", 4, "<staff>2</staff>", 5, 3);
    const auto work =
        ingest(score_xml(part(measure("1", opening(1, clefs) + upper + backup(4) + lower))));
    const auto& definition = work.score->parts.at(0).definition;
    CHECK(definition.staff_count == 2);
    CHECK(definition.staff_clefs == std::vector<Clef>{Clef::Treble, Clef::Bass});
    CHECK(voice_of(*work.score, 1, 0).staff_index == 0);
    CHECK(voice_of(*work.score, 1, 4).staff_index == 1);

    // One voice, three events: two on the lower staff, which is its home.
    const auto crossing = ingest(score_xml(part(measure(
        "1",
        opening(1, clefs) + note("C", 1, "<staff>1</staff>") + note("D", 1, "<staff>2</staff>") +
            note("E", 2, "<staff>2</staff>") +
            "<attributes><clef number=\"2\"><sign>G</sign><line>2</line></clef></attributes>"))));
    const auto& voice = voice_of(*crossing.score, 1, 0);
    CHECK(voice.staff_index == 1);
    // The clef change at the end of the only bar has nowhere to apply.
    REQUIRE(voice.events.size() == 3);
    CHECK(lost(crossing, "musicxml.clef_changes") == 1);
    CHECK(event_staff(voice, voice.events[0]) == 0);
    CHECK(event_staff(voice, voice.events[1]) == 1);
    CHECK_FALSE(voice.events[1].staff_index.has_value());

    const auto restored = score_from_json(score_to_json(*crossing.score));
    REQUIRE(restored);
    CHECK(voice_of(*restored, 1, 0).events[0].staff_index == std::uint8_t{0});

    // MusicXML carries each note's staff out and back.
    const auto written = compile_score_to_musicxml(*crossing.score);
    REQUIRE(written);
    const auto again = ingest(written->xml);
    const auto& read = voice_of(*again.score, 1, 0);
    CHECK(event_staff(read, read.events.at(0)) == 0);
    CHECK(event_staff(read, read.events.at(1)) == 1);
    const auto engraving = compile_score_to_lilypond(*crossing.score);
    REQUIRE(engraving);
    CHECK(engraving->ly.find("\\change Staff") != std::string::npos);
}

TEST_CASE("A MusicXML pickup keeps its label and length",
          "[corpus-ir][ingestion][musicxml][bars]") {
    const auto xml =
        score_xml(part("<measure number=\"0\" implicit=\"yes\">" + opening() + note("G", 1) +
                       "</measure>" + measure("1", note("C", 4)) + measure("X1", note("D", 4))));
    const auto work = ingest(xml);
    const auto& score = *work.score;
    CHECK(score.metadata.total_bars == 3);
    const auto notes = sounding(score);
    REQUIRE(notes.size() == 3);
    CHECK(notes[1].absolute == Beat{1, 4});
    CHECK(notes[2].absolute == Beat{5, 4});
    REQUIRE(score.time_map.bars.size() == 3);
    CHECK(score.time_map.bars[0] == BarEntry{1, "0", Beat{1, 4}, true});
    CHECK(score.time_map.bars[1] == BarEntry{2, "1", std::nullopt, false});
    CHECK(score.time_map.bars[2] == BarEntry{3, "X1", std::nullopt, false});

    const auto restored = score_from_json(score_to_json(score));
    REQUIRE(restored);
    CHECK(restored->time_map.bars == score.time_map.bars);

    // LilyPond is told how long the pickup is, then that bars are whole again.
    const auto engraving = compile_score_to_lilypond(score);
    REQUIRE(engraving);
    CHECK(engraving->ly.find("Timing.measureLength = #(ly:make-moment 1/4)") != std::string::npos);
    CHECK(engraving->ly.find("Timing.measureLength = #(ly:make-moment 1/1)") != std::string::npos);

    // MIDI times are exact, and its bar lines are reported as not following.
    const auto midi = compile_to_midi(score);
    REQUIRE(midi);
    REQUIRE(midi->midi.notes.size() == 3);
    CHECK(midi->midi.notes[2].tick == 480 * 5);
    CHECK(std::ranges::any_of(midi->report.diagnostics, [](const auto& diagnostic) {
        return diagnostic.message.find("1 bar(s) differ in length") != std::string::npos;
    }));

    // Writing the Score out and reading it again keeps labels and positions.
    const auto written = compile_score_to_musicxml(score);
    REQUIRE(written.has_value());
    CHECK(written->xml.find("number=\"0\" implicit=\"yes\"") != std::string::npos);
    const auto again = ingest(written->xml);
    CHECK(again.score->time_map.bars == score.time_map.bars);
    REQUIRE(sounding(*again.score).size() == 3);
    CHECK(sounding(*again.score)[2].absolute == Beat{5, 4});
}

TEST_CASE("Editing bars carries each exceptional bar with its music",
          "[corpus-ir][ingestion][musicxml][bars]") {
    auto work = ingest(score_xml(part("<measure number=\"0\">" + opening() + note("G", 1) +
                                      "</measure>" + measure("1", "") + measure("X1", ""))));
    auto& score = *work.score;

    REQUIRE(insert_measures(score, 1, 2));
    REQUIRE(score.time_map.bars.size() == 3);
    CHECK(score.time_map.bars[0] == BarEntry{1, "0", Beat{1, 4}, true});
    CHECK(score.time_map.bars[1] == BarEntry{4, "1", std::nullopt, false});
    CHECK(score.time_map.bars[2] == BarEntry{5, "X1", std::nullopt, false});
    CHECK(is_compilable(score));

    REQUIRE(delete_measures(score, 1, 3));
    REQUIRE(score.time_map.bars.size() == 2);
    CHECK(score.time_map.bars[0] == BarEntry{1, "1", std::nullopt, false});
    CHECK(score.time_map.bars[1] == BarEntry{2, "X1", std::nullopt, false});
    CHECK(is_compilable(score));
}

TEST_CASE("A new time signature leaves a bar of its own length alone",
          "[corpus-ir][ingestion][musicxml][bars]") {
    auto work = ingest(score_xml(part("<measure number=\"0\">" + opening() + note("G", 1) +
                                      "</measure>" + measure("1", ""))));
    auto& score = *work.score;
    const auto three_four = make_time_signature(3, 4);
    REQUIRE(three_four);
    REQUIRE(set_time_signature(score, 1, *three_four));
    CHECK(voice_of(score, 1, 0).events.back().duration() == Beat{1, 4});
    CHECK(voice_of(score, 2, 0).events.back().duration() == Beat{3, 4});
    CHECK(is_compilable(score));
}

TEST_CASE("Short and overfull MusicXML bars take their actual length",
          "[corpus-ir][ingestion][musicxml][bars]") {
    // A bar split at a repeat: three quarters, then one.
    const auto split = ingest(score_xml(part(
        measure("1", opening() + note("C", 4)) + measure("2", note("C", 3)) +
        measure("X1", note("D", 1)) + measure("3", note("E", 5)) + measure("4", note("F", 2)))));
    const auto& bars = split.score->time_map.bars;
    REQUIRE(bars.size() == 4);
    CHECK(bars[0] == BarEntry{2, std::nullopt, Beat{3, 4}, false});
    CHECK(bars[1] == BarEntry{3, "X1", Beat{1, 4}, true});
    CHECK(bars[2] == BarEntry{4, "3", Beat{5, 4}, false});
    CHECK(bars[3] == BarEntry{5, "4", Beat{1, 2}, false});
    const auto notes = sounding(*split.score);
    REQUIRE(notes.size() == 5);
    CHECK(notes[3].absolute == Beat{2, 1});
    CHECK(notes[4].absolute == Beat{13, 4});
}

TEST_CASE("A part that stops short of the bar is filled with silence",
          "[corpus-ir][ingestion][musicxml][bars]") {
    const auto work =
        ingest(score_xml(part(measure("1", opening() + note("C", 4)) + measure("2", note("C", 4))) +
                             part(measure("1", opening() + note("E", 1)) + measure("2", ""), 2),
                         2));
    CHECK(work.score->time_map.bars.empty());
    CHECK(sounding(*work.score, 1).size() == 1);
}

TEST_CASE("MusicXML grace and cue notes are left out and counted",
          "[corpus-ir][ingestion][musicxml][grace]") {
    const std::string grace =
        "<note><grace slash=\"yes\"/><pitch><step>B</step><octave>4</octave></pitch>"
        "<tie type=\"start\"/><voice>1</voice></note>";
    const auto work = ingest(
        score_xml(part(measure("1",
                               opening() + grace + note("C", 1) + note("D", 2, "", 1, 4, "<cue/>") +
                                   grace + note("E", 1)))));
    const auto notes = sounding(*work.score);
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].offset == Beat::zero());
    CHECK(notes[1].offset == Beat{3, 4});
    CHECK(lost(work, "musicxml.grace_notes") == 2);
    CHECK(lost(work, "musicxml.cue_notes") == 1);
    CHECK(work.analysis.rhythmic_analysis.onset_density == std::vector<float>{2.0F});
}

TEST_CASE("A cue note in a chord leaves the other members sounding",
          "[corpus-ir][ingestion][musicxml][grace]") {
    const std::string cue = "<cue/>";
    const auto work = ingest(score_xml(
        part(measure("1",
                     opening() + note("C", 2, "", 1, 4, cue) + note("E", 2, "", 1, 4, "<chord/>") +
                         note("G", 2) + note("B", 2, "", 1, 4, "<chord/>" + cue)))));
    const auto notes = sounding(*work.score);
    REQUIRE(notes.size() == 2);
    CHECK(notes[0].offset == Beat::zero());
    CHECK(notes[0].notes == 1);
    CHECK(notes[1].offset == Beat{1, 2});
    CHECK(notes[1].notes == 1);
    CHECK(lost(work, "musicxml.cue_notes") == 2);
}

TEST_CASE("MusicXML tied notes are one attack of their summed length",
          "[corpus-ir][ingestion][musicxml][ties]") {
    const std::string start = "<tie type=\"start\"/>";
    const std::string stop = "<tie type=\"stop\"/>";
    // A chain over two bar lines, in one voice.
    const auto chain = ingest(score_xml(part(measure("1", opening() + note("C", 4, start)) +
                                             measure("2", note("C", 4, stop + start)) +
                                             measure("3", note("C", 4, stop)))));
    CHECK(sounding(*chain.score).size() == 3);
    const auto midi = compile_to_midi(*chain.score);
    REQUIRE(midi);
    REQUIRE(midi->midi.notes.size() == 1);
    CHECK(midi->midi.notes[0].duration_ticks == 480 * 12);
    CHECK(chain.analysis.rhythmic_analysis.onset_density == std::vector<float>{1.0F, 0.0F, 0.0F});

    // The stop stands in another voice: the tie says which.
    const auto crossing =
        ingest(score_xml(part(measure("1",
                                      opening() + note("C", 2, start) + note("D", 2) + backup(4) +
                                          forward(2) + note("C", 2, stop, 2)))));
    // Voice 1 holds C then D, so C's tie reaches the C of voice 2.
    const auto& first = voice_of(*crossing.score, 1, 0).events.at(0).as_note_group()->notes.at(0);
    CHECK(first.tie_forward);
    CHECK(first.tie_voice == std::uint8_t{1});
    const auto joined = compile_to_midi(*crossing.score);
    REQUIRE(joined);
    CHECK(joined->midi.notes.size() == 2);
    const auto written = compile_score_to_musicxml(*crossing.score);
    REQUIRE(written);
    const auto again = ingest(written->xml);
    CHECK(voice_of(*again.score, 1, 0).events.at(0).as_note_group()->notes.at(0).tie_voice ==
          std::uint8_t{1});
    REQUIRE(compile_score_to_lilypond(*crossing.score));

    // A voice keeps to itself where it has its own stop.
    const auto unison = ingest(
        score_xml(part(measure("1",
                               opening() + note("C", 2, start) + note("C", 2, stop) + backup(4) +
                                   note("C", 2, start, 2) + note("C", 2, stop, 2)))));
    for (const int voice : {0, 1}) {
        const auto& head =
            voice_of(*unison.score, 1, voice).events.at(0).as_note_group()->notes.at(0);
        CHECK(head.tie_forward);
        CHECK_FALSE(head.tie_voice.has_value());
    }
}

TEST_CASE("MusicXML ties that join no second note are counted and left untied",
          "[corpus-ir][ingestion][musicxml][ties]") {
    const std::string start = "<tie type=\"start\"/>";
    const std::string stop = "<tie type=\"stop\"/>";
    // A start with no stop, a start followed by another pitch, a stop that no
    // start reaches, and a let-ring tie.
    const auto work = ingest(score_xml(
        part(measure("1",
                     opening() + note("C", 1, start) + note("C", 1) + note("E", 1, stop) +
                         note("G", 1, "<notations><tied type=\"let-ring\"/></notations>")))));
    CHECK(lost(work, "musicxml.ties_dangling") == 1);
    CHECK(lost(work, "musicxml.ties_unmatched_stop") == 1);
    CHECK(lost(work, "musicxml.ties_let_ring") == 1);
    const auto midi = compile_to_midi(*work.score);
    REQUIRE(midi);
    CHECK(midi->midi.notes.size() == 4);
}

TEST_CASE("MusicXML tuplet runs become brackets and incomplete runs are recorded",
          "[corpus-ir][ingestion][musicxml][tuplet]") {
    const std::string triplet = "<time-modification><actual-notes>3</actual-notes>"
                                "<normal-notes>2</normal-notes></time-modification>";
    // Six divisions per quarter note: a triplet eighth lasts two.
    const auto work = ingest(score_xml(
        part(measure("1",
                     opening(6) + note("C", 2, triplet) + note("D", 2, triplet) +
                         note("E", 2, triplet) + note("F", 4, triplet) + note("G", 2, triplet) +
                         note("A", 2, triplet) + note("B", 10)))));
    const auto& events = voice_of(*work.score, 1, 0).events;
    REQUIRE(events.size() == 7);
    const auto& first = events[0].as_note_group()->tuplet_context;
    REQUIRE(first.has_value());
    CHECK(first->actual == 3);
    CHECK(first->normal == 2);
    CHECK(first->normal_type == Beat{1, 8});
    CHECK(events[2].as_note_group()->tuplet_context->id == first->id);
    // A quarter and an eighth make the second triplet.
    const auto& second = events[3].as_note_group()->tuplet_context;
    REQUIRE(second.has_value());
    CHECK(second->id != first->id);
    CHECK(second->normal_type == Beat{1, 8});
    CHECK(events[4].as_note_group()->tuplet_context->id == second->id);
    // One eighth of a third triplet is left over.
    CHECK_FALSE(events[5].as_note_group()->tuplet_context.has_value());
    CHECK(lost(work, "musicxml.tuplet_grouping") == 1);

    // Two eighths and two quarters make one triplet of quarters. After three of
    // them a third is a dotted value short of a note, so the run goes on.
    const auto uneven = ingest(score_xml(
        part(measure("1",
                     opening(6) + note("C", 2, triplet) + note("D", 2, triplet) +
                         note("E", 4, triplet) + note("F", 4, triplet) + note("G", 12)))));
    const auto& run = voice_of(*uneven.score, 1, 0).events;
    REQUIRE(run.size() == 5);
    for (std::size_t index = 0; index < 4; ++index) {
        const auto& context = run[index].as_note_group()->tuplet_context;
        REQUIRE(context.has_value());
        CHECK(context->normal_type == Beat{1, 4});
        CHECK(context->id == run[0].as_note_group()->tuplet_context->id);
    }
}

TEST_CASE("MusicXML dynamics, tempo and marks come from the file",
          "[corpus-ir][ingestion][musicxml][marks]") {
    const auto direction = [](const std::string& type, const std::string& sound = "") {
        return "<direction><direction-type>" + type + "</direction-type>" + sound + "</direction>";
    };
    const auto work = ingest(score_xml(
        part(measure("1",
                     opening() + direction("<dynamics><p/></dynamics>", "<sound tempo=\"72\"/>") +
                         direction("<wedge type=\"crescendo\"/>") + note("C", 2) +
                         direction("<wedge type=\"stop\"/>") + direction("<words>dolce</words>") +
                         note("D", 2)) +
             measure("2",
                     direction("<rehearsal>A</rehearsal>") +
                         direction("<dynamics><f/></dynamics>") + note("E", 4) +
                         "<barline location=\"right\"><repeat direction=\"backward\"/>"
                         "</barline>"))));
    const auto& score = *work.score;
    const auto head = [&](std::uint32_t bar, std::size_t event) {
        std::vector<const Note*> heads;
        for (const auto& found : voice_of(score, bar, 0).events)
            if (const auto* group = found.as_note_group()) heads.push_back(&group->notes.at(0));
        return heads.at(event);
    };
    CHECK(head(1, 0)->dynamic == DynamicLevel::p);
    CHECK_FALSE(head(1, 1)->dynamic.has_value());
    CHECK(head(2, 0)->dynamic == DynamicLevel::f);
    CHECK(head(1, 0)->velocity.value == default_velocity(DynamicLevel::p));
    CHECK(head(1, 1)->velocity.value == default_velocity(DynamicLevel::p));
    CHECK(head(2, 0)->velocity.value == default_velocity(DynamicLevel::f));
    CHECK(lost(work, "musicxml.velocity_mark") == 3);
    CHECK(correction(work, "musicxml.velocity_default") == nullptr);
    REQUIRE(score.tempo_map.size() == 1);
    CHECK(score.tempo_map[0].bpm == PositiveRational{72, 1});
    CHECK(correction(work, "musicxml.tempo_default") == nullptr);
    REQUIRE(score.parts[0].hairpins.size() == 1);
    CHECK(score.parts[0].hairpins[0].start == SCORE_START);
    CHECK(score.parts[0].hairpins[0].end == ScoreTime{1, Beat{1, 2}});
    REQUIRE(score.rehearsal_marks.size() == 1);
    CHECK(score.rehearsal_marks[0].label == "A");
    CHECK(score.rehearsal_marks[0].position == ScoreTime{2, Beat::zero()});
    std::vector<DirectionType> directions;
    for (const auto& bar : score.parts[0].measures)
        for (const auto& event : bar.voices.at(0).events)
            if (const auto* found = std::get_if<ScoreDirection>(&event.payload))
                directions.push_back(found->type);
    CHECK(directions == std::vector{DirectionType::Text, DirectionType::RepeatEnd});
    REQUIRE(compile_score_to_musicxml(score));
    REQUIRE(compile_score_to_lilypond(score));

    // Where the file states nothing, the value is recorded as a default.
    const auto bare = ingest(score_xml(part(measure("1", opening() + note("C", 4)))));
    CHECK(lost(bare, "musicxml.velocity_default") == 1);
    CHECK(correction(bare, "musicxml.tempo_default") != nullptr);
    CHECK(correction(bare, "musicxml.instrument_default") != nullptr);

    // Sound dynamics are a percentage of forte, velocity 90.
    const auto sounded = ingest(
        score_xml(part(measure("1", opening() + "<sound dynamics=\"50\"/>" + note("C", 4)))));
    CHECK(voice_of(*sounded.score, 1, 0).events.at(0).as_note_group()->notes.at(0).velocity.value ==
          45);

    // A note's own value comes before the mark in force, and is recorded as such.
    auto loud = note("D", 2);
    loud.insert(loud.find("<note") + 5, " dynamics=\"120\"");
    const auto own =
        ingest(score_xml(part(measure("1",
                                      opening() +
                                          "<direction><direction-type><dynamics><p/></dynamics>"
                                          "</direction-type></direction>" +
                                          note("C", 2) + loud))));
    const auto& heads = voice_of(*own.score, 1, 0).events;
    CHECK(heads.at(0).as_note_group()->notes.at(0).velocity.value ==
          default_velocity(DynamicLevel::p));
    CHECK(heads.at(1).as_note_group()->notes.at(0).velocity.value == 108);
    CHECK(lost(own, "musicxml.velocity_mark") == 1);
    CHECK(lost(own, "musicxml.velocity_sound") == 1);
}

TEST_CASE("MusicXML lyrics, slurs and instruments are carried",
          "[corpus-ir][ingestion][musicxml][marks]") {
    const auto syllable = [](const std::string& syllabic, const std::string& text) {
        return "<lyric number=\"1\"><syllabic>" + syllabic + "</syllabic><text>" + text +
               "</text></lyric>";
    };
    const auto slur = [](const std::string& type) {
        return "<notations><slur type=\"" + type + "\"/></notations>";
    };
    const auto work = ingest(
        score_xml(part(measure("1",
                               opening() + note("C", 1, slur("start") + syllable("begin", "Ky")) +
                                   note("D", 1, slur("stop") + syllable("end", "rie")) +
                                   note("E", 2, syllable("begin", "e"))))));
    const auto& events = voice_of(*work.score, 1, 0).events;
    const auto lyric = [&](std::size_t index) {
        return events.at(index).as_note_group()->notes.at(0).lyrics.at(0);
    };
    CHECK(lyric(0).text == "Ky");
    CHECK(lyric(0).syllabic == LyricSyllabic::Begin);
    CHECK(lyric(1).syllabic == LyricSyllabic::End);
    CHECK(lyric(2).syllabic == LyricSyllabic::Single); // nothing completes the word
    CHECK(lost(work, "musicxml.lyric_words") == 1);
    CHECK(events.at(0).as_note_group()->slur_start);
    CHECK(events.at(1).as_note_group()->slur_end);
    CHECK(work.score->parts[0].definition.instrument_type == InstrumentType::Voice);

    const auto named = [&](const std::string& sound) {
        const auto xml = "<score-partwise version=\"4.0\"><part-list><score-part id=\"P1\">"
                         "<part-name>Upper\nvoice</part-name><score-instrument id=\"I1\">"
                         "<instrument-name>x</instrument-name><instrument-sound>" +
                         sound + "</instrument-sound></score-instrument></score-part></part-list>" +
                         part(measure("1", opening() + note("C", 4))) + "</score-partwise>";
        return ingest(xml).score->parts.at(0).definition;
    };
    CHECK(named("voice.tenor").instrument_type == InstrumentType::TenorVoice);
    CHECK(named("strings.viola").instrument_type == InstrumentType::Viola);
    CHECK(named("voice.vocals").instrument_type == InstrumentType::Voice);
    CHECK(named("voice.vocals").name == "Upper voice");
}

TEST_CASE("A MusicXML part may state its own key and a metre of the same bar length",
          "[corpus-ir][ingestion][musicxml][metre]") {
    const std::string six_eight =
        "<attributes><divisions>2</divisions><key><fifths>-1</fifths><mode>major</mode></key>"
        "<time><beats>6</beats><beat-type>8</beat-type></time></attributes>";
    const std::string three_four =
        "<attributes><divisions>2</divisions><key><fifths>0</fifths><mode>major</mode></key>"
        "<time><beats>3</beats><beat-type>4</beat-type></time></attributes>";
    const auto work = ingest(score_xml(part(measure("1", three_four + note("C", 6))) +
                                           part(measure("1", six_eight + note("F", 6)), 2),
                                       2));
    const auto& local = work.score->parts.at(1).measures.at(0);
    REQUIRE(local.local_time.has_value());
    CHECK(local.local_time->denominator() == 8);
    REQUIRE(local.local_key.has_value());
    CHECK(local.local_key->accidentals == -1);
    CHECK(lost(work, "musicxml.local_time") == 1);
    CHECK(lost(work, "musicxml.local_key") == 1);
}

TEST_CASE("MusicXML chord symbols keep their point after a backup",
          "[corpus-ir][ingestion][musicxml][harmony]") {
    const std::string harmony =
        "<harmony><root><root-step>F</root-step></root><kind>major</kind></harmony>";
    const auto work = ingest(
        score_xml(part(measure("1", opening() + note("C", 4) + backup(2) + harmony + forward(2)))));
    const auto& events = voice_of(*work.score, 1, 0).events;
    REQUIRE(events.size() == 2);
    CHECK(events[1].is_chord_symbol());
    CHECK(events[1].offset == Beat{1, 2});
}

TEST_CASE("Syncopation counts a pickup from where its metre would have begun",
          "[corpus-ir][ingestion][musicxml][metre]") {
    // A pickup of three eighths begins on the sixth eighth of its 4/4 metre, off
    // the pulse; its quarter note holds over the next pulse.
    const auto work = ingest(score_xml(
        part(measure("0", opening(2) + note("G", 2) + forward(1)) + measure("1", note("C", 8)))));
    CHECK(work.analysis.rhythmic_analysis.syncopation_index == 0.5F);
}

TEST_CASE("MusicXML positions beyond exact arithmetic are refused",
          "[corpus-ir][ingestion][musicxml][trust-boundary]") {
    // Two large primes: a quarter note is that many divisions, and no 64-bit
    // fraction holds a difference of positions counted in both.
    const std::string first = "2147483647";
    const std::string second = "2147483629";
    const auto divisions = [](const std::string& value) {
        return "<attributes><divisions>" + value + "</divisions></attributes>";
    };
    const std::string metre = "<attributes><divisions>2147483647</divisions><time><beats>4"
                              "</beats><beat-type>4</beat-type></time></attributes>";

    // One voice: the rest between its two notes has no exact length.
    const auto gap = refusal(score_xml(part(measure(
        "7", metre + note("C", 1) + backup(1) + divisions(second) + forward(2) + note("D", 1)))));
    CHECK(gap.reason == "positions in voice 1 exceed exact arithmetic");
    CHECK(gap.part == "P1");
    CHECK(gap.measure == "7");
    CHECK(gap.element == "note");

    // Voices that each fill a whole bar exactly, but that no unit counts together.
    const auto lanes = refusal(score_xml(
        part(measure("8",
                     metre + note("C", 1) + backup(1) + divisions(second) + note("E", 1, "", 2) +
                         backup(1) + divisions("1") + note("G", 4, "", 3)))));
    CHECK(lanes.reason == "positions have no common exact unit");
    CHECK(lanes.measure == "8");

    // Bar lengths that add up to no exact position.
    const auto bars = refusal(score_xml(
        part(measure("1", metre + note("C", 1)) + measure("2", divisions(second) + note("D", 2)))));
    CHECK(bars.reason == "score length exceeds exact arithmetic");
    CHECK(bars.measure == "2");
    CHECK(bars.element == "measure");
}

TEST_CASE("LilyPond places a grace after an overfull bar at its own time",
          "[corpus-ir][ingestion][musicxml][bars][lilypond]") {
    // The first bar holds five quarters, so the second starts a quarter later
    // than its metre says. The second part must enter grace time there.
    const auto five = note("C", 1) + note("D", 1) + note("E", 1) + note("F", 1) + note("G", 1);
    // Its fifth quarter carries a chord symbol, so LilyPond looks for a grace at
    // exactly the point where the metre alone would have put the second bar.
    const std::string harmony =
        "<harmony><root><root-step>F</root-step></root><kind>major</kind></harmony>";
    const auto marked =
        note("C", 1) + note("D", 1) + note("E", 1) + note("F", 1) + harmony + note("G", 1);
    auto work =
        ingest(score_xml(part(measure("1", opening() + five) + measure("2", note("B", 4))) +
                             part(measure("1", opening() + marked) + measure("2", note("A", 4)), 2),
                         2));
    auto& score = *work.score;
    Note ornament;
    ornament.pitch = SpelledPitch{6, 0, 4};
    ornament.velocity = VelocityValue{std::nullopt, 80};
    ornament.grace = GraceType::Acciaccatura;
    NoteGroup grace;
    grace.notes = {ornament};
    grace.duration = Beat{1, 8};
    // A grace takes its share of the bar, so the note after it gives that up.
    auto& events = score.parts[0].measures[1].voices[0].events;
    REQUIRE(events.size() == 1);
    events[0].offset = Beat{1, 8};
    std::get<NoteGroup>(events[0].payload).duration = Beat{7, 8};
    events.insert(events.begin(), Event{EventId{900000}, Beat::zero(), grace});
    retain_score_identities(score, ScoreIdentityReservations{score.identity_reservations});
    REQUIRE(is_compilable(score));

    const auto engraving = compile_score_to_lilypond(score);
    REQUIRE(engraving);
    // The other part enters grace time once: after its fifth quarter, before its
    // whole. No point of the overfull bar is taken for the grace.
    std::size_t spacers = 0;
    for (auto at = engraving->ly.find("\\grace { s"); at != std::string::npos;
         at = engraving->ly.find("\\grace { s", at + 1))
        ++spacers;
    CHECK(spacers == 1);
    const auto spacer = engraving->ly.find("\\grace { s");
    const auto fifth = engraving->ly.rfind("g'4");
    const auto whole = engraving->ly.find("a'1");
    REQUIRE(spacer != std::string::npos);
    REQUIRE(fifth != std::string::npos);
    REQUIRE(whole != std::string::npos);
    CHECK(engraving->ly.find("\\grace { s", fifth) < whole);
}

TEST_CASE("Analysis reads a part's voices and staves as one part",
          "[corpus-ir][ingestion][musicxml][analysis]") {
    const std::string f = "<direction><direction-type><dynamics><f/></dynamics></direction-type>"
                          "<staff>1</staff></direction>";
    const std::string lyric = "<lyric><syllabic>single</syllabic><text>la</text></lyric>";
    // The accompaniment has four attacks in two voices, the singer one.
    const auto piano = opening() + f + note("C", 2) + note("D", 2) + backup(4) + forward(2) +
                       "<direction><direction-type><dynamics><f/></dynamics></direction-type>"
                       "</direction>" +
                       note("E", 1, "", 2, 3) + note("F", 1, "", 2, 3);
    const auto work = ingest(score_xml(
        part(measure("1", opening() + note("G", 4, lyric))) + part(measure("1", piano), 2), 2));
    const auto& score = *work.score;
    CHECK(work.analysis.melodic_analysis.primary_melody_voice == score.parts.at(0).id);
    // Three voices sound in the bar.
    CHECK(work.analysis.textural_analysis.average_density == 3.0F);
    // The second voice enters after an unprinted rest, which is no silence.
    CHECK(work.analysis.rhythmic_analysis.rest_proportion == 0.0F);
    CHECK(work.analysis.dynamic_analysis.dynamic_change_rate == 0.0F);
}

TEST_CASE("MusicXML voices may use one slur number at the same time",
          "[corpus-ir][ingestion][musicxml][marks]") {
    const auto slur = [](const std::string& type) {
        return "<notations><slur number=\"1\" type=\"" + type + "\"/></notations>";
    };
    const auto work = ingest(score_xml(part(
        measure("1",
                opening() + note("C", 2, slur("start")) + note("D", 2, slur("stop")) + backup(4) +
                    note("E", 2, slur("start"), 2) + note("F", 2, slur("stop"), 2)))));
    for (const int voice : {0, 1}) {
        const auto& events = voice_of(*work.score, 1, voice).events;
        CHECK(events.at(0).as_note_group()->slur_start);
        CHECK(events.at(1).as_note_group()->slur_end);
    }
    CHECK(correction(work, "musicxml.slurs") == nullptr);
}

namespace {

std::string transpose(int diatonic, int chromatic, const std::string& extra = "") {
    return "<transpose><diatonic>" + std::to_string(diatonic) + "</diatonic><chromatic>" +
           std::to_string(chromatic) + "</chromatic>" + extra + "</transpose>";
}

std::string key_of(int fifths) {
    return "<fifths>" + std::to_string(fifths) + "</fifths><mode>major</mode>";
}

SpelledPitch first_pitch(const Score& score, std::size_t part_index) {
    for (const auto& voice : score.parts.at(part_index).measures.at(0).voices)
        for (const auto& event : voice.events)
            if (const auto* group = event.as_note_group()) return group->notes.at(0).pitch;
    FAIL("part has no note in its first bar");
    return {};
}

/// The fifths of the key a part reads in its first bar.
int fifths_of(const Score& score, std::size_t part_index) {
    const auto& local = score.parts.at(part_index).measures.at(0).local_key;
    return local ? local->accidentals : score.key_map.at(0).key.accidentals;
}

/// Every match of `pattern`'s first group, in document order.
std::vector<std::string> captures(const std::string& text, const std::string& pattern) {
    const std::regex expression{pattern};
    std::vector<std::string> found;
    for (std::sregex_iterator it{text.begin(), text.end(), expression}, end; it != end; ++it)
        found.push_back((*it)[1].str() + (it->size() > 2 ? (*it)[2].str() : std::string{}));
    return found;
}

// Letters are numbered from C = 0.
constexpr SpelledPitch C4{0, 0, 4};
constexpr SpelledPitch D4{1, 0, 4};

/// Flute, B-flat clarinet and E-flat alto saxophone all sounding one concert D4 or C4.
std::string three_winds() {
    return score_xml(
        part(measure("1", opening(1) + note("D", 4))) +
            part(measure("1", opening(1, transpose(-1, -2), key_of(2)) + note("E", 4)), 2) +
            part(measure("1", opening(1, transpose(-5, -9), key_of(3)) + note("B", 4)), 3),
        3);
}

} // namespace

TEST_CASE("MusicXML transposing parts are read at sounding pitch",
          "[corpus-ir][ingestion][musicxml][transposition]") {
    // A B-flat instrument sounds a major second below what it reads, an E-flat
    // alto a major sixth below: written E4 and B4 both sound D4, and the written
    // signatures of two and three sharps both sound as none.
    const auto work = ingest(three_winds());
    const Score& score = *work.score;
    CHECK(score.parts[0].definition.transposition == 0);
    CHECK(score.parts[1].definition.transposition == -2);
    CHECK(score.parts[2].definition.transposition == -9);
    for (std::size_t index = 0; index < 3; ++index) {
        CHECK(first_pitch(score, index) == D4);
        CHECK(fifths_of(score, index) == 0);
        CHECK_FALSE(score.parts[index].measures[0].local_key.has_value());
    }
}

TEST_CASE("MusicXML octave transpositions move pitches and keep keys",
          "[corpus-ir][ingestion][musicxml][transposition]") {
    // A double bass sounds an octave below its notes, a piccolo an octave above.
    // Either may state the octave as semitones or as <octave-change>.
    const std::string up = "<transpose><chromatic>0</chromatic>"
                           "<octave-change>1</octave-change></transpose>";
    const auto work = ingest(score_xml(
        part(measure("1", opening(1, transpose(-7, -12), key_of(1)) + note("C", 4, "", 1, 3))) +
            part(measure("1", opening(1, up, key_of(1)) + note("C", 4, "", 1, 4)), 2),
        2));
    const Score& score = *work.score;
    CHECK(score.parts[0].definition.transposition == -12);
    CHECK(score.parts[1].definition.transposition == 12);
    CHECK(first_pitch(score, 0) == SpelledPitch{0, 0, 2});
    CHECK(first_pitch(score, 1) == SpelledPitch{0, 0, 5});
    CHECK(fifths_of(score, 0) == 1);
    CHECK(fifths_of(score, 1) == 1);
}

TEST_CASE("MusicXML transposed keys keep their spelling past seven accidentals",
          "[corpus-ir][ingestion][musicxml][transposition]") {
    const auto read = [](const std::string& transposition, int written, const std::string& step) {
        return ingest(score_xml(
            part(measure("1", opening(1, transposition, key_of(written)) + note(step, 4)))));
    };
    // B-flat clarinet reading G-flat major: F-flat major, eight flats, not E.
    const auto flat = read(transpose(-1, -2), -6, "G");
    CHECK(fifths_of(*flat.score, 0) == -8);
    CHECK(flat.score->key_map[0].key.root == SpelledPitch{3, -1, 4});
    CHECK(first_pitch(*flat.score, 0) == SpelledPitch{3, 0, 4});
    // A clarinet in A reading B major: G-sharp major, eight sharps, not A-flat.
    const auto a = read(transpose(-2, -3), 5, "B");
    CHECK(fifths_of(*a.score, 0) == 8);
    CHECK(first_pitch(*a.score, 0) == SpelledPitch{4, 1, 4});
    // E-flat clarinet reading B major: D major.
    const auto e_flat = read(transpose(2, 3), 5, "B");
    CHECK(fifths_of(*e_flat.score, 0) == 2);
    CHECK(first_pitch(*e_flat.score, 0) == SpelledPitch{1, 0, 5});
    // A part without a written signature reads none of its own.
    const auto bare =
        ingest(score_xml(part(measure("1",
                                      "<attributes><divisions>1</divisions>" + transpose(-1, -2) +
                                          "</attributes>" + note("D", 4)))));
    CHECK(fifths_of(*bare.score, 0) == -2);
    CHECK(first_pitch(*bare.score, 0) == C4);
}

TEST_CASE("MusicXML chord symbols of a transposing part are read at sounding pitch",
          "[corpus-ir][ingestion][musicxml][transposition][harmony]") {
    // A B-flat clarinet's C7/G is concert B-flat 7/F.
    const std::string harmony =
        "<harmony><root><root-step>C</root-step></root><kind>dominant</kind>"
        "<bass><bass-step>G</bass-step></bass></harmony>";
    const auto work = ingest(
        score_xml(part(measure("1", opening(1, transpose(-1, -2)) + harmony + note("C", 4)))));
    const ChordSymbolEvent* symbol = nullptr;
    for (const auto& event : voice_of(*work.score, 1, 0).events)
        if (const auto* found = std::get_if<ChordSymbolEvent>(&event.payload)) symbol = found;
    REQUIRE(symbol != nullptr);
    CHECK(symbol->root.letter == 6);
    CHECK(symbol->root.accidental == -1);
    REQUIRE(symbol->bass.has_value());
    CHECK(symbol->bass->letter == 3);
    CHECK(symbol->bass->accidental == 0);
}

TEST_CASE("MusicXML transpositions the Score cannot hold are refused",
          "[corpus-ir][ingestion][musicxml][transposition]") {
    const auto reason = [](const std::string& measures) {
        return refusal(score_xml(part(measures))).reason;
    };
    const auto attributes = [](const std::string& content) {
        return "<attributes>" + content + "</attributes>";
    };
    const std::string first = opening(1, transpose(-1, -2)) + note("C", 4);
    const std::string change = "transposition change within a part";
    CHECK(reason(measure("1", first) +
                 measure("2", attributes(transpose(-2, -3)) + note("C", 4))) == change);
    CHECK(reason(measure("1", opening() + note("C", 4)) +
                 measure("2", attributes(transpose(-1, -2)) + note("C", 4))) == change);
    CHECK(reason(measure(
              "1", opening() + note("C", 2) + attributes(transpose(-1, -2)) + note("C", 2))) ==
          change);
    // Restating the transposition in force is not a change.
    ingest(score_xml(
        part(measure("1", first) + measure("2", attributes(transpose(-1, -2)) + note("C", 4)))));

    const std::string unsupported = "unsupported transposition";
    CHECK(reason(measure("1", opening(1, transpose(-1, -2, "<double/>")) + note("C", 4))) ==
          unsupported);
    CHECK(
        reason(measure("1",
                       opening(1, "<transpose number=\"1\"><chromatic>-2</chromatic></transpose>") +
                           note("C", 4))) == unsupported);
    // An augmented unison and a diminished fifth are not the usual spellings.
    CHECK(reason(measure("1", opening(1, transpose(0, -1)) + note("C", 4))) == unsupported);
    CHECK(reason(measure("1", opening(1, transpose(-4, -6)) + note("C", 4))) == unsupported);
    CHECK(reason(measure("1", opening(1, "<for-part/>") + note("C", 4))) ==
          "concert score with per-part transposition");
}

TEST_CASE("MusicXML export writes a transposing part as it was read",
          "[corpus-ir][ingestion][musicxml][transposition][roundtrip]") {
    const auto work = ingest(three_winds());
    const auto compiled = compile_score_to_musicxml(*work.score);
    REQUIRE(compiled.has_value());
    const auto& xml = compiled->xml;
    CHECK(captures(xml, "<step>([A-G])</step>") == std::vector<std::string>{"D", "E", "B"});
    CHECK(captures(xml, "<fifths>(-?[0-9]+)</fifths>") == std::vector<std::string>{"0", "2", "3"});
    CHECK(captures(xml, "<chromatic>(-?[0-9]+)</chromatic>") ==
          std::vector<std::string>{"-2", "-9"});
    CHECK(captures(xml, "<diatonic>(-?[0-9]+)</diatonic>") == std::vector<std::string>{"-1", "-5"});
    CHECK(xml.find("<alter>") == std::string::npos);

    const auto again = ingest(xml);
    for (std::size_t index = 0; index < 3; ++index) {
        CHECK(first_pitch(*again.score, index) == D4);
        CHECK(again.score->parts[index].definition.transposition ==
              work.score->parts[index].definition.transposition);
    }
}

TEST_CASE("A MusicXML extender on a syllable inside a word is dropped",
          "[corpus-ir][ingestion][musicxml][marks][lyrics]") {
    const auto syllable = [](const std::string& syllabic) {
        return "<lyric number=\"1\"><syllabic>" + syllabic +
               "</syllabic><text>a</text><extend type=\"start\"/></lyric>";
    };
    const auto work = ingest(score_xml(part(
        measure("1",
                opening() + note("C", 1, syllable("begin")) + note("D", 1, syllable("middle")) +
                    note("E", 1, syllable("end")) + note("F", 1)))));
    const auto& events = voice_of(*work.score, 1, 0).events;
    const auto lyric = [&](std::size_t index) {
        return events.at(index).as_note_group()->notes.at(0).lyrics.at(0);
    };
    CHECK(lyric(0).syllabic == LyricSyllabic::Begin);
    CHECK_FALSE(lyric(0).extend);
    CHECK(lyric(1).syllabic == LyricSyllabic::Middle);
    CHECK_FALSE(lyric(1).extend);
    CHECK(lyric(2).extend);
    CHECK(lost(work, "musicxml.lyric_word_extenders") == 2);
}
