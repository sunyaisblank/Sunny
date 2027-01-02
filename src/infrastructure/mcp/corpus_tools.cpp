/**
 * @file corpus_tools.cpp
 * @brief MCP Tool Registration — Corpus IR implementation
 *
 *
 * Maps MCP tool calls to Corpus IR workflow functions.
 * Corpus state is held in a shared_ptr to a session store captured
 * by the tool handler lambdas.
 */

#include "evidence_encoding.hpp"
#include "report_summary.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sunny/core/corpus/serialization.hpp>
#include <sunny/core/corpus/workflows.hpp>
#include <sunny/core/detail/serialization_integer.hpp>
#include <sunny/core/score/serialization_primitives.hpp>
#include <sunny/infrastructure/corpus/ingestion.hpp>
#include <sunny/infrastructure/mcp/corpus_tools.hpp>
#include <sunny/infrastructure/mcp/session_ids.hpp>

namespace sunny::infrastructure {

using json = nlohmann::json;
using namespace sunny::core;

namespace {

json error_response(const std::string& msg) {
    return {{"error", msg}};
}

json corpus_allocation_error(const std::string& kind, ErrorCode code) {
    return {{"error",
             kind + (code == ErrorCode::ArithmeticOverflow
                         ? " identity counter is exhausted or invalid"
                         : " identity counter does not exceed existing identities")},
            {"error_code", static_cast<int>(code)}};
}

json ingestion_error_response(const std::string& format, ErrorCode code) {
    std::string message;
    switch (code) {
    case ErrorCode::InvalidMidiFile:
        message = "Invalid MIDI file";
        break;
    case ErrorCode::InvalidMusicXml:
        message = "Invalid MusicXML document";
        break;
    case ErrorCode::InvalidMidiPPQ:
        message = "Invalid MIDI pulse resolution";
        break;
    case ErrorCode::InvalidMidiTempo:
        message = "Invalid MIDI tempo";
        break;
    case ErrorCode::InvalidMidiTimeSig:
        message = "Invalid MIDI time signature";
        break;
    case ErrorCode::InvalidTimeSignature:
        message = "Invalid time signature";
        break;
    case ErrorCode::InvalidBeat:
        message = "Invalid beat value";
        break;
    case ErrorCode::ArithmeticOverflow:
        message = "Exact musical arithmetic overflow";
        break;
    case ErrorCode::DocumentStructure:
        message = "Invalid Score document structure";
        break;
    case ErrorCode::MeasureCountMismatch:
        message = "Score measure counts disagree";
        break;
    case ErrorCode::InvalidOffset:
        message = "Invalid event offset";
        break;
    case ErrorCode::OverlappingEvents:
        message = "Overlapping events in one Score voice";
        break;
    case ErrorCode::TieMismatch:
        message = "Invalid Score tie chain";
        break;
    case ErrorCode::MeasureFillError:
        message = "Score voice does not fill its measure";
        break;
    case ErrorCode::TupletSpanError:
        message = "Invalid Score tuplet span";
        break;
    case ErrorCode::InvalidScoreTime:
        message = "Invalid Score time";
        break;
    case ErrorCode::InvalidMutation:
        message = "Input cannot be represented by the core model";
        break;
    case ErrorCode::ScoreValidationFailed:
        message = "Ingested Score failed structural validation";
        break;
    case ErrorCode::IngestionFailed:
        message = "Source parsing or Score projection failed";
        break;
    case ErrorCode::AnalysisFailed:
        message = "Corpus analysis failed";
        break;
    case ErrorCode::CorpusInvalidParameter:
        message = "Invalid corpus ingestion parameter";
        break;
    case ErrorCode::CorpusNotFound:
        message = "Corpus work or composer not found";
        break;
    case ErrorCode::CorpusDuplicateId:
        message = "Corpus identity already exists";
        break;
    default:
        message = "Core ingestion or analysis rejected the input";
        break;
    }
    return {{"error", format + " ingestion failed"},
            {"error_code", static_cast<int>(code)},
            {"message", std::move(message)}};
}

json ok_response() {
    return {{"ok", true}};
}

constexpr std::array<const char*, 9> analysis_domains = {"harmonic",
                                                         "melodic",
                                                         "rhythmic",
                                                         "formal",
                                                         "voice_leading",
                                                         "textural",
                                                         "dynamic",
                                                         "orchestration",
                                                         "motivic"};

json analysis_availability(const IngestedWork& work) {
    json result = json::object();
    for (const auto* domain : analysis_domains) {
        const auto found = work.analysis.evidence.find(domain);
        const bool qualified = work.analysis_complete && found != work.analysis.evidence.end() &&
                               (found->second.kind == AnalysisEvidenceKind::ExactSymbolic ||
                                found->second.kind == AnalysisEvidenceKind::Heuristic);
        const bool unavailable = found != work.analysis.evidence.end() &&
                                 found->second.kind == AnalysisEvidenceKind::Unavailable;
        result[domain] = {{"available", qualified},
                          {"status",
                           qualified     ? "computed"
                           : unavailable ? "unavailable"
                                         : "unqualified"},
                          {"unavailable_fields",
                           found == work.analysis.evidence.end()
                               ? std::vector<std::string>{}
                               : found->second.unavailable_fields}};
    }
    return result;
}

/// Counts distinct works by how far their analyses serve a domain or field. Entries
/// that share a work identifier are one work, counted under its best evidence.
class WorkCounts {
  public:
    void add(const IngestedWork& work, AnalysisEvidenceKind kind) {
        const auto rank = kind == AnalysisEvidenceKind::Unavailable   ? 0
                          : kind == AnalysisEvidenceKind::Unqualified ? 1
                                                                      : 2;
        const auto& identifier = work.metadata.work_identifier;
        const auto [found, inserted] = ranks_.try_emplace(
            {identifier.has_value(), identifier ? *identifier : std::to_string(work.id.value)},
            rank);
        if (!inserted) found->second = std::max(found->second, rank);
    }
    [[nodiscard]] std::uint64_t unavailable() const { return count(0); }
    [[nodiscard]] std::uint64_t unqualified() const { return count(1); }
    [[nodiscard]] std::uint64_t computed() const { return count(2); }

