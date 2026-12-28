/** The version 3 workspace file: its records, what it refuses, and agreement
 * with the older single-document versions. Hashes are computed here from the
 * file's own bytes, apart from the writer. */
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <fstream>
#include <functional>
#include <sunny/core/corpus/serialization.hpp>
#include <sunny/core/corpus/workflows.hpp>
#include <sunny/core/score/workflows.hpp>
#include <sunny/infrastructure/ableton/detail/managed_fingerprint.hpp>
#include <sunny/infrastructure/mcp/corpus_tools.hpp>
#include <sunny/infrastructure/mcp/workspace_state.hpp>
#include <vector>

using namespace sunny::core;
using namespace sunny::infrastructure;
using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

struct Directory {
    fs::path path;
    Directory() {
        static std::atomic<unsigned> nonce{0};
        path = fs::temp_directory_path() /
               ("sunny-records-test-" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                std::to_string(nonce.fetch_add(1)));
        fs::create_directory(path);
    }
    ~Directory() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};

std::string sha(const std::string& text) {
    return managed_detail::sha256(text);
}

std::string bytes(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    REQUIRE(file.good());
    return {std::istreambuf_iterator<char>{file}, std::istreambuf_iterator<char>{}};
}

void write_bytes(const fs::path& path, const std::string& content) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(content.data(), static_cast<std::streamsize>(content.size()));
    REQUIRE(file.good());
}

/** The parts of a saved file, to be put together again with fresh hashes. */
struct File {
    std::string envelope;
    std::vector<std::pair<std::string, std::string>> records; // id, record text

    static File parse(const std::string& content) {
        File file;
        std::size_t at = 0;
        const auto line = [&] {
            const auto end = content.find('\n', at);
            REQUIRE(end != std::string::npos);
            auto result = content.substr(at, end - at);
            at = end + 1;
            return result;
        };
        REQUIRE(line() == R"({"format":"sunny-workspace","version":3,)");
        const auto fields = line();
        REQUIRE(fields.ends_with(','));
        file.envelope = "{" + fields.substr(0, fields.size() - 1) + "}";
        REQUIRE(line() == "\"works\":[");
        for (auto record = line(); record != "],"; record = line()) {
            if (record.ends_with(',')) record.pop_back();
            const auto id_end = record.find('"', 2);
            const auto id = record.substr(2, id_end - 2);
            const auto hash = record.substr(id_end + 3, 64);
            const auto text = record.substr(id_end + 69, record.size() - id_end - 70);
            CHECK(sha(text) == hash);
            file.records.emplace_back(id, text);
        }
        const auto digest = line();
        CHECK(digest == "\"digest\":\"" + file.digest() + "\"}");
        CHECK(at == content.size());
        return file;
    }

    std::string digest() const {
        std::string listing = sha(envelope) + "\n";
        for (const auto& [id, text] : records)
            listing += id + " " + sha(text) + "\n";
        return sha(listing);
    }

    std::string text() const {
        std::string result = "{\"format\":\"sunny-workspace\",\"version\":3,\n" +
                             envelope.substr(1, envelope.size() - 2) + ",\n\"works\":[\n";
        for (std::size_t index = 0; index < records.size(); ++index)
            result += "[\"" + records[index].first + "\",\"" + sha(records[index].second) + "\"," +
                      records[index].second + (index + 1 < records.size() ? "],\n" : "]\n");
        return result + "],\n\"digest\":\"" + digest() + "\"}\n";
    }
};

ThematicUnit theme(PartId part) {
    ThematicUnit unit;
    unit.id = ThematicUnitId{1};
    unit.label = "a";
    unit.intervals = {2, -1};
    unit.rhythm = {1.0f, 0.5f, 0.5f};
    unit.contour = {1, -1};
    ThematicOccurrence bare;
    bare.position = {1, Beat{0, 1}};
    bare.part_id = part;
    bare.key = "C";
    auto spanned = bare;
    spanned.position = {1, Beat{1, 4}};
    spanned.voice_index = 0;
    spanned.end = ScoreTime{2, Beat{1, 2}};
    spanned.transformation = ThematicTransformation::Inverted;
    unit.occurrences = {bare, spanned};
    return unit;
}

