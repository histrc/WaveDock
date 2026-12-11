#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace wavedock {

enum class ProtocolType {
    FireWater = 0,
    JustFloat,
    KeyValue,
    RawText
};

const char* protocol_display_name(ProtocolType type) noexcept;

struct ParsedFrame {
    std::vector<double> values;
    std::vector<std::string> names;
    bool is_keyed = false;
};

/**
 * Incremental protocol decoder supporting VOFA+ FireWater, JustFloat,
 * KeyValue, and RawText modes across arbitrary chunk boundaries.
 */
class ProtocolParser {
public:
    void set_protocol(ProtocolType type);
    ProtocolType protocol() const noexcept { return protocol_; }

    /**
     * Clears framing buffers and sync state (e.g., on RX discontinuity/overflow)
     * while preserving cumulative frame/drop counters.
     * When discard_first_line is true, the first incomplete text line up to '\n'
     * is skipped before decoding FireWater / KeyValue frames.
     */
    void notify_discontinuity(bool discard_first_line = false);

    void reset();

    /**
     * Feeds raw bytes into the parser and invokes on_frame for each complete valid frame.
     * Returns the number of valid frames extracted during this call.
     */
    size_t feed(std::span<const uint8_t> bytes,
                const std::function<void(const ParsedFrame&)>& on_frame);

    uint64_t valid_frames() const noexcept { return valid_frames_; }
    uint64_t dropped_bytes() const noexcept { return dropped_bytes_; }

private:
    bool next_text_line(std::string_view& out_line);
    size_t parse_firewater(const std::function<void(const ParsedFrame&)>& on_frame);
    size_t parse_justfloat(const std::function<void(const ParsedFrame&)>& on_frame);
    size_t parse_keyvalue(const std::function<void(const ParsedFrame&)>& on_frame);
    void compact_buffer();

    ProtocolType protocol_ = ProtocolType::FireWater;
    std::vector<uint8_t> buffer_;
    size_t read_pos_ = 0;
    bool discarding_oversize_line_ = false;
    bool discard_until_newline_ = false;
    bool jf_synced_ = false;
    size_t jf_expected_channels_ = 0;
    size_t jf_last_channels_ = 0;
    uint64_t valid_frames_ = 0;
    uint64_t dropped_bytes_ = 0;
};

} // namespace wavedock