  private:
    [[nodiscard]] std::uint64_t count(int rank) const {
        return static_cast<std::uint64_t>(std::ranges::count_if(
            ranks_, [rank](const auto& entry) { return entry.second == rank; }));
    }
    std::map<std::pair<bool, std::string>, int> ranks_;
};

json profile_availability(const CorpusDatabase& corpus, const ComposerProfile& composer) {
    json result = json::object();
    for (const auto* domain : analysis_domains) {
        WorkCounts counts;
        std::set<std::string> methods;
        std::set<std::uint64_t> seen;
        for (const auto id : composer.works) {
            if (!seen.insert(id.value).second) continue;
            const auto found = corpus.works.find(id.value);
            if (found == corpus.works.end() || !found->second->analysis_complete) continue;
            const auto evidence = found->second->analysis.evidence.find(domain);
            const auto kind = evidence == found->second->analysis.evidence.end()
                                  ? AnalysisEvidenceKind::Unqualified
                                  : evidence->second.kind;
            counts.add(*found->second, kind);
            if (kind != AnalysisEvidenceKind::Unqualified &&
                kind != AnalysisEvidenceKind::Unavailable)
                methods.insert(evidence->second.method);
        }
        const auto computed = counts.computed(), unavailable = counts.unavailable(),
                   unqualified = counts.unqualified();
        result[domain] = {{"computed_works", computed},
                          {"unavailable_works", unavailable},
                          {"unqualified_works", unqualified},
                          {"methods", methods},
                          {"fully_qualified", computed > 0 && unqualified == 0},
                          {"fields", json::object()}};
    }
    for (const auto field : style_profile_fields()) {
        WorkCounts counts;
        std::set<std::string> methods;
        std::set<std::uint64_t> seen;
        for (const auto id : composer.works) {
            if (!seen.insert(id.value).second) continue;
            const auto found = corpus.works.find(id.value);
            if (found == corpus.works.end() || !found->second->analysis_complete) continue;
            const auto kind =
                style_profile_field_evidence(found->second->analysis, field.domain, field.name);
            counts.add(*found->second, kind);
            if (kind != AnalysisEvidenceKind::Unavailable) {
                for (const auto source : style_profile_field_sources(field.domain, field.name)) {
                    const auto evidence =
                        found->second->analysis.evidence.find(std::string{source.domain});
                    if (evidence != found->second->analysis.evidence.end() &&
                        !evidence->second.method.empty())
                        methods.insert(evidence->second.method);
                }
            }
        }
        const auto computed = counts.computed(), unavailable = counts.unavailable(),
                   unqualified = counts.unqualified();
        json sources = json::array();
        for (const auto source : style_profile_field_sources(field.domain, field.name))
            sources.push_back({{"domain", source.domain}, {"path", source.path}});
        result[std::string{field.domain}]["fields"][std::string{field.name}] = {
            {"computed_works", computed},
            {"unavailable_works", unavailable},
            {"unqualified_works", unqualified},
            {"contributing_works", computed + unqualified},
            {"available", computed + unqualified > 0},
            {"status",
             computed > 0      ? (unqualified > 0 ? "mixed" : "computed")
             : unqualified > 0 ? "unqualified"
                               : "unavailable"},
            {"fully_qualified", computed > 0 && unqualified == 0},
            {"methods", methods},
            {"source_fields", std::move(sources)}};
    }
    return result;
}

/// Serialise an AnnotatedExample to JSON
json example_j(const AnnotatedExample& e) {
    json j = {{"relevance_score", e.relevance_score},
              {"analysis_summary", e.analysis_summary},
              {"formal_context", e.formal_context}};
    j["work_id"] = e.work_id.value;
    j["region_start"] = score_time_to_json(e.region_start);
    j["region_end"] = score_time_to_json(e.region_end);
    if (!e.harmonic_reduction.empty()) {
        j["harmonic_reduction"] = e.harmonic_reduction;
    }
    return j;
}

json signatures_j(const std::vector<SignaturePattern>& patterns) {
    json encoded = json::array();
    for (const auto& p : patterns)
        encoded.push_back({{"id", p.id.value},
                           {"description", p.description},
                           {"domain", static_cast<int>(p.domain)},
                           {"distinctiveness", p.distinctiveness}});
    return encoded;
}

/// Serialise a StyleComparison to JSON
json comparison_j(const StyleComparison& sc) {
    return {{"composer_a", sc.composer_a.value},
            {"composer_b", sc.composer_b.value},
            {"harmonic_divergence", sc.harmonic_divergence},
            {"melodic_divergence", sc.melodic_divergence},
            {"rhythmic_divergence", sc.rhythmic_divergence},
            {"formal_divergence", sc.formal_divergence},
            {"most_similar_dimensions", sc.most_similar_dimensions},
            {"most_divergent_dimensions", sc.most_divergent_dimensions},
            {"unavailable_dimensions", sc.unavailable_dimensions},
            {"shared_patterns", signatures_j(sc.shared_patterns)},
            {"distinctive_to_a", signatures_j(sc.distinctive_to_a)},
            {"distinctive_to_b", signatures_j(sc.distinctive_to_b)}};
}

/// Serialise an EvolutionaryAnalysis to JSON
json evolution_j(const EvolutionaryAnalysis& ea) {
    json trends = json::array();
    for (const auto& t : ea.trends) {
        trends.push_back({{"dimension", t.dimension},
                          {"direction", static_cast<int>(t.direction)},
                          {"early_value", t.early_value},
                          {"late_value", t.late_value},
                          {"description", t.description}});
    }
    json periods = json::array();
    for (const auto& period : ea.periods)
        periods.push_back({{"label", period.label},
                           {"year_start", period.year_start},
                           {"year_end", period.year_end},
                           {"sample_size", period.profile.sample_size}});
    return {{"composer", ea.composer.value},
            {"period_count", ea.periods.size()},
            {"periods", periods},
            {"trends", trends}};
}

/// Convert FormClassification from integer
std::optional<FormClassification> form_from_int(int val) {
    if (val < 0 || val > 20) return std::nullopt;
    return static_cast<FormClassification>(val);
}

bool read_optional_year(const json& params,
                        std::string_view key,
                        std::optional<std::uint16_t>& output,
                        std::string& error) {
    if (!params.contains(key)) return true;

    const auto& value = params.at(key);
    std::uint64_t year = 0;
    if (value.is_number_unsigned()) {
        year = value.get<std::uint64_t>();
    } else if (value.is_number_integer()) {
        const auto signed_year = value.get<std::int64_t>();
        if (signed_year < 0) {
            error = std::string(key) + " must be between 0 and 65535";
            return false;
        }
        year = static_cast<std::uint64_t>(signed_year);
    } else {
        error = std::string(key) + " must be an integer";
        return false;
    }

    if (year > std::numeric_limits<std::uint16_t>::max()) {
        error = std::string(key) + " must be between 0 and 65535";
        return false;
    }
    output = static_cast<std::uint16_t>(year);
    return true;
}

bool read_required_year(const json& params,
                        std::string_view key,
                        std::uint16_t& output,
                        std::string& error) {
    if (!params.contains(key)) {
        error = std::string(key) + " is required";
        return false;
    }
    std::optional<std::uint16_t> parsed;
    if (!read_optional_year(params, key, parsed, error)) return false;
    output = *parsed;
    return true;
}

/// Strictly decode a base64 string to raw bytes.
std::optional<std::vector<std::uint8_t>> decode_base64(const std::string& input) {
    static constexpr unsigned char table[256] = {
        64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64,
        64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 62,
        64, 64, 64, 63, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 64, 64, 64, 65, 64, 64, 64, 0,
        1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22,
        23, 24, 25, 64, 64, 64, 64, 64, 64, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38,
        39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51, 64, 64, 64, 64, 64, 64, 64, 64, 64,
        64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64,
        64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64,
        64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64,
        64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64,
        64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64,
        64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64, 64};
    std::string encoded;
    encoded.reserve(input.size());
    for (unsigned char c : input) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (table[c] == 64) return std::nullopt;
        encoded.push_back(static_cast<char>(c));
    }
    if (encoded.empty() || encoded.size() % 4 != 0) return std::nullopt;