/** A session with one composer and works that have a Score and thematic passages. */
void populate(McpSession& session, std::uint64_t works) {
    ScoreSpec spec;
    spec.id = ScoreId{1};
    spec.title = "Source";
    spec.total_bars = 4;
    spec.bpm = 120;
    spec.key_root = SpelledPitch{0, 0, 4};
    spec.parts.resize(1);
    spec.parts[0].name = "Piano";
    spec.parts[0].instrument_type = InstrumentType::Piano;
    const auto score = create_score(spec);
    REQUIRE(score.has_value());
    auto& corpus = session.corpus->corpus;
    corpus.composers.emplace(1, create_composer_profile(ComposerProfileId{1}, "Composer"));
    corpus.composers.emplace(2, create_composer_profile(ComposerProfileId{2}, "Other"));
    for (std::uint64_t id = 1; id <= works; ++id) {
        WorkMetadata metadata;
        metadata.title = "Work " + std::to_string(id);
        metadata.source_format = "musicxml";
        auto work = create_ingested_work(IngestedWorkId{id}, metadata);
        work.score = *score;
        work.analysis.motivic_analysis.thematic_units = {theme(score->parts[0].id)};
        work.analysis.melodic_analysis.thematic_material =
            work.analysis.motivic_analysis.thematic_units;
        corpus.works.emplace(id, std::move(work));
        REQUIRE(assign_work_to_composer(corpus, IngestedWorkId{id}, ComposerProfileId{1}));
    }
    session.corpus->next_composer_id = 3;
    session.corpus->next_work_id = works + 1;
}

json corpus_of(const McpSession& session) {
    return corpus_to_json(session.corpus->corpus);
}

/** What a reader of the file gets must be what the session holds. */
void check_saved(const McpSession& session, const fs::path& path) {
    const auto saved = save_workspace(session, path);
    INFO(saved.error);
    REQUIRE(saved.success);
    const auto read = read_workspace(path);
    INFO((read ? std::string{} : read.error().message));
    REQUIRE(read.has_value());
    CHECK(corpus_to_json(read->corpus.corpus) == corpus_of(session));
}

std::string refusal(const fs::path& path, const std::string& content) {
    write_bytes(path, content);
    const auto read = read_workspace(path);
    CHECK_FALSE(read.has_value());
    return read ? std::string{} : read.error().message;
}

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    const auto at = text.find(from);
    REQUIRE(at != std::string::npos);
    return text.replace(at, from.size(), to);
}

} // namespace

TEST_CASE("Workspace versions 1, 2 and 3 of the same content restore the same stores",
          "[mcp][workspace][records]") {
    McpSession session;
    populate(session, 3);
    Directory directory;
    const auto document = workspace_to_json(session);
    REQUIRE(document.has_value());
    CHECK((*document)["version"] == 2);

    const auto second = directory.path / "v2.json";
    write_bytes(second, document->dump(2) + "\n");
    auto legacy = *document;
    legacy["version"] = 1;
    legacy.erase("native_realization");
    const auto first = directory.path / "v1.json";
    write_bytes(first, legacy.dump(2) + "\n");
    const auto third = directory.path / "v3.json";
    REQUIRE(save_workspace(session, third).success);

    for (const auto& path : {first, second, third}) {
        const auto read = read_workspace(path);
        INFO(path.string() << (read ? std::string{} : read.error().message));
        REQUIRE(read.has_value());
        CHECK(corpus_to_json(read->corpus.corpus) == corpus_of(session));
        CHECK(read->corpus.next_work_id == 4);
        CHECK(read->native_namespace_is_new == (path == first));
    }
    const auto whole = json::parse(bytes(third));
    CHECK(whole["version"] == 3);
    CHECK(whole["native_realization"] == (*document)["native_realization"]);
    CHECK(whole["works"].size() == 3);
}

TEST_CASE("Workspace records store each occurrence once, as a row of ten places",
          "[mcp][workspace][records]") {
    McpSession session;
    populate(session, 2);
    auto& stored = session.corpus->corpus.works.at(2);
    stored.revise([](IngestedWork& work) {
        work.analysis.melodic_analysis.thematic_material[0].label = "heard differently";
    });
    const auto part = stored->score->parts[0].id.value;
    Directory directory;
    const auto path = directory.path / "workspace.json";
    check_saved(session, path);

    const auto file = File::parse(bytes(path));
    REQUIRE(file.records.size() == 2);
    const auto rows = "[[1,0,1,null,null,null," + std::to_string(part) + ",null,0,\"C\"]," +
                      "[1,1,4,2,1,2," + std::to_string(part) + ",0,3,\"C\"]]";
    const auto same = json::parse(file.records[0].second)["analysis"];
    CHECK(same["motivic_analysis"]["thematic_units"][0]["occurrences"].dump() ==
          json::parse(rows).dump());
    CHECK_FALSE(same["melodic_analysis"].contains("thematic_material"));
    // A melodic list that differs from the motivic one is kept as it is.
    const auto differing = json::parse(file.records[1].second)["analysis"];
    CHECK(differing["melodic_analysis"]["thematic_material"][0]["label"] == "heard differently");
    CHECK(differing["motivic_analysis"]["thematic_units"][0]["label"] == "a");
    CHECK(file.records[1].second.find('\n') == std::string::npos);
}

