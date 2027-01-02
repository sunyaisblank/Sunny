/** The version 3 workspace file: one line per work record between a fixed frame.
 *
 *   {"format":"sunny-workspace","version":3,
 *   "corpus":{composers},"counters":{...},...,      (every field that is not a work)
 *   "works":[
 *   ["<id>","<sha256 of the record>",{record}],     (ascending id; no comma on the last)
 *   ],
 *   "digest":"<sha256 of the envelope and each id and record sha256>"}
 *
 * The whole file is one JSON object, so a reader of a field such as
 * native_realization finds it where versions 1 and 2 have it. The second line is
 * the envelope object without its braces.
 *
 * The fixed lines are compared byte for byte, the envelope and every id and
 * record hash enter the digest and every record matches its own hash, so the
 * digest identifies the whole file. Internal to the workspace codec. */
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <istream>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <sunny/core/corpus/document.hpp>
#include <vector>

namespace sunny::infrastructure::workspace_detail {

inline constexpr std::string_view frame_header = "{\"format\":\"sunny-workspace\",\"version\":3,\n";

/** Longest accepted lines, checked while reading and before writing. */
inline constexpr std::size_t maximum_envelope_bytes = std::size_t{1} << 30;
inline constexpr std::size_t maximum_record_bytes = std::size_t{1} << 28;

[[nodiscard]] std::string sha256(std::string_view bytes);

/** Parse text that repeats no field name within an object. */
[[nodiscard]] nlohmann::json parse_unique(std::string_view text);

/** Run task(0..count-1) on at most hardware_concurrency threads, all joined
 * before return. Rethrows the error of the lowest failing index. */
void parallel_for(std::size_t count, const std::function<void(std::size_t)>& task);

/** The record of a work, proven to decode back to the same work. */
[[nodiscard]] core::WorkRecord encode_record(const core::IngestedWork& work);

/** Check a record against its hash and decode it. */
[[nodiscard]] core::StoredWork
decode_record(std::string text, std::string sha256, std::uint64_t id);

[[nodiscard]] std::string
frame_digest(std::string_view envelope,
             const std::vector<std::pair<std::uint64_t, std::string>>& records);

/** The bytes that stand before a record's text on its line. */
[[nodiscard]] std::string record_prefix(std::uint64_t id, std::string_view sha256);

struct FramedRecord {
    std::uint64_t id = 0;
    std::string sha256;
    std::string text;
};

struct Frame {
    std::string envelope;
    std::vector<FramedRecord> records;
    std::string digest;
};

/** Read a version 3 file. The frame, the order of the records and the digest
 * are checked here; each record's own hash is for decode_record to check. */
[[nodiscard]] Frame read_frame(std::istream& file);

/** Read a version 3 file in bounded pieces, checking everything read_frame and
 * every record hash check, and hand each checked byte to `emit` in order.
 * Returns the file's digest. Holds a few records at a time. */
[[nodiscard]] std::string verify_frame(std::istream& file,
                                       const std::function<void(std::string_view)>& emit = {});

/** Whether the stream begins a version 3 file. Leaves it at its start. */
[[nodiscard]] bool is_framed(std::istream& file);

} // namespace sunny::infrastructure::workspace_detail