    std::vector<std::uint8_t> out;
    out.reserve(encoded.size() / 4 * 3);
    for (std::size_t offset = 0; offset < encoded.size(); offset += 4) {
        const bool final = offset + 4 == encoded.size();
        const unsigned char c0 = static_cast<unsigned char>(encoded[offset]);
        const unsigned char c1 = static_cast<unsigned char>(encoded[offset + 1]);
        const unsigned char c2 = static_cast<unsigned char>(encoded[offset + 2]);
        const unsigned char c3 = static_cast<unsigned char>(encoded[offset + 3]);
        if (table[c0] >= 64 || table[c1] >= 64) return std::nullopt;

        const bool pad2 = c2 == '=';
        const bool pad3 = c3 == '=';
        if ((pad2 || pad3) && !final) return std::nullopt;
        if (pad2 && !pad3) return std::nullopt;
        if (!pad2 && table[c2] >= 64) return std::nullopt;
        if (!pad3 && table[c3] >= 64) return std::nullopt;

        const auto v0 = table[c0];
        const auto v1 = table[c1];
        const auto v2 = pad2 ? 0 : table[c2];
        const auto v3 = pad3 ? 0 : table[c3];
        if (pad2 && (v1 & 0x0F) != 0) return std::nullopt;
        if (pad3 && !pad2 && (v2 & 0x03) != 0) return std::nullopt;

        const std::uint32_t value =
            (static_cast<std::uint32_t>(v0) << 18) | (static_cast<std::uint32_t>(v1) << 12) |
            (static_cast<std::uint32_t>(v2) << 6) | static_cast<std::uint32_t>(v3);
        out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
        if (!pad2) out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
        if (!pad3) out.push_back(static_cast<std::uint8_t>(value & 0xFF));
        if (pad2 || pad3) {
            if (!final) return std::nullopt;
        }
    }
    return out;
}

json with_metadata_fields(json schema) {
    schema.update({{"opus", "string (optional)"},
                   {"year_composed", "integer 0..65535 (optional)"},
                   {"instrumentation", "string (optional)"},
                   {"genre", "string (optional)"},
                   {"source_description", "string identifying the source or edition (optional)"},
                   {"is_reduction", "boolean (optional)"},
                   {"original_instrumentation", "string (optional)"},
                   {"movement", "string (optional)"},
                   {"work_identifier",
                    "string naming the musical work, such as a catalogue page; entries sharing it "
                    "count once in a profile's sample_size, and an empty string clears it "
                    "(optional)"},
                   {"tags", "array of strings (optional)"}});
    return schema;
}

/// A field that no batch entry has, so that a misspelt one is refused, not ignored.
std::optional<std::string> unknown_batch_field(const json& entry) {
    static const auto known = with_metadata_fields({{"title", ""},
                                                    {"composer_id", ""},
                                                    {"format", ""},
                                                    {"midi_base64", ""},
                                                    {"data", ""},
                                                    {"musicxml", ""},
                                                    {"source_format", ""},
                                                    {"quantise_grid", ""}});
    if (!entry.is_object()) return std::nullopt;
    for (const auto& [name, value] : entry.items())
        if (!known.contains(name)) return name;
    return std::nullopt;
}

bool read_metadata_fields(const json& params, WorkMetadata& metadata, std::string& error) {
    if (!read_optional_year(params, "year_composed", metadata.year_composed, error)) return false;
    if (params.contains("title")) metadata.title = params.at("title").get<std::string>();
    if (params.contains("opus")) metadata.opus = params.at("opus").get<std::string>();
    if (params.contains("instrumentation"))
        metadata.instrumentation = params.at("instrumentation").get<std::string>();
    if (params.contains("genre")) metadata.genre = params.at("genre").get<std::string>();
    if (params.contains("source_description"))
        metadata.source_description = params.at("source_description").get<std::string>();
    if (params.contains("is_reduction"))
        metadata.is_reduction = params.at("is_reduction").get<bool>();
    if (params.contains("original_instrumentation"))
        metadata.original_instrumentation =
            params.at("original_instrumentation").get<std::string>();
    if (params.contains("movement")) metadata.movement = params.at("movement").get<std::string>();
    if (params.contains("work_identifier")) {
        auto identifier = params.at("work_identifier").get<std::string>();
        if (identifier.size() > 1024) {
            error = "work_identifier must be at most 1024 bytes";
            return false;
        }
        metadata.work_identifier =
            identifier.empty() ? std::nullopt : std::optional{std::move(identifier)};
    }
    if (params.contains("tags")) metadata.tags = params.at("tags").get<std::vector<std::string>>();
    return true;
}

/// The ingestion error with what was refused and where, when the source says.
json musicxml_error_response(const formats::MusicXmlDiagnostic& refusal, ErrorCode code) {
    auto response = ingestion_error_response("MusicXML", code);
    if (refusal.reason.empty()) return response;
    auto message = response.at("message").get<std::string>() + ": " + refusal.reason;
    std::string where;
    for (const auto& [key, value] : {std::pair{"part", &refusal.part},
                                     std::pair{"measure", &refusal.measure},
                                     std::pair{"element", &refusal.element}}) {
        if (value->empty()) continue;
        where += (where.empty() ? "" : ", ") + std::string{key} + " " + *value;
        response[key] = *value;
    }
    if (!where.empty()) message += " (" + where + ")";
    response["message"] = std::move(message);
    response["reason"] = refusal.reason;
    return response;
}

// Stage only new works. Existing scores can be large and need no decoding,
// copying or serialisation when another work joins a composer.
class WorkIngestion {
  public:
    explicit WorkIngestion(CorpusSession& session)
        : session_(session), next_(session.next_work_id),
          observed_(mcp_detail::maximum_session_store_id(session.corpus.works)) {}