TEST_CASE("Workspace save after each corpus operation writes the value the session holds",
          "[mcp][workspace][records]") {
    auto session = McpSession{};
    populate(session, 6);
    auto& corpus = session.corpus->corpus;
    Directory directory;
    const auto path = directory.path / "workspace.json";
    check_saved(session, path);
    const auto step = [&](const char* name) {
        INFO(name);
        check_saved(session, path);
    };

    WorkMetadata metadata;
    metadata.title = "Appended";
    metadata.composer = ComposerProfileId{2};
    metadata.source_format = "midi";
    std::map<std::uint64_t, IngestedWork> additions;
    additions.emplace(7, create_ingested_work(IngestedWorkId{7}, metadata));
    REQUIRE(append_ingested_works(corpus, std::move(additions)));
    session.corpus->next_work_id = 8;
    step("append_ingested_works");
    REQUIRE(assign_work_to_composer(corpus, IngestedWorkId{1}, ComposerProfileId{2}));
    step("assign_work_to_composer");
    PeriodProfile early;
    early.label = "early";
    early.works = {IngestedWorkId{2}};
    REQUIRE(add_period_profile(corpus, ComposerProfileId{1}, early));
    step("add_period_profile");
    PeriodProfile late;
    late.label = "late";
    REQUIRE(add_period_profile(corpus, ComposerProfileId{1}, late));
    REQUIRE(assign_work_to_period(corpus, IngestedWorkId{3}, ComposerProfileId{1}, "late"));
    step("assign_work_to_period");
    REQUIRE(clear_work_period_assignment(corpus, IngestedWorkId{2}));
    step("clear_work_period_assignment");
    REQUIRE(analyze_work(corpus, IngestedWorkId{4}, nullptr));
    step("analyze_work");
    REQUIRE(rebuild_style_profile(corpus, ComposerProfileId{1}));
    step("rebuild_style_profile");
    refresh_style_statistics(corpus);
    step("refresh_style_statistics");
    REQUIRE(detect_signature_patterns(corpus, ComposerProfileId{1}, nullptr));
    step("detect_signature_patterns");
    REQUIRE(remove_ingested_work(corpus, IngestedWorkId{5}));
    step("remove_ingested_work");

    McpServer server;
    register_corpus_tools(server, session.corpus);
    const auto call = [&](const char* name, const json& arguments) {
        const auto response =
            server.process_request({{"jsonrpc", "2.0"},
                                    {"id", 1},
                                    {"method", "tools/call"},
                                    {"params", {{"name", name}, {"arguments", arguments}}}});
        INFO(response.dump());
        const auto result =
            json::parse(response["result"]["content"][0]["text"].get<std::string>());
        REQUIRE_FALSE(result.contains("error"));
    };
    call("set_work_metadata", {{"work_id", 6}, {"title", "Retitled"}, {"work_identifier", "x"}});
    step("set_work_metadata");
    call("set_work_metadata", {{"work_id", 6}, {"period", "early"}});
    step("set_work_metadata with a period");
    call("create_composer_profile", {{"name", "Third"}});
    step("create_composer_profile");
    call("create_ingested_work", {{"title", "By hand"}, {"source_format", "manual"}});
    step("create_ingested_work");
    const std::string musicxml =
        "<score-partwise version=\"4.0\"><part-list><score-part id=\"P1\"><part-name>Piano"
        "</part-name></score-part></part-list><part id=\"P1\"><measure number=\"1\">"
        "<attributes><divisions>1</divisions><time><beats>4</beats><beat-type>4</beat-type>"
        "</time></attributes><note><pitch><step>C</step><octave>4</octave></pitch>"
        "<duration>4</duration><type>whole</type></note></measure></part></score-partwise>";
    const json entry = {
        {"title", "Ingested"}, {"composer_id", 1}, {"format", "musicxml"}, {"musicxml", musicxml}};
    call("ingest_musicxml", {{"title", "Single"}, {"composer_id", 1}, {"musicxml", musicxml}});
    step("ingest_musicxml");
    call("ingest_batch", {{"works", json::array({entry})}});
    step("ingest_batch");

    // Import merges another workspace's saved works into this one.
    McpSession donor;
    populate(donor, 1);
    auto moved = donor.corpus->corpus.works.at(1);
    moved.revise([](IngestedWork& work) {
        work.id = IngestedWorkId{100};
        work.metadata.composer = ComposerProfileId{50};
    });
    donor.corpus->corpus.works.clear();
    donor.corpus->corpus.composers.clear();
    donor.corpus->corpus.composers.emplace(50,
                                           create_composer_profile(ComposerProfileId{50}, "Donor"));
    donor.corpus->corpus.composers.at(50).works = {IngestedWorkId{100}};
    donor.corpus->corpus.works.emplace(100, std::move(moved));
    donor.corpus->next_composer_id = 51;
    donor.corpus->next_work_id = 101;
    const auto donated = directory.path / "donor.json";
    REQUIRE(save_workspace(donor, donated).success);
    const auto imported = import_workspace(session, donated);
    INFO((imported ? imported->dump() : imported.error().message));
    REQUIRE(imported.has_value());
    REQUIRE(corpus.works.contains(100));
    step("import_workspace");
}

