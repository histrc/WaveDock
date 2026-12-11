#include "protocol/ProtocolParser.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <string_view>

namespace wavedock {

static_assert(sizeof(float) == 4 &&
              std::numeric_limits<float>::is_iec559 &&
              std::endian::native == std::endian::little,
              "JustFloat requires little-endian IEEE 754 binary32 floats");

namespace {

constexpr size_t kMaxTextLineBytes = 4096;
constexpr size_t kMaxChannelsPerFrame = 64;
constexpr size_t kMaxKeyBytes = 64;
constexpr size_t kJustFloatTailSize = 4;
constexpr std::array<uint8_t, kJustFloatTailSize> kJustFloatTail = {0x00, 0x00, 0x80, 0x7F};

std::string_view trim_sv(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool parse_double_exact(std::string_view sv, double& out) {
    sv = trim_sv(sv);
    if (sv.empty()) {
        return false;
    }
    const char* begin = sv.data();
    const char* end = sv.data() + sv.size();
    if (*begin == '+') {
        ++begin;
        if (begin == end || *begin == '-' || *begin == '+') {
            return false;
        }
    }
    double val = 0.0;
    auto [ptr, ec] = std::from_chars(begin, end, val);
    if (ec != std::errc{} || ptr != end || !std::isfinite(val)) {
        return false;
    }
    out = val;
    return true;
}

bool is_valid_kv_key(std::string_view key) {
    if (key.empty() || key.size() > kMaxKeyBytes) {
        return false;
    }
    size_t i = 0;
    while (i < key.size()) {
        const uint8_t b0 = static_cast<uint8_t>(key[i]);
        if (b0 < 0x80) {
            if (b0 < 0x20 || b0 == 0x7F || b0 == '=' || b0 == ':') {
                return false;
            }
            ++i;
            continue;
        }
        if ((b0 & 0xE0) == 0xC0) {
            if (b0 < 0xC2 || i + 1 >= key.size()) {
                return false;
            }
            const uint8_t b1 = static_cast<uint8_t>(key[i + 1]);
            if ((b1 & 0xC0) != 0x80) {
                return false;
            }
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0) {
            if (i + 2 >= key.size()) {
                return false;
            }
            const uint8_t b1 = static_cast<uint8_t>(key[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(key[i + 2]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) {
                return false;
            }
            if ((b0 == 0xE0 && b1 < 0xA0) || (b0 == 0xED && b1 >= 0xA0)) {
                return false;
            }
            i += 3;
        } else if ((b0 & 0xF8) == 0xF0) {
            if (b0 > 0xF4 || i + 3 >= key.size()) {
                return false;
            }
            const uint8_t b1 = static_cast<uint8_t>(key[i + 1]);
            const uint8_t b2 = static_cast<uint8_t>(key[i + 2]);
            const uint8_t b3 = static_cast<uint8_t>(key[i + 3]);
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) {
                return false;
            }
            if ((b0 == 0xF0 && b1 < 0x90) || (b0 == 0xF4 && b1 > 0x8F)) {
                return false;
            }
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

bool decode_justfloat_payload(const uint8_t* ptr, size_t payload_bytes, ParsedFrame& out) {
    if (payload_bytes == 0 ||
        (payload_bytes % sizeof(float)) != 0 ||
        payload_bytes > kMaxChannelsPerFrame * sizeof(float)) {
        return false;
    }
    const size_t count = payload_bytes / sizeof(float);
    out.values.clear();
    out.names.clear();
    out.is_keyed = false;
    out.values.reserve(count);

    for (size_t i = 0; i < count; ++i) {
        float f = 0.0f;
        std::memcpy(&f, ptr + i * sizeof(float), sizeof(float));
        if (!std::isfinite(f)) {
            out.values.clear();
            return false;
        }
        out.values.push_back(static_cast<double>(f));
    }
    return true;
}

} // namespace

const char* protocol_display_name(ProtocolType type) noexcept {
    switch (type) {
    case ProtocolType::FireWater: return "FireWater (CSV)";
    case ProtocolType::JustFloat: return "JustFloat (Float32)";
    case ProtocolType::KeyValue:  return "KeyValue (键值对)";
    case ProtocolType::RawText:   return "RawText (纯文本)";
    }
    return "FireWater (CSV)";
}

void ProtocolParser::set_protocol(ProtocolType type) {
    if (protocol_ != type) {
        protocol_ = type;
        notify_discontinuity();
    }
}

void ProtocolParser::notify_discontinuity(bool discard_first_line) {
    buffer_.clear();
    read_pos_ = 0;
    discarding_oversize_line_ = false;
    discard_until_newline_ = discard_first_line;
    jf_synced_ = false;
    jf_expected_channels_ = 0;
}

void ProtocolParser::reset() {
    notify_discontinuity(false);
    jf_last_channels_ = 0;
    valid_frames_ = 0;
    dropped_bytes_ = 0;
}

void ProtocolParser::compact_buffer() {
    if (read_pos_ == 0) {
        return;
    }
    if (read_pos_ >= buffer_.size()) {
        buffer_.clear();
        read_pos_ = 0;
    } else {
        buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<ptrdiff_t>(read_pos_));
        read_pos_ = 0;
    }
}

size_t ProtocolParser::feed(std::span<const uint8_t> bytes,
                            const std::function<void(const ParsedFrame&)>& on_frame) {
    if (protocol_ == ProtocolType::RawText) {
        notify_discontinuity();
        return 0;
    }

    if (!bytes.empty()) {
        buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
    }
    if (read_pos_ >= buffer_.size()) {
        compact_buffer();
        return 0;
    }

    size_t frames = 0;
    switch (protocol_) {
    case ProtocolType::FireWater:
        frames = parse_firewater(on_frame);
        break;
    case ProtocolType::JustFloat:
        frames = parse_justfloat(on_frame);
        break;
    case ProtocolType::KeyValue:
        frames = parse_keyvalue(on_frame);
        break;
    case ProtocolType::RawText:
        break;
    }

    compact_buffer();
    return frames;
}

bool ProtocolParser::next_text_line(std::string_view& out_line) {
    while (read_pos_ < buffer_.size()) {
        if (discard_until_newline_) {
            auto nl = std::find(buffer_.begin() + static_cast<ptrdiff_t>(read_pos_),
                                buffer_.end(), static_cast<uint8_t>('\n'));
            if (nl == buffer_.end()) {
                dropped_bytes_ += (buffer_.size() - read_pos_);
                read_pos_ = buffer_.size();
                return false;
            }
            const size_t nl_idx = static_cast<size_t>(std::distance(buffer_.begin(), nl));
            dropped_bytes_ += (nl_idx + 1 - read_pos_);
            read_pos_ = nl_idx + 1;
            discard_until_newline_ = false;
            discarding_oversize_line_ = false;
            continue;
        }

        auto nl = std::find(buffer_.begin() + static_cast<ptrdiff_t>(read_pos_),
                            buffer_.end(), static_cast<uint8_t>('\n'));
        if (nl == buffer_.end()) {
            const size_t rem = buffer_.size() - read_pos_;
            if (discarding_oversize_line_ || rem > kMaxTextLineBytes) {
                dropped_bytes_ += rem;
                read_pos_ = buffer_.size();
                discarding_oversize_line_ = true;
            }
            return false;
        }

        const size_t nl_idx = static_cast<size_t>(std::distance(buffer_.begin(), nl));
        const size_t line_len = nl_idx - read_pos_;
        if (discarding_oversize_line_ || line_len > kMaxTextLineBytes) {
            dropped_bytes_ += (nl_idx + 1 - read_pos_);
            read_pos_ = nl_idx + 1;
            discarding_oversize_line_ = false;
            continue;
        }

        out_line = std::string_view(
            reinterpret_cast<const char*>(buffer_.data() + read_pos_), line_len);
        read_pos_ = nl_idx + 1;
        return true;
    }
    return false;
}

size_t ProtocolParser::parse_firewater(const std::function<void(const ParsedFrame&)>& on_frame) {
    size_t frames = 0;
    std::string_view line;

    while (next_text_line(line)) {
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        line = trim_sv(line);
        if (line.empty()) {
            continue;
        }

        // FireWater allows an optional prefix before ':' (e.g. "samples:1.0,2.0").
        size_t colon = line.find(':');
        if (colon != std::string_view::npos) {
            line = trim_sv(line.substr(colon + 1));
            if (line.empty()) {
                continue;
            }
        }

        ParsedFrame frame;
        bool line_ok = true;
        bool has_finite = false;

        if (line.find(',') != std::string_view::npos) {
            std::vector<std::string_view> tokens;
            tokens.reserve(16);
            size_t i = 0;
            while (i <= line.size()) {
                size_t next = line.find(',', i);
                if (next == std::string_view::npos) {
                    tokens.push_back(trim_sv(line.substr(i)));
                    break;
                }
                tokens.push_back(trim_sv(line.substr(i, next - i)));
                i = next + 1;
            }
            if (!tokens.empty() && tokens.back().empty()) {
                tokens.pop_back();
            }
            for (std::string_view tok : tokens) {
                if (tok.empty()) {
                    // Middle empty field (e.g. "1,,3") preserves column alignment via NaN.
                    if (frame.values.size() < kMaxChannelsPerFrame) {
                        frame.values.push_back(std::numeric_limits<double>::quiet_NaN());
                    }
                } else {
                    double v = 0.0;
                    if (!parse_double_exact(tok, v)) {
                        line_ok = false;
                        break;
                    }
                    has_finite = true;
                    if (frame.values.size() < kMaxChannelsPerFrame) {
                        frame.values.push_back(v);
                    }
                }
            }
        } else {
            size_t i = 0;
            while (i < line.size()) {
                while (i < line.size() &&
                       (line[i] == ';' || line[i] == '\t' || line[i] == ' ')) {
                    ++i;
                }
                if (i >= line.size()) {
                    break;
                }
                size_t next = i;
                while (next < line.size() &&
                       line[next] != ';' && line[next] != '\t' && line[next] != ' ') {
                    ++next;
                }
                double v = 0.0;
                if (!parse_double_exact(line.substr(i, next - i), v)) {
                    line_ok = false;
                    break;
                }
                has_finite = true;
                if (frame.values.size() < kMaxChannelsPerFrame) {
                    frame.values.push_back(v);
                }
                i = next;
            }
        }

        if (line_ok && has_finite && !frame.values.empty()) {
            ++frames;
            ++valid_frames_;
            if (on_frame) {
                on_frame(frame);
            }
        }
    }

    return frames;
}

size_t ProtocolParser::parse_justfloat(const std::function<void(const ParsedFrame&)>& on_frame) {
    size_t frames = 0;
    ParsedFrame frame;
    ParsedFrame frame2;

    auto try_lock_at = [&](size_t start,
                           size_t payload_bytes,
                           ParsedFrame& f1,
                           ParsedFrame& f2) -> bool {
        if (payload_bytes < sizeof(float) ||
            (payload_bytes % sizeof(float)) != 0 ||
            payload_bytes > kMaxChannelsPerFrame * sizeof(float)) {
            return false;
        }
        const size_t frame_total = payload_bytes + kJustFloatTailSize;
        const size_t tail1 = start + payload_bytes;
        const size_t frame2_start = start + frame_total;
        const size_t tail2 = frame2_start + payload_bytes;
        if (tail2 + kJustFloatTailSize > buffer_.size()) {
            return false;
        }
        const uint8_t* data = buffer_.data();
        if (std::memcmp(data + tail1, kJustFloatTail.data(), kJustFloatTailSize) != 0 ||
            std::memcmp(data + tail2, kJustFloatTail.data(), kJustFloatTailSize) != 0) {
            return false;
        }
        return decode_justfloat_payload(data + start, payload_bytes, f1) &&
               decode_justfloat_payload(data + frame2_start, payload_bytes, f2);
    };

    constexpr size_t kMaxFrameTotal = kMaxChannelsPerFrame * sizeof(float) + kJustFloatTailSize;
    constexpr size_t kMaxSyncWindow = 2 * kMaxFrameTotal;
    std::vector<size_t> tails;
    bool tails_scanned = false;
    size_t first_tail = 0;

    while ((buffer_.size() - read_pos_) >= kJustFloatTailSize) {
        const size_t avail = buffer_.size() - read_pos_;

        if (jf_synced_ && jf_expected_channels_ > 0) {
            const size_t expected_payload = jf_expected_channels_ * sizeof(float);
            const size_t expected_total = expected_payload + kJustFloatTailSize;
            if (avail < expected_total) {
                break;
            }
            const uint8_t* ptr = buffer_.data() + read_pos_;
            if (std::memcmp(ptr + expected_payload, kJustFloatTail.data(), kJustFloatTailSize) == 0 &&
                decode_justfloat_payload(ptr, expected_payload, frame)) {
                ++frames;
                ++valid_frames_;
                read_pos_ += expected_total;
                if (on_frame) {
                    on_frame(frame);
                }
                continue;
            }
            // Tail not at expected aligned boundary -> drop into 2-frame candidate resync.
            jf_synced_ = false;
            jf_last_channels_ = jf_expected_channels_;
            jf_expected_channels_ = 0;
        }

        if (!tails_scanned) {
            for (size_t pos = read_pos_; pos <= buffer_.size() - kJustFloatTailSize; ++pos) {
                if (std::memcmp(buffer_.data() + pos, kJustFloatTail.data(), kJustFloatTailSize) == 0) {
                    tails.push_back(pos);
                }
            }
            tails_scanned = true;
        }
        while (first_tail < tails.size() && tails[first_tail] < read_pos_) {
            ++first_tail;
        }

        struct Candidate {
            size_t start = 0;
            size_t payload = 0;

            bool precedes(const Candidate& other) const {
                return other.payload == 0 || start < other.start ||
                       (start == other.start && payload < other.payload);
            }
        };
        Candidate best_any;
        Candidate best_preferred;
        for (size_t i = first_tail; i < tails.size(); ++i) {
            const size_t tail1 = tails[i];
            // A later tail cannot yield an earlier start or a preferred match in this window.
            if (best_any.payload != 0 && tail1 - best_any.start > kMaxSyncWindow) {
                break;
            }
            for (size_t j = i + 1; j < tails.size(); ++j) {
                const size_t frame_total = tails[j] - tail1;
                if (frame_total > kMaxFrameTotal) {
                    break;
                }
                if (frame_total < sizeof(float) + kJustFloatTailSize ||
                    frame_total % sizeof(float) != 0) {
                    continue;
                }
                const size_t payload = frame_total - kJustFloatTailSize;
                if (tail1 - read_pos_ < payload) {
                    continue;
                }
                const Candidate candidate{tail1 - payload, payload};
                const bool improves_any = candidate.precedes(best_any);
                const bool improves_preferred = payload / sizeof(float) == jf_last_channels_ &&
                                                candidate.precedes(best_preferred);
                if ((improves_any || improves_preferred) &&
                    try_lock_at(candidate.start, payload, frame, frame2)) {
                    if (improves_any) {
                        best_any = candidate;
                    }
                    if (improves_preferred) {
                        best_preferred = candidate;
                    }
                }
            }
        }

        if (best_any.payload != 0) {
            const Candidate match = best_preferred.payload != 0 &&
                                    best_preferred.start - best_any.start <= kMaxFrameTotal
                                        ? best_preferred : best_any;
            const size_t matched_start = match.start;
            try_lock_at(matched_start, match.payload, frame, frame2);
            dropped_bytes_ += matched_start - read_pos_;
            const size_t frame_total = match.payload + kJustFloatTailSize;
            read_pos_ = matched_start + 2 * frame_total;
            jf_synced_ = true;
            jf_expected_channels_ = frame.values.size();
            jf_last_channels_ = jf_expected_channels_;
            frames += 2;
            valid_frames_ += 2;
            if (on_frame) {
                on_frame(frame);
                on_frame(frame2);
            }
            continue;
        }

        if (avail > kMaxSyncWindow) {
            const size_t drop = avail - kMaxSyncWindow;
            read_pos_ += drop;
            dropped_bytes_ += drop;
        }
        break;
    }

    return frames;
}

size_t ProtocolParser::parse_keyvalue(const std::function<void(const ParsedFrame&)>& on_frame) {
    size_t frames = 0;
    std::string_view line;

    while (next_text_line(line)) {
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        line = trim_sv(line);
        if (line.empty()) {
            continue;
        }

        ParsedFrame frame;
        frame.is_keyed = true;
        const bool has_comma = (line.find(',') != std::string_view::npos);
        bool line_ok = true;
        size_t i = 0;

        while (i < line.size()) {
            std::string_view tok;
            if (has_comma) {
                size_t next = line.find(',', i);
                if (next == std::string_view::npos) {
                    next = line.size();
                }
                tok = line.substr(i, next - i);
                i = next + 1;
            } else {
                while (i < line.size() &&
                       (line[i] == ';' || line[i] == '\t' || line[i] == ' ')) {
                    ++i;
                }
                if (i >= line.size()) {
                    break;
                }
                size_t next = i;
                while (next < line.size() &&
                       line[next] != ';' && line[next] != '\t' && line[next] != ' ') {
                    ++next;
                }
                tok = line.substr(i, next - i);
                i = next;
            }

            tok = trim_sv(tok);
            if (tok.empty()) {
                continue;
            }
            const size_t sep = tok.find_first_of("=:");
            if (sep == std::string_view::npos) {
                line_ok = false;
                break;
            }
            std::string_view key = trim_sv(tok.substr(0, sep));
            std::string_view val_sv = trim_sv(tok.substr(sep + 1));
            double val = 0.0;
            if (!is_valid_kv_key(key) || !parse_double_exact(val_sv, val)) {
                line_ok = false;
                break;
            }

            // Deduplicate duplicate keys in the same line (last-value-wins).
            auto dup = std::find(frame.names.begin(), frame.names.end(), key);
            if (dup != frame.names.end()) {
                const size_t idx = static_cast<size_t>(std::distance(frame.names.begin(), dup));
                frame.values[idx] = val;
            } else if (frame.names.size() < kMaxChannelsPerFrame) {
                frame.names.emplace_back(key);
                frame.values.push_back(val);
            }
        }

        if (line_ok && !frame.values.empty()) {
            ++frames;
            ++valid_frames_;
            if (on_frame) {
                on_frame(frame);
            }
        }
    }

    return frames;
}

} // namespace wavedock