    json add(const json& params, std::string_view format, bool batch = false) {
        if (!params.is_object()) return error_response("work entry must be an object");
        const auto title = params.value("title", "");
        if (title.empty()) return error_response("title is required");
        const bool metadata_only = format == "metadata";
        if (!metadata_only && format != "midi" && format != "musicxml")
            return error_response("unknown format: " + std::string(format));
        WorkMetadata metadata;
        if (!metadata_only || params.contains("composer_id")) {
            metadata.composer = ComposerProfileId{
                detail::checked_integer_or<std::uint64_t>(params, "composer_id", 0, "composer id")};
            if (metadata.composer.value == 0) return error_response("composer_id is required");
            if (!session_.corpus.composers.contains(metadata.composer.value))
                return error_response("composer not found");
        }
        corpus::IngestionOptions options;
        if (metadata_only) {
            metadata.source_format = params.value("source_format", "");
            if (metadata.source_format.empty()) return error_response("source_format is required");
        } else {
            metadata.instrumentation = options.instrumentation;
            metadata.source_format = format;
            options.quantise_grid = detail::checked_integer_or<int>(
                params, "quantise_grid", options.quantise_grid, "quantisation grid");
            if (options.quantise_grid <= 0 || options.quantise_grid > 65535)
                return error_response("quantise_grid must be between 1 and 65535");
        }
        std::string error;
        if (!read_metadata_fields(params, metadata, error)) return error_response(error);

        const auto allocation = mcp_detail::checked_session_id_batch(next_, observed_);
        if (!allocation) return corpus_allocation_error("Work", allocation.error());
        const auto id = IngestedWorkId{allocation->first};
        options.title = title;
        options.instrumentation = metadata.instrumentation;
        IngestedWork work;
        if (metadata_only) {
            work = create_ingested_work(id, metadata);
        } else if (format == "midi") {
            if (params.contains("midi_base64") && params.contains("data"))
                return error_response("provide only one of midi_base64 and data");
            const auto key = batch && params.contains("data") ? "data" : "midi_base64";
            const auto data = decode_base64(params.value(key, ""));
            if (!data || data->empty()) return error_response("invalid base64 data");
            auto result = corpus::ingest_midi(*data, id, options);
            if (!result) return ingestion_error_response("MIDI", result.error());
            work = std::move(*result);
        } else {
            const auto xml = params.value("musicxml", "");
            if (xml.empty()) return error_response("musicxml is required");
            formats::MusicXmlDiagnostic refusal;
            auto result = corpus::ingest_musicxml(xml, id, options, &refusal);
            if (!result) return musicxml_error_response(refusal, result.error());
            work = std::move(*result);
        }
        work.metadata = std::move(metadata);
        json response = {{"work_id", id.value}, {"title", title}};
        if (batch)
            response["ok"] = true;
        else if (!metadata_only)
            response["analysis_complete"] = work.analysis_complete;
        (void)ingested_work_to_json(work).dump();
        if (!works_.emplace(id.value, std::move(work)).second)
            return corpus_allocation_error("Work", ErrorCode::InvariantViolation);
        next_ = allocation->next;
        return response;
    }

    json publish(json receipt) {
        if (works_.empty()) return receipt;
        (void)receipt.dump();
        auto appended = append_ingested_works(session_.corpus, std::move(works_));
        if (!appended) return ingestion_error_response("Corpus", appended.error());
        session_.next_work_id = next_;
        return receipt;
    }

  private:
    CorpusSession& session_;
    std::uint64_t next_;
    std::uint64_t observed_;
    std::map<std::uint64_t, IngestedWork> works_;
};

template <typename Store, typename Include, typename Encode>
json catalogue_page(
    const json& params, const Store& store, const char* key, Include include, Encode encode) {
    const auto after = detail::checked_integer_or<std::uint64_t>(params, "after_id", 0, "after_id");
    const auto limit = detail::checked_integer_or<std::size_t>(params, "limit", 50, "limit");
    if (limit == 0 || limit > 200) return error_response("limit must be between 1 and 200");
    json items = json::array();
    json next = nullptr;
    std::uint64_t last = after;
    for (auto it = store.upper_bound(after); it != store.end(); ++it) {
        if (!include(it->second)) continue;
        if (items.size() == limit) {
            next = last;
            break;
        }
        items.push_back(encode(it->second));
        last = it->first;
    }
    return {{key, std::move(items)}, {"next_after_id", next}};
}

} // anonymous namespace

