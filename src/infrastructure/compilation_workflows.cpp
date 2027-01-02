/**
 * @file compilation_workflows.cpp
 * @brief Infrastructure compilation workflow wrappers — implementation
 *
 */

#include <sunny/core/corpus/workflows.hpp>
#include <sunny/infrastructure/compilation_workflows.hpp>

namespace sunny::infrastructure {

using namespace sunny::core;

sunny::core::Result<sunny::infrastructure::formats::MusicXmlCompilationResult>
compile_to_musicxml(const sunny::core::Score& score) {
    return sunny::infrastructure::formats::compile_score_to_musicxml(score);
}

sunny::core::Result<sunny::infrastructure::formats::LilyPondCompilationResult>
compile_to_lilypond(const sunny::core::Score& score) {
    return sunny::infrastructure::formats::compile_score_to_lilypond(score);
}

namespace {
Result<IngestedWorkId> publish_ingestion(CorpusDatabase& corpus,
                                         ComposerProfileId composer_id,
                                         Result<IngestedWork> result) {
    if (!result) return std::unexpected(result.error());
    const auto id = result->id;
    result->metadata.composer = composer_id;
    std::map<std::uint64_t, IngestedWork> additions;
    additions.emplace(id.value, std::move(*result));
    auto appended = append_ingested_works(corpus, std::move(additions));
    if (!appended) return std::unexpected(appended.error());
    return id;
}
} // namespace

Result<IngestedWorkId> ingest_midi(CorpusDatabase& corpus,
                                   std::span<const std::uint8_t> data,
                                   IngestedWorkId id,
                                   ComposerProfileId composer_id,
                                   const sunny::infrastructure::corpus::IngestionOptions& options) {
    if (!corpus.composers.contains(composer_id.value))
        return std::unexpected(ErrorCode::CorpusNotFound);
    if (corpus.works.contains(id.value)) return std::unexpected(ErrorCode::CorpusDuplicateId);

    return publish_ingestion(
        corpus, composer_id, sunny::infrastructure::corpus::ingest_midi(data, id, options));
}

Result<IngestedWorkId>
ingest_musicxml(CorpusDatabase& corpus,
                std::string_view xml,
                IngestedWorkId id,
                ComposerProfileId composer_id,
                const sunny::infrastructure::corpus::IngestionOptions& options) {
    if (!corpus.composers.contains(composer_id.value))
        return std::unexpected(ErrorCode::CorpusNotFound);
    if (corpus.works.contains(id.value)) return std::unexpected(ErrorCode::CorpusDuplicateId);

    return publish_ingestion(
        corpus, composer_id, sunny::infrastructure::corpus::ingest_musicxml(xml, id, options));
}

} // namespace sunny::infrastructure