TEST_CASE("Workspace version 3 refuses a file that is not exactly what was written",
          "[mcp][workspace][records]") {
    McpSession session;
    populate(session, 3);
    Directory directory;
    const auto path = directory.path / "workspace.json";
    REQUIRE(save_workspace(session, path).success);
    const auto original = bytes(path);
    const auto file = File::parse(original);
    REQUIRE(file.text() == original);
    const auto bad = directory.path / "bad.json";

    SECTION("truncated anywhere") {
        for (std::size_t cut = 60; cut < original.size(); cut += original.size() / 41 + 1)
            refusal(bad, original.substr(0, cut));
        refusal(bad, original.substr(0, original.size() - 1));
    }
    SECTION("content after the digest") {
        refusal(bad, original + "\n");
    }
    SECTION("changed bytes under unchanged hashes") {
        CHECK(refusal(bad, replaced(original, "\"Work 2\"", "\"Work X\""))
                  .find("record 2: Workspace record does not match its hash") != std::string::npos);
        CHECK(refusal(bad, replaced(original, "\"Other\"", "\"Otter\""))
                  .find("digest does not match") != std::string::npos);
        auto wrong = original;
        auto& digit = wrong[wrong.size() - 5];
        digit = digit == '0' ? '1' : '0';
        CHECK(refusal(bad, wrong).find("digest does not match") != std::string::npos);
    }
    SECTION("records moved, repeated, dropped or added under the old digest") {
        const auto lines = [&](const std::vector<std::size_t>& order) {
            auto other = file;
            other.records.clear();
            for (const auto index : order)
                other.records.push_back(file.records[index]);
            auto text = other.text();
            text.replace(text.size() - 67, 64, file.digest());
            return text;
        };
        CHECK(refusal(bad, lines({1, 0, 2})).find("ascending") != std::string::npos);
        CHECK(refusal(bad, lines({0, 1, 1, 2})).find("ascending") != std::string::npos);
        CHECK(refusal(bad, lines({0, 2})).find("digest") != std::string::npos);
        auto extra = file;
        extra.records.emplace_back("9", replaced(file.records[2].second, "\"id\":3", "\"id\":9"));
        auto text = extra.text();
        text.replace(text.size() - 67, 64, file.digest());
        CHECK(refusal(bad, text).find("digest") != std::string::npos);
        // Two texts exchanged, each still under a hash of its own bytes.
        auto swapped = file;
        std::swap(swapped.records[0].second, swapped.records[1].second);
        CHECK(refusal(bad, swapped.text()).find("disagrees with its key") != std::string::npos);
    }
    SECTION("a record of an older corpus schema is opened and written anew") {
        auto older = file;
        older.records[0].second =
            replaced(older.records[0].second, "\"schema_version\":7", "\"schema_version\":6");
        write_bytes(bad, older.text());
        McpSession opened;
        const auto read = open_workspace(opened, bad);
        INFO((read ? std::string{} : read.error().message));
        REQUIRE(read.has_value());
        const auto resaved = directory.path / "resaved.json";
        REQUIRE(save_workspace(opened, resaved).success);
        CHECK(File::parse(bytes(resaved)).records == file.records);
    }
    SECTION("an added comma, space or field with every hash made afresh") {
        refusal(bad, replaced(original, "]\n],\n", "],\n],\n"));
        refusal(bad, replaced(original, "\"works\":[", "\"works\": ["));
        auto unknown = file;
        unknown.envelope = replaced(unknown.envelope, "{", "{\"extra\":1,");
        CHECK(refusal(bad, unknown.text()).find("unsupported field 'extra'") != std::string::npos);
        auto repeated = file;
        repeated.records[0].second =
            replaced(repeated.records[0].second, "\"id\":1", "\"id\":1,\"id\":1");
        CHECK(refusal(bad, repeated.text()).find("duplicate field 'id'") != std::string::npos);
        auto envelope_repeat = file;
        envelope_repeat.envelope = replaced(envelope_repeat.envelope,
                                            "\"next_work_id\":4",
                                            "\"next_work_id\":4,\"next_work_id\":4");
        CHECK(refusal(bad, envelope_repeat.text()).find("duplicate field") != std::string::npos);
        auto infinite = file;
        infinite.records[0].second =
            replaced(infinite.records[0].second, "\"rhythm\":[1.0", "\"rhythm\":[1e999");
        CHECK(refusal(bad, infinite.text()).find("record 1") != std::string::npos);
    }
    SECTION("an occurrence row that is not ten places or has part of an end") {
        auto shorter = file;
        shorter.records[0].second =
            replaced(shorter.records[0].second, ",null,0,\"C\"]", ",0,\"C\"]");
        CHECK(refusal(bad, shorter.text()).find("10 places") != std::string::npos);
        auto partial = file;
        partial.records[0].second =
            replaced(partial.records[0].second, "[1,1,4,2,1,2,", "[1,1,4,2,null,2,");
        CHECK(refusal(bad, partial.text()).find("part of an end") != std::string::npos);
    }
    SECTION("the checks of the single document still apply") {
        auto low = file;
        low.envelope = replaced(low.envelope, "\"next_work_id\":4", "\"next_work_id\":3");
        CHECK(refusal(bad, low.text()).find("next_work_id") != std::string::npos);
        auto missing = file;
        missing.records.pop_back();
        CHECK(refusal(bad, missing.text()).find("missing work") != std::string::npos);
    }
    SECTION("the first failing record is named, however the threads run") {
        auto two = file;
        two.records[1].second = replaced(two.records[1].second, "\"id\":2", "\"id\":8");
        two.records[2].second = replaced(two.records[2].second, "\"id\":3", "\"id\":9");
        for (int run = 0; run < 20; ++run)
            CHECK(refusal(bad, two.text()).find("record 2:") != std::string::npos);
    }
}