void register_corpus_tools(McpServer& server, std::shared_ptr<CorpusSession> session) {
    if (!session) session = std::make_shared<CorpusSession>();

    // =========================================================================
    // Profile Management
    // =========================================================================

    server.register_tool(
        "create_composer_profile",
        "Create a new composer profile in the corpus",
        {{"name", "string"},
         {"birth_year", "integer 0..65535 (optional)"},
         {"death_year", "integer 0..65535 (optional)"},
         {"tradition", "string (optional)"},
         {"tags", "array of strings, such as catalogue facts and their source (optional)"}},
        [session](const json& params) -> json {
            auto name = params.value("name", "");
            if (name.empty()) return error_response("name is required");

            std::optional<std::uint16_t> birth_year;
            std::optional<std::uint16_t> death_year;
            std::string year_error;
            if (!read_optional_year(params, "birth_year", birth_year, year_error) ||
                !read_optional_year(params, "death_year", death_year, year_error))
                return error_response(year_error);
            if (birth_year && death_year && *birth_year > *death_year)
                return error_response("birth_year must not exceed death_year");

            const auto allocation = mcp_detail::checked_session_id_batch(
                session->next_composer_id,
                mcp_detail::maximum_session_store_id(session->corpus.composers));
            if (!allocation) return corpus_allocation_error("Composer", allocation.error());
            auto id = ComposerProfileId{allocation->first};
            auto profile = create_composer_profile(id, name);

            profile.birth_year = birth_year;
            profile.death_year = death_year;
            if (params.contains("tradition"))
                profile.tradition = params["tradition"].get<std::string>();
            if (params.contains("tags"))
                profile.tags = params["tags"].get<std::vector<std::string>>();

            json response = {{"composer_id", id.value}, {"name", name}};
            (void)response.dump();
            (void)composer_profile_to_json(profile).dump();
            const auto [position, inserted] =
                session->corpus.composers.emplace(id.value, std::move(profile));
            (void)position;
            if (!inserted)
                return corpus_allocation_error("Composer", ErrorCode::InvariantViolation);
            session->next_composer_id = allocation->next;
            return response;
        });

    server.register_tool("create_ingested_work",
                         "Create a metadata-only entry in the corpus",
                         with_metadata_fields({{"title", "string"},
                                               {"source_format", "string"},
                                               {"composer_id", "integer (optional)"}}),
                         [session](const json& params) -> json {
                             WorkIngestion ingestion(*session);
                             return ingestion.publish(ingestion.add(params, "metadata"));
                         });

    server.register_tool(
        "assign_work_to_composer",
        "Associate an ingested work with a composer profile",
        {{"work_id", "integer"}, {"composer_id", "integer"}},
        [session](const json& params) -> json {
            auto wid = IngestedWorkId{
                detail::checked_integer_or<std::uint64_t>(params, "work_id", 0, "work id")};
            auto cid = ComposerProfileId{
                detail::checked_integer_or<std::uint64_t>(params, "composer_id", 0, "composer id")};

            auto r = assign_work_to_composer(session->corpus, wid, cid);
            if (!r) return error_response("assignment failed: work or composer not found");
            return ok_response();
        });

    server.register_tool(
        "remove_ingested_work",
        "Remove an ingested work and all composer/period references",
        {{"work_id", "integer"}},
        [session](const json& params) -> json {
            auto wid = IngestedWorkId{
                detail::checked_integer_or<std::uint64_t>(params, "work_id", 0, "work id")};
            auto r = remove_ingested_work(session->corpus, wid);
            if (!r) return error_response("work not found: " + std::to_string(wid.value));
            return ok_response();
        });

    server.register_tool(
        "assign_work_to_period",
        "Assign a work to a compositional period within a composer's profile",
        {{"work_id", "integer"}, {"composer_id", "integer"}, {"period_label", "string"}},
        [session](const json& params) -> json {
            auto wid = IngestedWorkId{
                detail::checked_integer_or<std::uint64_t>(params, "work_id", 0, "work id")};
            auto cid = ComposerProfileId{
                detail::checked_integer_or<std::uint64_t>(params, "composer_id", 0, "composer id")};
            auto label = params.value("period_label", "");
            if (label.empty()) return error_response("period_label is required");

            auto r = assign_work_to_period(session->corpus, wid, cid, label);
            if (!r) return error_response("assignment failed: work, composer, or period not found");
            return ok_response();
        });

    server.register_tool(
        "add_period_profile",
        "Add a period profile to a composer",
        {{"composer_id", "integer"},
         {"label", "string"},
         {"year_start", "integer 0..65535"},
         {"year_end", "integer 0..65535"}},
        [session](const json& params) -> json {
            auto cid = ComposerProfileId{
                detail::checked_integer_or<std::uint64_t>(params, "composer_id", 0, "composer id")};
            auto label = params.value("label", "");
            if (label.empty()) return error_response("label is required");

            std::uint16_t year_start = 0;
            std::uint16_t year_end = 0;
            std::string year_error;
            if (!read_required_year(params, "year_start", year_start, year_error) ||
                !read_required_year(params, "year_end", year_end, year_error))
                return error_response(year_error);
            if (year_start > year_end) return error_response("year_start must not exceed year_end");

            PeriodProfile pp;
            pp.label = label;
            pp.year_start = year_start;
            pp.year_end = year_end;

            auto r = add_period_profile(session->corpus, cid, pp);
            if (!r) {
                if (r.error() == ErrorCode::CorpusNotFound)
                    return error_response("composer not found");
                if (r.error() == ErrorCode::CorpusDuplicateId)
                    return error_response("period label already exists");
                return error_response("period range is invalid or overlaps an existing period");
            }
            return ok_response();
        });

    server.register_tool(
        "set_work_metadata",
        "Transactionally update work metadata; period names an owned profile and an empty value "
        "clears membership",
        with_metadata_fields({{"work_id", "integer"},
                              {"title", "string (optional)"},
                              {"period", "string (optional)"}}),
        [session](const json& params) -> json {
            const auto wid =
                detail::checked_integer_or<std::uint64_t>(params, "work_id", 0, "work id");
            const auto found = session->corpus.works.find(wid);
            if (found == session->corpus.works.end())
                return error_response("work not found: " + std::to_string(wid));
            auto metadata = found->second->metadata;
            std::string error;
            if (!read_metadata_fields(params, metadata, error)) return error_response(error);
            (void)work_metadata_to_json(metadata).dump();
            if (!params.contains("period")) {
                found->second.revise(
                    [&](IngestedWork& next) { next.metadata = std::move(metadata); });
                return ok_response();
            }

            // Only a period edit also changes the reverse membership graph.
            auto candidate = session->corpus;
            auto& work = candidate.works.at(wid);
            work.revise([&](IngestedWork& next) { next.metadata = std::move(metadata); });
            const auto period = params["period"].get<std::string>();
            Result<void> period_result;
            if (period.empty()) {
                period_result = clear_work_period_assignment(candidate, IngestedWorkId{wid});
            } else if (work->metadata.composer.value == 0) {
                return error_response("period assignment requires a composer owner");
            } else {
                period_result = assign_work_to_period(
                    candidate, IngestedWorkId{wid}, work->metadata.composer, period);
            }
            if (!period_result) {
                if (period_result.error() == ErrorCode::CorpusNotFound)
                    return error_response("period assignment failed: period not found");
                return error_response("period assignment failed: work ownership is inconsistent");
            }

            session->corpus = std::move(candidate);

            return ok_response();
        });

    // =========================================================================
    // Analysis
    // =========================================================================

    server.register_tool(
        "get_work_analysis",
        "Inspect one work's complete analysis, exact thematic passages, methods and limitations",
        {{"work_id", "integer"}},
        [session](const json& params) -> json {
            const auto id = detail::checked_integer<std::uint64_t>(params.at("work_id"), "work id");
            const auto found = session->corpus.works.find(id);
            if (found == session->corpus.works.end()) return error_response("work not found");
            return {{"work_id", id},
                    {"metadata", work_metadata_to_json(found->second->metadata)},
                    {"ingestion_confidence",
                     ingestion_confidence_to_json(found->second->ingestion_confidence)},
                    {"analysis_complete", found->second->analysis_complete},
                    {"schema_version", CORPUS_IR_SCHEMA_VERSION},
                    {"availability", analysis_availability(found->second)},
                    {"analysis", work_analysis_to_json(found->second->analysis)}};
        });

    server.register_tool("analyze_work",
                         "Run analytical decomposition on an ingested work",
                         {{"work_id", "integer"}},
                         [session](const json& params) -> json {
                             auto wid = IngestedWorkId{detail::checked_integer_or<std::uint64_t>(
                                 params, "work_id", 0, "work id")};
                             // Pass embedded Score pointer when available
                             auto wit = session->corpus.works.find(wid.value);
                             if (wit == session->corpus.works.end())
                                 return error_response("analysis failed: work not found");
                             const Score* sp = wit->second->score ? &*wit->second->score : nullptr;
                             auto r = analyze_work(session->corpus, wid, sp);
                             if (!r) return error_response("analysis failed");
                             return {{"work_id", wid.value}, {"analysis_complete", true}};
                         });

    server.register_tool("rebuild_style_profile",
                         "Recompute a composer's style profile from all their analysed works",
                         {{"composer_id", "integer"}},
                         [session](const json& params) -> json {
                             auto cid = ComposerProfileId{detail::checked_integer_or<std::uint64_t>(
                                 params, "composer_id", 0, "composer id")};
                             auto r = rebuild_style_profile(session->corpus, cid);
                             if (!r) return error_response("rebuild failed: composer not found");

                             auto it = session->corpus.composers.find(cid.value);
                             return {{"composer_id", cid.value},
                                     {"sample_size", it->second.style_profile.sample_size},
                                     {"confidence", it->second.style_profile.confidence}};
                         });

    server.register_tool(
        "detect_signature_patterns",
        "Identify statistically distinctive patterns for a composer",
        {{"composer_id", "integer"}},
        [session](const json& params) -> json {
            auto cid = ComposerProfileId{
                detail::checked_integer_or<std::uint64_t>(params, "composer_id", 0, "composer id")};
            SignatureDetectionEvidence evidence;
            auto r = detect_signature_patterns(session->corpus, cid, &evidence);
            if (!r) return error_response("detection failed: composer not found");

            auto it = session->corpus.composers.find(cid.value);
            json target_works = json::array();
            json baseline_works = json::array();
            for (const auto id : evidence.target_works)
                target_works.push_back(id.value);
            for (const auto id : evidence.baseline_works)
                baseline_works.push_back(id.value);
            return {{"composer_id", cid.value},
                    {"pattern_count", it->second.style_profile.signature_patterns.size()},
                    {"available", evidence.available},
                    {"method", "observed_harmonic_bigram_pooled_proportion_z"},
                    {"interpretation",
                     "descriptive contrast; overlapping windows; no calibrated significance"},
                    {"target_windows", evidence.target_windows},
                    {"baseline_windows", evidence.baseline_windows},
                    {"target_works", target_works},
                    {"baseline_works", baseline_works},
                    {"unavailable_reason",
                     evidence.available ? json(nullptr)
                                        : json("Analysed harmonic bigram observations are required "
                                               "for the target and at least one other composer")}};
        });

    // =========================================================================
    // Comparison
    // =========================================================================

    server.register_tool("compare_composers",
                         "Generate a style comparison between two composer profiles",
                         {{"composer_a", "integer"}, {"composer_b", "integer"}},
                         [session](const json& params) -> json {
                             auto a = ComposerProfileId{detail::checked_integer_or<std::uint64_t>(
                                 params, "composer_a", 0, "first composer id")};
                             auto b = ComposerProfileId{detail::checked_integer_or<std::uint64_t>(
                                 params, "composer_b", 0, "second composer id")};

                             auto r = compare_composers(session->corpus, a, b);
                             if (!r)
                                 return error_response(
                                     "comparison failed: one or both composers not found");
                             return comparison_j(*r);
                         });

    server.register_tool(
        "analyze_evolution",
        "Analyse a composer's stylistic evolution across periods",
        {{"composer_id", "integer"}},
        [session](const json& params) -> json {
            auto cid = ComposerProfileId{
                detail::checked_integer_or<std::uint64_t>(params, "composer_id", 0, "composer id")};
            auto r = analyze_evolution(session->corpus, cid);
            if (!r) return error_response("evolution analysis failed: composer not found");
            return evolution_j(*r);
        });

    // =========================================================================
    // Queries
    // =========================================================================

    server.register_tool(
        "query_style_profile",
        "Get a composer's complete style profile",
        {{"composer_id", "integer"}},
        [session](const json& params) -> json {
            auto cid = ComposerProfileId{
                detail::checked_integer_or<std::uint64_t>(params, "composer_id", 0, "composer id")};
            auto r = query_style_profile(session->corpus, cid);
            if (!r) return error_response("query failed: composer not found");

            const auto* sp = *r;
            const auto& composer = session->corpus.composers.at(cid.value);
            return {{"composer_id", cid.value},
                    {"name", composer.name},
                    {"work_count", composer.works.size()},
                    {"sample_size", sp->sample_size},
                    {"confidence", sp->confidence},
                    {"confidence_interpretation",
                     "sample-size heuristic, not calibrated analytical accuracy"},
                    {"profile", style_profile_to_json(composer.style_profile)},
                    {"availability", profile_availability(session->corpus, composer)},
                    {"harmonic_vocabulary_size", sp->harmonic_profile.chord_vocabulary_size},
                    {"signature_pattern_count", sp->signature_patterns.size()}};
        });

    server.register_tool("find_examples",
                         "Find passages matching analytical criteria in a composer's corpus",
                         {{"composer_id", "integer"}, {"criterion", "string"}},
                         [session](const json& params) -> json {
                             auto cid = ComposerProfileId{detail::checked_integer_or<std::uint64_t>(
                                 params, "composer_id", 0, "composer id")};
                             auto criterion = params.value("criterion", "");
                             if (criterion.empty()) return error_response("criterion is required");

                             auto examples = find_examples(session->corpus, cid, criterion);
                             json arr = json::array();
                             for (const auto& e : examples)
                                 arr.push_back(example_j(e));
                             return {{"examples", arr},
                                     {"count", examples.size()},
                                     {"method", "all_significant_tokens_in_annotated_section"},
                                     {"relevance_interpretation",
                                      "lexical match coverage, not calibrated semantic relevance"}};
                         });

    server.register_tool(
        "get_progression_examples",
        "Find examples of a specific chord progression in a composer's corpus",
        {{"composer_id", "integer"}, {"roman_numerals", "array of strings"}},
        [session](const json& params) -> json {
            auto cid = ComposerProfileId{
                detail::checked_integer_or<std::uint64_t>(params, "composer_id", 0, "composer id")};
            if (!params.contains("roman_numerals") || !params["roman_numerals"].is_array())
                return error_response("roman_numerals array is required");

            std::vector<std::string> rn;
            for (const auto& v : params["roman_numerals"])
                rn.push_back(v.get<std::string>());

            auto examples = get_progression_examples(session->corpus, cid, rn);
            json arr = json::array();
            for (const auto& e : examples)
                arr.push_back(example_j(e));
            return {{"examples", arr}, {"count", examples.size()}};
        });

    server.register_tool(
        "get_formal_template",
        "Get typical formal proportions and the tonal plans for a form type from a composer",
        {{"composer_id", "integer"}, {"form_type", "integer (FormClassification enum)"}},
        [session](const json& params) -> json {
            auto cid = ComposerProfileId{
                detail::checked_integer_or<std::uint64_t>(params, "composer_id", 0, "composer id")};
            const auto ft_int =
                detail::checked_integer_or<int>(params, "form_type", -1, "form type");
            auto ft = form_from_int(ft_int);
            if (!ft) return error_response("invalid form_type: " + std::to_string(ft_int));

            auto r = get_formal_template(session->corpus, cid, *ft);
            if (!r) return error_response("query failed: composer not found");

            const auto& fp = *r;
            json j = {{"composer_id", cid.value},
                      {"preferred_form_count", fp.preferred_forms.size()},
                      {"average_work_length", fp.average_work_length},
                      {"climax_placement", fp.climax_placement},
                      {"section_proportions", fp.section_proportions}};
            json plans = json::array();
            for (const auto id : session->corpus.composers.at(cid.value).works) {
                const IngestedWork& work = session->corpus.works.at(id.value);
                if (!work.analysis_complete || work.analysis.formal_analysis.form_type != *ft)
                    continue;
                plans.push_back({{"work_id", id.value},
                                 {"tonal_plan",
                                  work_analysis_to_json(work.analysis)
                                      .at("formal_analysis")
                                      .at("tonal_plan")}});
            }
            j["work_count"] = plans.size();
            j["tonal_plans"] = std::move(plans);
            if (fp.development_proportion) j["development_proportion"] = *fp.development_proportion;
            return j;
        });

    server.register_tool(
        "query_how_would_x_handle",
        "Get insights for a described compositional situation from a composer's corpus",
        {{"composer_id", "integer"},
         {"situation", "string"},
         {"focus", "array of strings (analytical domains listed first, optional)"}},
        [session](const json& params) -> json {
            auto cid = ComposerProfileId{
                detail::checked_integer_or<std::uint64_t>(params, "composer_id", 0, "composer id")};
            auto situation = params.value("situation", "");
            if (situation.empty()) return error_response("situation is required");

            const auto focus = params.value("focus", std::vector<std::string>{});
            auto r = how_would_x_handle(session->corpus, cid, situation, focus);
            if (!r) return error_response("query failed: composer not found");

            const auto& result = *r;
            json examples = json::array();
            for (const auto& e : result.relevant_examples)
                examples.push_back(example_j(e));

            json tendencies = json::array();
            for (const auto& t : result.statistical_tendencies) {
                tendencies.push_back({{"domain", t.domain},
                                      {"observation", t.observation},
                                      {"confidence", t.confidence},
                                      {"supporting_examples_count", t.supporting_examples_count}});
            }

            return {{"relevant_examples", examples},
                    {"statistical_tendencies", tendencies},
                    {"signature_patterns", signatures_j(result.signature_patterns)},
                    {"available", !result.relevant_examples.empty()},
                    {"statistics_available", !result.statistical_tendencies.empty()},
                    {"statistics_unavailable_reason",
                     !result.statistical_tendencies.empty()
                         ? json(nullptr)
                         : json("No complete finite nonnegative per-bar observations support the "
                                "matching passages")},
                    {"method", "annotated_section_lexical_match_and_matched_bar_aggregation"},
                    {"confidence_interpretation",
                     "arithmetic aggregation of supplied observations; not calibrated musical or "
                     "statistical confidence"},
                    {"unavailable_reason",
                     !result.relevant_examples.empty()
                         ? json(nullptr)
                         : json("No annotated section matches all significant query tokens; no "
                                "contextual inference is available")}};
        });

    // =========================================================================
    // Corpus-Level
    // =========================================================================

    mcp_detail::register_read_report_tool(server,
                                          "validate_corpus",
                                          "Validate the entire corpus and return diagnostics",
                                          {{"type", "object"}, {"properties", json::object()}},
                                          [session](const json& /*params*/) -> json {
                                              auto diags = validate_corpus(session->corpus);
                                              json arr = json::array();
                                              for (const auto& d : diags)
                                                  arr.push_back(mcp_detail::encode_diagnostic(d));

                                              bool valid = true;
                                              bool loadable = true;
                                              for (const auto& d : diags) {
                                                  if (d.severity == ValidationSeverity::Error)
                                                      valid = false;
                                                  if (blocks_corpus_load(d)) loadable = false;
                                              }

                                              // valid: no Error diagnostic of any kind. loadable:
                                              // no structural error, so the saved corpus reloads.
                                              return {{"valid", valid},
                                                      {"loadable", loadable},
                                                      {"diagnostics", arr},
                                                      {"count", diags.size()}};
                                          });

    server.register_tool(
        "list_composer_profiles",
        "List composer identities and sample sizes in ID order. Pass next_after_id as after_id.",
        {{"after_id", "integer exclusive composer ID (optional)"},
         {"limit", "integer 1..200 (optional, default 50)"},
         {"name_contains", "string case-sensitive substring (optional)"}},
        [session](const json& params) -> json {
            const auto name = params.value("name_contains", "");
            return catalogue_page(
                params,
                session->corpus.composers,
                "composers",
                [&](const ComposerProfile& profile) { return profile.name.contains(name); },
                [](const ComposerProfile& profile) {
                    json item = {{"composer_id", profile.id.value},
                                 {"name", profile.name},
                                 {"work_count", profile.works.size()},
                                 {"sample_size", profile.style_profile.sample_size}};
                    if (profile.birth_year) item["birth_year"] = *profile.birth_year;
                    if (profile.death_year) item["death_year"] = *profile.death_year;
                    if (profile.tradition) item["tradition"] = *profile.tradition;
                    if (!profile.tags.empty()) item["tags"] = profile.tags;
                    return item;
                });
        });

    server.register_tool(
        "list_corpus_works",
        "List work metadata in ID order without scores. Pass next_after_id as after_id.",
        {{"after_id", "integer exclusive work ID (optional)"},
         {"limit", "integer 1..200 (optional, default 50)"},
         {"composer_id", "integer owner, 0 for unassigned (optional)"}},
        [session](const json& params) -> json {
            const auto owner =
                detail::checked_integer_or<std::uint64_t>(params, "composer_id", 0, "composer id");
            if (owner && !session->corpus.composers.contains(owner))
                return error_response("composer not found");
            return catalogue_page(
                params,
                session->corpus.works,
                "works",
                [&](const IngestedWork& work) {
                    return !params.contains("composer_id") || work.metadata.composer.value == owner;
                },
                [](const IngestedWork& work) {
                    return json{{"work_id", work.id.value},
                                {"metadata", work_metadata_to_json(work.metadata)},
                                {"analysis_complete", work.analysis_complete}};
                });
        });

    server.register_tool(
        "get_corpus_json",
        "Get the full corpus. For large corpora use list_composer_profiles, list_corpus_works, "
        "or workspace_save to persist everything.",
        {},
        [session](const json& /*params*/) -> json { return corpus_to_json(session->corpus); });

    // =========================================================================
    // Ingestion
    // =========================================================================

    server.register_tool(
        "ingest_midi",
        "Ingest a MIDI file into the corpus (base64-encoded binary)",
        with_metadata_fields(
            {{"midi_base64", "string"},
             {"title", "string"},
             {"composer_id", "integer"},
             {"quantise_grid", "integer divisions per whole note, 1..65535 (optional)"}}),
        [session](const json& params) -> json {
            WorkIngestion ingestion(*session);
            return ingestion.publish(ingestion.add(params, "midi"));
        });

    server.register_tool(
        "ingest_musicxml",
        "Ingest a MusicXML document into the corpus",
        with_metadata_fields(
            {{"musicxml", "string"}, {"title", "string"}, {"composer_id", "integer"}}),
        [session](const json& params) -> json {
            WorkIngestion ingestion(*session);
            return ingestion.publish(ingestion.add(params, "musicxml"));
        });

    server.register_tool(
        "ingest_batch",
        "Ingest multiple works. Each receipt names the new work or the entry's error.",
        {{"works",
          "array of {title, composer_id, format (midi, musicxml or metadata), midi_base64 (legacy "
          "data), musicxml or, for a catalogue entry without a score, source_format; "
          "quantise_grid?, instrumentation?, opus?, year_composed?, genre?, "
          "source_description?, is_reduction?, original_instrumentation?, movement?, "
          "work_identifier?, tags?}"}},
        [session](const json& params) -> json {
            WorkIngestion ingestion(*session);
            json results = json::array();
            for (const auto& entry : params.at("works")) {
                json receipt;
                try {
                    const auto format = entry.is_object() ? entry.value("format", "") : "";
                    const auto unknown = unknown_batch_field(entry);
                    receipt =
                        unknown
                            ? error_response("works entry has the unknown field '" + *unknown + "'")
                            : ingestion.add(entry, format, true);
                } catch (const json::exception& error) {
                    receipt = error_response(error.what());
                }
                if (receipt.contains("error"))
                    receipt["title"] = entry.contains("title") && entry.at("title").is_string()
                                           ? entry.at("title")
                                           : json("");
                results.push_back(std::move(receipt));
            }
            return ingestion.publish({{"count", results.size()}, {"results", std::move(results)}});
        });
}

} // namespace sunny::infrastructure
