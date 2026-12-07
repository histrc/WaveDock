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
        if (begin == end) {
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

void ProtocolParser::notify_discontinuity() {
    buffer_.clear();
    read_pos_ = 0;
    discarding_oversize_line_ = false;
    jf_synced_ = false;
    jf_expected_channels_ = 0;
}

void ProtocolParser::reset() {
    notify_discontinuity();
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
            if (tokens.size() > kMaxChannelsPerFrame) {
                tokens.resize(kMaxChannelsPerFrame);
            }
            for (std::string_view tok : tokens) {
                if (tok.empty()) {
                    // Middle empty field (e.g. "1,,3") preserves column alignment via NaN.
                    frame.values.push_back(std::numeric_limits<double>::quiet_NaN());
                } else {
                    double v = 0.0;
                    if (!parse_double_exact(tok, v)) {
                        line_ok = false;
                        break;
                    }
                    has_finite = true;
                    frame.values.push_back(v);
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
                if (frame.values.size() >= kMaxChannelsPerFrame) {
                    break;
                }
                double v = 0.0;
                if (!parse_double_exact(line.substr(i, next - i), v)) {
                    line_ok = false;
                    break;
                }
                has_finite = true;
                frame.values.push_back(v);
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
            // Tail not at expected aligned boundary -> drop into resync scan.
            jf_synced_ = false;
            jf_expected_channels_ = 0;
        }

        auto it = std::search(buffer_.begin() + static_cast<ptrdiff_t>(read_pos_),
                              buffer_.end(),
                              kJustFloatTail.begin(), kJustFloatTail.end());
        if (it == buffer_.end()) {
            constexpr size_t kMaxKeep = kMaxChannelsPerFrame * sizeof(float) + kJustFloatTailSize - 1;
            if (avail > kMaxKeep) {
                const size_t drop = avail - kMaxKeep;
                read_pos_ += drop;
                dropped_bytes_ += drop;
            }
            break;
        }

        const size_t tail_pos = static_cast<size_t>(std::distance(buffer_.begin(), it));
        const size_t payload_bytes = tail_pos - read_pos_;
        const size_t frame_total = payload_bytes + kJustFloatTailSize;

        if (decode_justfloat_payload(buffer_.data() + read_pos_, payload_bytes, frame)) {
            ++frames;
            ++valid_frames_;
            jf_synced_ = true;
            jf_expected_channels_ = frame.values.size();
            read_pos_ += frame_total;
            if (on_frame) {
                on_frame(frame);
            }
        } else {
            dropped_bytes_ += frame_total;
            read_pos_ += frame_total;
            jf_synced_ = false;
            jf_expected_channels_ = 0;
        }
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
            size_t sep = tok.find('=');
            if (sep == std::string_view::npos) {
                sep = tok.find(':');
            }
            if (sep == std::string_view::npos) {
                continue;
            }
            std::string_view key = trim_sv(tok.substr(0, sep));
            std::string_view val_sv = trim_sv(tok.substr(sep + 1));
            if (key.empty() || key.size() > kMaxKeyBytes) {
                continue;
            }
            double val = 0.0;
            if (!parse_double_exact(val_sv, val)) {
                continue;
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

        if (!frame.values.empty()) {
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