TEST_CASE("Workspace save keeps as backup only a previous file it has validated",
          "[mcp][workspace][records]") {
    McpSession session;
    populate(session, 2);
    Directory directory;
    const auto path = directory.path / "workspace.json";
    auto backup = path;
    backup += ".bak";
    REQUIRE(save_workspace(session, path).success);
    const auto first = bytes(path);
    REQUIRE(
        assign_work_to_composer(session.corpus->corpus, IngestedWorkId{2}, ComposerProfileId{2}));
    REQUIRE(save_workspace(session, path).success);
    CHECK(bytes(backup) == first);
    const auto second = bytes(path);

    // Damaged since it was written: the earlier backup stays.
    write_bytes(path, replaced(second, "\"Work 1\"", "\"Work !\""));
    const auto kept = save_workspace(session, path);
    CHECK(kept.success);
    CHECK_FALSE(kept.backup_updated);
    CHECK(kept.backup_status.find("Invalid previous main file") != std::string::npos);
    CHECK(bytes(backup) == first);

    // Changed since it was written, but valid: decoded whole, then kept.
    auto other = File::parse(bytes(path));
    other.records[0].second = replaced(other.records[0].second, "\"Work 1\"", "\"Elsewhere\"");
    write_bytes(path, other.text());
    const auto copied = save_workspace(session, path);
    CHECK(copied.success);
    CHECK(copied.backup_updated);
    CHECK(bytes(backup) == other.text());

    // Every hash holds but the content is refused: it must not become the backup.
    auto invalid = File::parse(bytes(path));
    invalid.envelope = replaced(invalid.envelope, "\"next_work_id\":3", "\"next_work_id\":2");
    write_bytes(path, invalid.text());
    const auto refused = save_workspace(session, path);
    CHECK(refused.success);
    CHECK_FALSE(refused.backup_updated);
    CHECK(bytes(backup) == other.text());
}
