#include "core/CsvExporter.hpp"
#include "core/FormatTemplate.hpp"
#include "core/NumberFormat.hpp"
#include "core/RateMeter.hpp"
#include "core/RxActivity.hpp"
#include "core/SerialTimestampAssigner.hpp"
#include "core/SignalSimulator.hpp"
#include "core/TimeSeriesStore.hpp"
#include "protocol/ProtocolParser.hpp"
#include "serial/SerialPort.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "[FAIL] line " << line << ": " << expr << '\n';
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

bool approx_eq(double a, double b, double eps = 1e-4) {
    return std::abs(a - b) <= eps;
}

void append_float_le(std::vector<uint8_t>& out, float v) {
    uint8_t raw[4];
    std::memcpy(raw, &v, 4);
    out.insert(out.end(), raw, raw + 4);
}

void append_justfloat_frame(std::vector<uint8_t>& out, std::initializer_list<float> values) {
    for (float value : values) {
        append_float_le(out, value);
    }
    const std::array<uint8_t, 4> tail{0x00, 0x00, 0x80, 0x7F};
    out.insert(out.end(), tail.begin(), tail.end());
}

void test_format_template() {
    std::string out;
    std::string err;

    CHECK(wavedock::format_param_template("kp=%.3f\\n", 2.5, out, err));
    CHECK(out == "kp=2.500\n");

    CHECK(wavedock::format_param_template("val=%+d %%\\r\\n", 42.6, out, err));
    CHECK(out == "val=+43 %\r\n");

    CHECK(wavedock::format_param_template("e=%.2e", 1234.0, out, err));
    CHECK(out.rfind("e=1.23e+", 0) == 0);

    CHECK(wavedock::format_param_template("lit=100%%", 1.0, out, err));
    CHECK(out == "lit=100%");

    // Reject dangerous / invalid templates
    CHECK(!wavedock::format_param_template("bad=%s", 1.0, out, err));
    CHECK(!wavedock::format_param_template("bad=%n", 1.0, out, err));
    CHECK(!wavedock::format_param_template("bad=%f,%f", 1.0, out, err));
    CHECK(!wavedock::format_param_template("bad=%", 1.0, out, err));
    CHECK(!wavedock::format_param_template("bad=%.3f", std::numeric_limits<double>::quiet_NaN(), out, err));

    std::string huge_tmpl(600, 'A');
    CHECK(!wavedock::format_param_template(huge_tmpl, 1.0, out, err));
}

void test_firewater_chunking_and_middle_empty() {
    const std::string oversize(4500, '9');
    const std::string stream =
        "Hello boot message\r\n"
        "samples:1.5,-2.5,3.0\r\n" +
        oversize + "\n"
        "1,,3\n"
        "10.25, 20.5,\n";

    std::vector<std::vector<wavedock::ParsedFrame>> chunk_results;
    for (size_t step : {size_t(1), size_t(3), size_t(7), stream.size()}) {
        wavedock::ProtocolParser parser;
        parser.set_protocol(wavedock::ProtocolType::FireWater);
        std::vector<wavedock::ParsedFrame> frames;
        for (size_t i = 0; i < stream.size(); i += step) {
            const size_t len = std::min(step, stream.size() - i);
            parser.feed({reinterpret_cast<const uint8_t*>(stream.data() + i), len},
                        [&](const wavedock::ParsedFrame& f) { frames.push_back(f); });
        }
        CHECK(parser.dropped_bytes() > 4500);
        chunk_results.push_back(std::move(frames));
    }

    for (size_t r = 1; r < chunk_results.size(); ++r) {
        CHECK(chunk_results[r].size() == chunk_results[0].size());
    }

    const auto& frames = chunk_results[0];
    CHECK(frames.size() == 3);
    if (frames.size() == 3) {
        CHECK(frames[0].values.size() == 3);
        CHECK(approx_eq(frames[0].values[0], 1.5));
        CHECK(approx_eq(frames[0].values[1], -2.5));
        CHECK(approx_eq(frames[0].values[2], 3.0));

        // Middle empty field "1,,3" preserves column index via NaN
        CHECK(frames[1].values.size() == 3);
        CHECK(approx_eq(frames[1].values[0], 1.0));
        CHECK(!std::isfinite(frames[1].values[1]));
        CHECK(approx_eq(frames[1].values[2], 3.0));

        // Trailing comma "10.25, 20.5," gives 2 values
        CHECK(frames[2].values.size() == 2);
        CHECK(approx_eq(frames[2].values[0], 10.25));
        CHECK(approx_eq(frames[2].values[1], 20.5));
    }
}

void test_justfloat_false_tail_and_resync() {
    std::vector<uint8_t> bytes;
    // Misaligned garbage + tail
    bytes.push_back(0xAA);
    bytes.push_back(0xBB);
    bytes.push_back(0xCC);
    bytes.push_back(0x00);
    bytes.push_back(0x00);
    bytes.push_back(0x80);
    bytes.push_back(0x7F);

    // Frame 1 (2 channels): establishes sync on 2 channels
    append_float_le(bytes, 1.25f);
    append_float_le(bytes, -3.5f);
    bytes.push_back(0x00);
    bytes.push_back(0x00);
    bytes.push_back(0x80);
    bytes.push_back(0x7F);

    // Frame 2 (2 channels): raw float bytes contain 00 00 80 7F spanning ch0/ch1 boundary!
    // ch0 = [any, any, 0x00, 0x00], ch1 = [0x80, 0x7F, any, any] -> both valid finite floats
    const uint8_t sneaky_ch0[4] = {0x11, 0x22, 0x00, 0x00}; // tiny subnormal/normal finite float
    const uint8_t sneaky_ch1[4] = {0x80, 0x7F, 0x3F, 0x40}; // ~2.992 finite float
    float f0 = 0.0f, f1 = 0.0f;
    std::memcpy(&f0, sneaky_ch0, 4);
    std::memcpy(&f1, sneaky_ch1, 4);
    CHECK(std::isfinite(f0) && std::isfinite(f1));
    bytes.insert(bytes.end(), sneaky_ch0, sneaky_ch0 + 4);
    bytes.insert(bytes.end(), sneaky_ch1, sneaky_ch1 + 4);
    bytes.push_back(0x00);
    bytes.push_back(0x00);
    bytes.push_back(0x80);
    bytes.push_back(0x7F);

    for (size_t step : {size_t(1), size_t(3), size_t(7), bytes.size()}) {
        wavedock::ProtocolParser parser;
        parser.set_protocol(wavedock::ProtocolType::JustFloat);
        std::vector<wavedock::ParsedFrame> frames;
        for (size_t i = 0; i < bytes.size(); i += step) {
            const size_t len = std::min(step, bytes.size() - i);
            parser.feed({bytes.data() + i, len},
                        [&](const wavedock::ParsedFrame& f) { frames.push_back(f); });
        }
        CHECK(frames.size() == 2);
        if (frames.size() == 2) {
            CHECK(frames[0].values.size() == 2);
            CHECK(approx_eq(frames[0].values[0], 1.25));
            CHECK(approx_eq(frames[0].values[1], -3.5));

            CHECK(frames[1].values.size() == 2);
            CHECK(approx_eq(frames[1].values[0], static_cast<double>(f0), 1e-6));
            CHECK(approx_eq(frames[1].values[1], static_cast<double>(f1), 1e-5));
        }
        CHECK(parser.dropped_bytes() >= 7);
    }
}

void test_justfloat_two_frame_sync() {
    using namespace wavedock;
    for (size_t prefix : {1u, 5u}) {
        std::vector<uint8_t> stream(prefix, 0xA5);
        append_justfloat_frame(stream, {1.25f, -2.5f, 3.75f});
        append_justfloat_frame(stream, {4.25f, 5.5f, -6.75f});
        for (size_t step : {size_t{1}, size_t{3}, size_t{7}, size_t{13}, stream.size()}) {
            ProtocolParser parser;
            parser.set_protocol(ProtocolType::JustFloat);
            std::vector<ParsedFrame> frames;
            for (size_t i = 0; i < stream.size(); i += step) {
                parser.feed({stream.data() + i, std::min(step, stream.size() - i)},
                            [&](const ParsedFrame& frame) { frames.push_back(frame); });
            }
            CHECK(frames.size() == 2);
            CHECK(parser.dropped_bytes() == prefix);
            if (frames.size() == 2) {
                CHECK((frames[0].values == std::vector<double>{1.25, -2.5, 3.75}));
                CHECK((frames[1].values == std::vector<double>{4.25, 5.5, -6.75}));
            }
        }
    }

    ProtocolParser parser;
    parser.set_protocol(ProtocolType::JustFloat);
    std::vector<uint8_t> stream;
    append_justfloat_frame(stream, {1.0f, 2.0f});
    append_justfloat_frame(stream, {3.0f, 4.0f});
    CHECK(parser.feed(stream, {}) == 2);
    parser.notify_discontinuity();
    stream.clear();
    append_justfloat_frame(stream, {20.0f});
    append_justfloat_frame(stream, {21.0f});
    stream.push_back(0xA5); // Keep the two candidates on different byte alignments.
    append_justfloat_frame(stream, {30.0f, 31.0f});
    append_justfloat_frame(stream, {32.0f, 33.0f});
    std::vector<ParsedFrame> frames;
    CHECK(parser.feed(stream, [&](const ParsedFrame& f) { frames.push_back(f); }) == 2);
    CHECK(parser.dropped_bytes() == 17);
    if (frames.size() == 2) {
        CHECK((frames[0].values == std::vector<double>{30.0, 31.0}));
        CHECK((frames[1].values == std::vector<double>{32.0, 33.0}));
    }

    parser.notify_discontinuity();
    stream.clear();
    append_justfloat_frame(stream, {20.0f});
    append_justfloat_frame(stream, {21.0f});
    stream.insert(stream.end(), 265, 0xA5);
    append_justfloat_frame(stream, {30.0f, 31.0f});
    append_justfloat_frame(stream, {32.0f, 33.0f});
    frames.clear();
    parser.feed(stream, [&](const ParsedFrame& f) { frames.push_back(f); });
    CHECK(!frames.empty());
    if (!frames.empty()) {
        CHECK((frames.front().values == std::vector<double>{20.0}));
    }

    parser.reset();
    constexpr size_t kTailStormBytes = 32 * 1024;
    const std::array<uint8_t, 4> tail{0x00, 0x00, 0x80, 0x7F};
    stream.resize(kTailStormBytes);
    for (size_t i = 0; i < stream.size(); i += tail.size()) {
        std::copy(tail.begin(), tail.end(), stream.begin() + static_cast<ptrdiff_t>(i));
    }
    const auto start = std::chrono::steady_clock::now();
    CHECK(parser.feed(stream, {}) == 0);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
    CHECK(parser.dropped_bytes() == kTailStormBytes - 520);
}

void test_keyvalue_reordering_and_missing_keys() {
    wavedock::ProtocolParser parser;
    parser.set_protocol(wavedock::ProtocolType::KeyValue);
    wavedock::TimeSeriesStore store(1000);

    const std::string s =
        "kp=1.0,err=2.0\n"
        "err=3.0,kp=4.0\n"
        "err=5.0\n"
        "kp=6.0,err=7.0,kp=8.0\n";

    double t = 0.0;
    parser.feed({reinterpret_cast<const uint8_t*>(s.data()), s.size()},
                [&](const wavedock::ParsedFrame& f) {
                    CHECK(f.is_keyed);
                    store.append_keyed_frame(t, f.names, f.values);
                    t += 0.1;
                });

    CHECK(store.channel_count() == 2);
    CHECK(store.size() == 4);
    CHECK(store.channel_meta(0).protocol_key == "kp");
    CHECK(store.channel_meta(1).protocol_key == "err");

    // Rename display name; protocol key mapping must remain intact on future frames
    store.set_channel_name(0, "比例Kp");
    CHECK(store.channel_meta(0).name == "比例Kp");

    const std::string s2 = "err=9.0,kp=10.0\n";
    parser.feed({reinterpret_cast<const uint8_t*>(s2.data()), s2.size()},
                [&](const wavedock::ParsedFrame& f) {
                    store.append_keyed_frame(t, f.names, f.values);
                });

    CHECK(store.size() == 5);
    CHECK(approx_eq(store.value_at(0, 0), 1.0));
    CHECK(approx_eq(store.value_at(1, 0), 2.0));
    CHECK(approx_eq(store.value_at(0, 1), 4.0));
    CHECK(approx_eq(store.value_at(1, 1), 3.0));
    CHECK(!std::isfinite(store.value_at(0, 2))); // missing kp -> NaN
    CHECK(approx_eq(store.value_at(1, 2), 5.0));
    CHECK(approx_eq(store.value_at(0, 3), 8.0)); // duplicate key last-value-wins
    CHECK(approx_eq(store.value_at(1, 3), 7.0));
    CHECK(approx_eq(store.value_at(0, 4), 10.0));
    CHECK(approx_eq(store.value_at(1, 4), 9.0));

    // Malformed lines must be rejected wholesale (no partial tokens, no corrupt channels)
    const std::string bad_lines =
        "kp=99.0,broken_token\n"
        "kp=88.0,err=12abc\n"
        "k\x01p=1.0\n";
    size_t bad_count = 0;
    parser.feed({reinterpret_cast<const uint8_t*>(bad_lines.data()), bad_lines.size()},
                [&](const wavedock::ParsedFrame&) { ++bad_count; });
    CHECK(bad_count == 0);
    CHECK(store.channel_count() == 2);
    CHECK(store.size() == 5);

    // Valid UTF-8 keys with trailing comma still parse cleanly
    const std::string utf8_line = "温度=25.5,电流=1.2,\n";
    parser.feed({reinterpret_cast<const uint8_t*>(utf8_line.data()), utf8_line.size()},
                [&](const wavedock::ParsedFrame& f) {
                    store.append_keyed_frame(t + 0.1, f.names, f.values);
                });
    CHECK(store.channel_count() == 4);
    CHECK(store.channel_meta(2).protocol_key == "温度");
    CHECK(store.channel_meta(3).protocol_key == "电流");
    CHECK(approx_eq(store.channel_meta(2).latest, 25.5));
    CHECK(approx_eq(store.channel_meta(3).latest, 1.2));
}

void test_block_ring_eviction_and_rolling_stats() {
    wavedock::TimeSeriesStore store(100000);
    // Append 250,000 samples (triggers ~146 full 1024-sample block evictions)
    for (int i = 0; i < 250000; ++i) {
        double val = (i == 0) ? 99999.0 : ((i == 180000) ? 777.0 : std::sin(static_cast<double>(i) * 0.01));
        store.append_frame(static_cast<double>(i) * 0.001, {val, val * 2.0});
    }

    CHECK(store.size() == 100000);
    const auto [t0, t1] = store.time_bounds();
    CHECK(approx_eq(t0, 150.0, 1e-3));
    CHECK(approx_eq(t1, 249.999, 1e-3));

    // Evicted outlier 99999.0 must no longer appear in rolling sidebar stats!
    const auto& meta0 = store.channel_meta(0);
    CHECK(meta0.sample_count == 100000);
    CHECK(approx_eq(meta0.max_val, 777.0, 1e-3));

    std::vector<double> out_x;
    std::vector<double> out_y;
    store.extract_decimated(0, t0, t1, 500, out_x, out_y);
    bool found_retained_spike = false;
    for (double y : out_y) {
        if (approx_eq(y, 777.0, 1e-3)) {
            found_retained_spike = true;
            break;
        }
    }
    CHECK(found_retained_spike);

    // Overflow-free extreme value range stats
    wavedock::TimeSeriesStore extreme_store(1000);
    extreme_store.append_frame(0.0, {1e200});
    extreme_store.append_frame(1.0, {-1e200});
    extreme_store.append_frame(2.0, {3e200});
    const auto stats = extreme_store.compute_range_stats(0, 0.0, 2.0);
    CHECK(stats.valid);
    CHECK(stats.count == 3);
    CHECK(std::isfinite(stats.mean));
    CHECK(std::isfinite(stats.rms));
    CHECK(stats.rms > 1e200 && stats.rms < 3e200);
}

void test_decimation_multi_segment_and_sample_at_gaps() {
    wavedock::TimeSeriesStore store(50000);
    // Construct 4000 samples (~10s) where first pixel bucket holds 3 distinct segments separated by NaNs:
    // seg1: 0.0, NaN, seg2: 50.0 (middle segment!), NaN, seg3: -100.0 & 100.0 (global bucket min/max)
    double t = 0.0;
    for (int i = 0; i < 4; ++i) { store.append_frame(t, {0.0}); t += 0.001; }
    store.append_gap(t); t += 0.001;
    for (int i = 0; i < 3; ++i) { store.append_frame(t, {50.0}); t += 0.001; }
    store.append_gap(t); t += 0.001;
    store.append_frame(t, {-100.0}); t += 0.001;
    store.append_frame(t, {100.0}); t += 0.001;
    for (int i = 0; i < 4000; ++i) {
        store.append_frame(t, {std::sin(static_cast<double>(i) * 0.01)});
        t += 0.0025;
    }

    std::vector<double> out_x;
    std::vector<double> out_y;
    store.extract_decimated(0, 0.0, t, 300, out_x, out_y);

    bool found_mid_seg = false;
    int nan_breaks = 0;
    for (double y : out_y) {
        if (!std::isfinite(y)) {
            ++nan_breaks;
        } else if (approx_eq(y, 50.0, 1e-3)) {
            found_mid_seg = true;
        }
    }
    CHECK(found_mid_seg);
    CHECK(nan_breaks >= 2);

    // sample_at must return nullopt inside/adjacent to gaps, and interpolate finite endpoints without overflow
    wavedock::TimeSeriesStore gap_store(100);
    gap_store.append_frame(0.0, {1e300});
    gap_store.append_frame(1.0, {-1e300});
    gap_store.append_gap(2.0);
    gap_store.append_frame(4.0, {40.0});

    auto mid_finite = gap_store.sample_at(0, 0.5);
    CHECK(mid_finite.has_value());
    CHECK(std::isfinite(*mid_finite));
    CHECK(approx_eq(*mid_finite, 0.0, 1e290));

    CHECK(!gap_store.sample_at(0, 1.5).has_value());
    CHECK(!gap_store.sample_at(0, 2.0).has_value());
    CHECK(!gap_store.sample_at(0, 3.0).has_value());
    CHECK(gap_store.sample_at(0, 4.0).has_value());

    // NaN storm in bucket 0 must not exhaust decimation output_budget and clip the right edge
    wavedock::TimeSeriesStore storm_store(20000);
    for (int i = 0; i < 1000; ++i) {
        const double ts = 0.01 * (static_cast<double>(i) / 1000.0);
        if ((i & 1) == 0) {
            storm_store.append_frame(ts, {1.0});
        } else {
            storm_store.append_gap(ts);
        }
    }
    for (int i = 0; i < 5000; ++i) {
        const double ts = 0.02 + 9.98 * (static_cast<double>(i) / 4999.0);
        const double val = (i == 4999) ? 999.0 : std::sin(static_cast<double>(i) * 0.05);
        storm_store.append_frame(ts, {val});
    }
    storm_store.extract_decimated(0, 0.0, 10.0, 300, out_x, out_y);
    bool found_right_spike = false;
    for (size_t i = 0; i < out_y.size(); ++i) {
        if (std::isfinite(out_y[i]) && approx_eq(out_y[i], 999.0, 1e-3)) {
            found_right_spike = true;
            CHECK(approx_eq(out_x[i], 10.0, 1e-3));
            break;
        }
    }
    CHECK(found_right_spike);
}

void test_csv_export_atomic_and_formula_escape() {
    wavedock::TimeSeriesStore store(100);
    store.append_keyed_frame(1e12, {"=CMD", "+sum"}, {1.5, 3064123.5});
    store.append_keyed_frame(1e12 + 0.5, {"=CMD", "+sum"}, {3.5, 4.5});

    const auto unique_id = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / ("wavedock_test_" + std::to_string(unique_id));
    std::filesystem::create_directories(tmp_dir);
    const std::filesystem::path csv_path = tmp_dir / "export.csv";

    // Pre-create file to test atomic replacement
    {
        std::ofstream seed(csv_path, std::ios::binary);
        seed << "OLD_CONTENT";
    }

    std::string err;
    CHECK(wavedock::export_csv(csv_path, store, &err));

    std::ifstream ifs(csv_path);
    CHECK(ifs.is_open());
    std::string header;
    std::getline(ifs, header);
    CHECK(header == "Time(s),'=CMD,'+sum\r" || header == "Time(s),'=CMD,'+sum");

    int rows = 0;
    bool found_plain_large = false;
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty()) {
            ++rows;
            if (line.find("3064123.5") != std::string::npos &&
                line.find("e+") == std::string::npos) {
                found_plain_large = true;
            }
        }
    }
    CHECK(rows == 2);
    CHECK(found_plain_large);
    ifs.close();

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}

void test_simulator_pause_deterministic() {
    auto fake_now = std::chrono::steady_clock::time_point{};
    wavedock::SignalSimulator sim([&]() { return fake_now; });
    sim.set_sample_rate(1000);

    // Initial tick emits initial burst
    auto b0 = sim.generate_pending_batch(wavedock::ProtocolType::FireWater);
    CHECK(b0.sample_count > 0);
    CHECK(b0.first_sample_index == 0);

    // Advance 100 ms -> expect 100 - b0.sample_count samples to reach 100 total
    fake_now += std::chrono::milliseconds(100);
    auto b1 = sim.generate_pending_batch(wavedock::ProtocolType::FireWater);
    CHECK(b1.first_sample_index == b0.sample_count);
    CHECK(b0.sample_count + b1.sample_count == 100);

    // Pause for 5 seconds -> zero samples emitted
    sim.set_paused(true);
    fake_now += std::chrono::seconds(5);
    auto b_paused = sim.generate_pending_batch(wavedock::ProtocolType::FireWater);
    CHECK(b_paused.sample_count == 0);
    CHECK(b_paused.bytes.empty());

    // Unpause and advance 50 ms -> exact 50 samples emitted without burst catch-up
    sim.set_paused(false);
    fake_now += std::chrono::milliseconds(50);
    auto b2 = sim.generate_pending_batch(wavedock::ProtocolType::FireWater);
    CHECK(b2.first_sample_index == 100);
    CHECK(b2.sample_count == 50);
}

void test_nearest_index_and_range() {
    wavedock::TimeSeriesStore store(100);
    CHECK(!store.nearest_index(0.5).has_value());
    CHECK((store.index_range(0.0, 1.0) == std::pair<size_t, size_t>{0, 0}));

    store.append_frame(1.0, {10.0});
    store.append_frame(2.0, {20.0});
    store.append_gap(2.5);
    store.append_frame(4.0, {40.0});

    CHECK(store.nearest_index(-5.0) == 0);
    CHECK(store.nearest_index(1.0) == 0);
    CHECK(store.nearest_index(1.4) == 0);
    CHECK(store.nearest_index(1.6) == 1);
    CHECK(store.nearest_index(10.0) == 3);

    auto gap_exact = store.nearest_index(2.5);
    CHECK(gap_exact.has_value());
    CHECK(*gap_exact == 1);

    auto range = store.index_range(1.5, 4.0);
    CHECK(range.first == 1);
    CHECK(range.second == 4);
}

void test_number_format_and_capacity_limit() {
    CHECK(wavedock::format_plain_string(3064123.0) == "3064123");
    CHECK(wavedock::format_plain_string(3064123.45678, 4) == "3064123.4568");
    CHECK(wavedock::format_plain_string(3064123.45678, 6) == "3064123.45678");
    CHECK(wavedock::format_plain_string(3064123.5999999996, 4) == "3064123.6");
    CHECK(wavedock::format_plain_string(-123456789.0) == "-123456789");
    CHECK(wavedock::format_plain_string(0.0) == "0");
    CHECK(wavedock::format_plain_string(-0.0) == "0");
    CHECK(wavedock::format_plain_string(0.00001234, 4) == "0.00001234");
    CHECK(wavedock::format_plain_string(1e12) == "1000000000000");
    CHECK(wavedock::format_plain_string(std::numeric_limits<double>::quiet_NaN()) == "NaN");
    CHECK(wavedock::format_plain_string(std::numeric_limits<double>::infinity()) == "Inf");
    CHECK(wavedock::format_plain_string(-std::numeric_limits<double>::infinity()) == "-Inf");

    char tiny[6] = {};
    const int n_tiny = wavedock::format_plain_number(12345678.0, tiny, sizeof(tiny), 4);
    CHECK(n_tiny == 5);
    CHECK(std::string(tiny) == "12345");
    CHECK(wavedock::format_plain_number(123.0, nullptr, 10, 4) == 0);
    CHECK(wavedock::format_plain_number(123.0, tiny, 0, 4) == 0);

    wavedock::TimeSeriesStore store(100);
    store.set_max_points(20000000);
    CHECK(store.max_points() == 20000000);
    store.set_max_points(50000000);
    CHECK(store.max_points() == wavedock::TimeSeriesStore::kMaxAllowedPoints);
}

void test_phantom_channel_prevention() {
    auto push_jf_tail = [](std::vector<uint8_t>& dst) {
        dst.push_back(0x00);
        dst.push_back(0x00);
        dst.push_back(0x80);
        dst.push_back(0x7F);
    };

    // Case 1: Mid-frame aligned 3-float garbage before clean 2-channel frames
    std::vector<uint8_t> jf_mid;
    append_float_le(jf_mid, 100.0f);
    // The truncated suffix contains a non-finite value and cannot itself
    // form one of the two complete frames required for synchronization.
    append_float_le(jf_mid, std::numeric_limits<float>::quiet_NaN());
    append_float_le(jf_mid, 300.0f);
    push_jf_tail(jf_mid);
    append_float_le(jf_mid, 1.0f);
    append_float_le(jf_mid, 2.0f);
    push_jf_tail(jf_mid);
    append_float_le(jf_mid, 3.0f);
    append_float_le(jf_mid, 4.0f);
    push_jf_tail(jf_mid);
    append_float_le(jf_mid, 5.0f);
    append_float_le(jf_mid, 6.0f);
    push_jf_tail(jf_mid);

    for (size_t step : {size_t(1), size_t(5), jf_mid.size()}) {
        wavedock::ProtocolParser p;
        p.set_protocol(wavedock::ProtocolType::JustFloat);
        std::vector<wavedock::ParsedFrame> out;
        for (size_t i = 0; i < jf_mid.size(); i += step) {
            const size_t n = std::min(step, jf_mid.size() - i);
            p.feed({jf_mid.data() + i, n}, [&](const wavedock::ParsedFrame& f) { out.push_back(f); });
        }
        CHECK(out.size() == 3);
        for (const auto& f : out) {
            CHECK(f.values.size() == 2);
        }
        if (out.size() == 3) {
            CHECK(approx_eq(out[0].values[0], 1.0));
            CHECK(approx_eq(out[2].values[1], 6.0));
        }
    }

    // Case 2: Corrupted tail gluing two frames mid-stream
    std::vector<uint8_t> jf_glued;
    append_float_le(jf_glued, 1.0f);
    append_float_le(jf_glued, 2.0f);
    push_jf_tail(jf_glued);
    append_float_le(jf_glued, 3.0f);
    append_float_le(jf_glued, 4.0f);
    push_jf_tail(jf_glued);
    // Glued corrupt section. Poison its suffix so it cannot be interpreted as
    // a complete two-channel frame followed by the first recovered frame.
    append_float_le(jf_glued, 10.0f);
    append_float_le(jf_glued, 20.0f);
    jf_glued.push_back(0x01);
    jf_glued.push_back(0x02);
    jf_glued.push_back(0x03);
    jf_glued.push_back(0x3F);
    append_float_le(jf_glued, std::numeric_limits<float>::quiet_NaN());
    append_float_le(jf_glued, 40.0f);
    push_jf_tail(jf_glued);
    // Clean recovery frames (2 channels)
    append_float_le(jf_glued, 50.0f);
    append_float_le(jf_glued, 60.0f);
    push_jf_tail(jf_glued);
    append_float_le(jf_glued, 70.0f);
    append_float_le(jf_glued, 80.0f);
    push_jf_tail(jf_glued);

    for (size_t step : {size_t(1), size_t(7), jf_glued.size()}) {
        wavedock::ProtocolParser p;
        p.set_protocol(wavedock::ProtocolType::JustFloat);
        std::vector<wavedock::ParsedFrame> out;
        for (size_t i = 0; i < jf_glued.size(); i += step) {
            const size_t n = std::min(step, jf_glued.size() - i);
            p.feed({jf_glued.data() + i, n}, [&](const wavedock::ParsedFrame& f) { out.push_back(f); });
        }
        CHECK(out.size() == 4);
        for (const auto& f : out) {
            CHECK(f.values.size() == 2);
        }
        if (out.size() == 4) {
            CHECK(approx_eq(out[2].values[0], 50.0));
            CHECK(approx_eq(out[3].values[1], 80.0));
        }
    }

    // Case 3: KeyValue opened mid-line skips truncated first line ("H1=...,CH2=...")
    {
        wavedock::ProtocolParser p;
        p.set_protocol(wavedock::ProtocolType::KeyValue);
        p.notify_discontinuity(true);
        wavedock::TimeSeriesStore store(100);
        const std::string rx = "H1=3064123,CH2=3064125\r\nCH1=3064124,CH2=3064126\r\n";
        double t = 0.0;
        p.feed({reinterpret_cast<const uint8_t*>(rx.data()), rx.size()},
               [&](const wavedock::ParsedFrame& f) {
                   store.append_keyed_frame(t, f.names, f.values);
                   t += 0.01;
               });
        CHECK(store.channel_count() == 2);
        if (store.channel_count() == 2) {
            CHECK(store.channel_meta(0).name == "CH1");
            CHECK(store.channel_meta(1).name == "CH2");
        }
    }

    // Case 4: Switching source via clear_all() does not keep simulator's 4 channels
    {
        wavedock::TimeSeriesStore store(100);
        store.append_frame(0.0, {1.0, 2.0, 3.0, 4.0}, {"A", "B", "C", "D"});
        CHECK(store.channel_count() == 4);
        store.clear_all();
        CHECK(store.channel_count() == 0);
        store.append_frame(0.0, {10.0, 20.0});
        CHECK(store.channel_count() == 2);
        CHECK(store.channel_meta(0).name == "CH0");
        CHECK(store.channel_meta(1).name == "CH1");
    }
}

void test_rate_meter() {
    using Clock = wavedock::RateMeter::Clock;
    using TimePoint = wavedock::RateMeter::TimePoint;
    const TimePoint t0{};
    auto at_sec = [&](double s) -> TimePoint {
        return t0 + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(s));
    };

    // 1. Empty / single-sample state
    {
        wavedock::RateMeter m;
        CHECK(!m.has_estimate());
        CHECK(approx_eq(m.rate(at_sec(0.0)), 0.0, 1e-9));
        m.record(at_sec(1.0), 5);
        CHECK(!m.has_estimate());
        CHECK(approx_eq(m.rate(at_sec(1.05)), 0.0, 1e-9));
    }

    // 2. 10 Hz stream with +-2ms arrival jitter -> ~10.0 Hz (no 4 Hz quantization swing)
    {
        wavedock::RateMeter m;
        constexpr double kJitter[5] = {-0.002, 0.001, 0.002, -0.001, 0.0};
        for (int i = 0; i <= 30; ++i) {
            const double t = static_cast<double>(i) * 0.1 + kJitter[i % 5];
            m.record(at_sec(t), 1);
            if (i >= 12) {
                const double r = m.rate(at_sec(t + 0.01));
                CHECK(r >= 9.75 && r <= 10.25);
            }
        }
        CHECK(m.has_estimate());
    }

    // 3. 1 Hz low-rate stream remains steady across inter-frame gap, drops to 0 after >= 2.5s silence
    {
        wavedock::RateMeter m;
        m.record(at_sec(0.0), 1);
        m.record(at_sec(1.0), 1);
        m.record(at_sec(2.0), 1);
        CHECK(approx_eq(m.rate(at_sec(2.05)), 1.0, 1e-3));
        CHECK(approx_eq(m.rate(at_sec(2.95)), 1.0, 1e-3));
        CHECK(approx_eq(m.rate(at_sec(4.50)), 0.0, 1e-9));
        CHECK(!m.has_estimate());
    }

    // 4. High-rate batched streams: 1000 Hz in 16ms batches & 10,000 Hz in 1ms reads (3200 calls)
    {
        wavedock::RateMeter m1k;
        for (int b = 0; b < 100; ++b) {
            m1k.record(at_sec(static_cast<double>(b) * 0.016), 16);
        }
        const double r1k = m1k.rate(at_sec(100 * 0.016));
        CHECK(r1k >= 995.0 && r1k <= 1005.0);

        wavedock::RateMeter m10k;
        for (int ms = 0; ms < 3200; ++ms) {
            m10k.record(at_sec(static_cast<double>(ms) * 0.001), 10);
        }
        const double r10k = m10k.rate(at_sec(3.200));
        CHECK(r10k >= 9950.0 && r10k <= 10050.0);
    }

    // 5. Stream stopping at 5.0s: 0.10s hiccup tolerated, decays at 5.5s, resets at 6.05s, fresh restart
    {
        wavedock::RateMeter m;
        for (int ms = 0; ms <= 5000; ms += 5) {
            m.record(at_sec(static_cast<double>(ms) * 0.001), 5);
        }
        const double r_hiccup = m.rate(at_sec(5.10));
        CHECK(r_hiccup >= 990.0 && r_hiccup <= 1010.0);

        const double r_decay = m.rate(at_sec(5.50));
        CHECK(r_decay > 200.0 && r_decay < 700.0);

        const double r_stopped = m.rate(at_sec(6.05));
        CHECK(approx_eq(r_stopped, 0.0, 1e-9));

        // Restart cleanly at 200 Hz without blending stale 1000 Hz history
        for (int k = 0; k < 40; ++k) {
            m.record(at_sec(6.10 + static_cast<double>(k) * 0.005), 1);
        }
        const double r_restart = m.rate(at_sec(6.10 + 39 * 0.005));
        CHECK(r_restart >= 198.0 && r_restart <= 202.0);
    }

    // 6. UI-stall immunity: burst-recording 25 historical arrival batches spanning 400ms
    {
        wavedock::RateMeter m;
        for (int i = 0; i < 25; ++i) {
            m.record(at_sec(static_cast<double>(i) * 0.016), 8); // 500 Hz
        }
        const double r_burst = m.rate(at_sec(24 * 0.016));
        CHECK(r_burst >= 498.0 && r_burst <= 502.0);
    }

    // 7. Defensive edge cases: count == 0, out-of-order timestamps, reset()
    {
        wavedock::RateMeter m;
        m.record(at_sec(1.0), 0);
        CHECK(!m.has_estimate());
        m.record(at_sec(1.0), 10);
        m.record(at_sec(0.8), 10); // out-of-order timestamp
        m.record(at_sec(1.1), 10);
        const double r = m.rate(at_sec(0.9)); // now < back().t_end
        CHECK(std::isfinite(r) && r >= 0.0);
        m.reset();
        CHECK(!m.has_estimate());
        CHECK(approx_eq(m.rate(at_sec(2.0)), 0.0, 1e-9));
    }
}

void test_serial_timestamp_assigner() {
    // 1. First multi-frame batch (16 frames at arr=0.0) spans ~0.0015s (not squashed to 1.6e-6s)
    {
        wavedock::SerialTimestampAssigner a;
        const auto ts = a.assign(0.0, 16, false);
        CHECK(!ts.insert_gap);
        const double span = ts.last_ts - ts.first_ts;
        CHECK(span >= 0.001 && span <= wavedock::SerialTimestampAssigner::kInitMaxBatchSpanSec + 1e-9);
        double prev = -1.0;
        for (size_t i = 0; i < 16; ++i) {
            const double t = ts.timestamp_for(i, 16);
            CHECK(t > prev);
            prev = t;
        }
    }

    // 2. Steady low-rate streams (1 Hz and 5 Hz, 1 frame per arrival) never trigger false gaps
    for (double period : {1.0, 0.2}) {
        wavedock::SerialTimestampAssigner a;
        for (int i = 0; i < 10; ++i) {
            const auto ts = a.assign(static_cast<double>(i) * period, 1, false);
            CHECK(!ts.insert_gap);
        }
    }

    // 3. Steady 1000 Hz (16ms batches, 16 frames) pausing 3.0s inserts gap & does NOT stretch
    {
        wavedock::SerialTimestampAssigner a;
        double old_last = 0.0;
        for (int b = 0; b < 20; ++b) {
            const auto ts = a.assign(static_cast<double>(b) * 0.016, 16, false);
            CHECK(!ts.insert_gap);
            old_last = ts.last_ts;
        }
        const double resume_arr = 20 * 0.016 + 3.0;
        const auto res = a.assign(resume_arr, 16, false);
        CHECK(res.insert_gap);
        CHECK(res.gap_ts > old_last && res.gap_ts < old_last + 1e-4);
        CHECK(res.first_ts > resume_arr - 0.05);
        CHECK(approx_eq(res.last_ts, resume_arr, 1e-9));
        CHECK(res.timestamp_for(0, 16) > res.gap_ts);
    }

    // 4. Explicit discontinuity over 5s pause inserts gap and does NOT stretch batch
    {
        wavedock::SerialTimestampAssigner a;
        (void)a.assign(0.0, 10, false);
        const auto ts1 = a.assign(0.016, 10, false);
        const auto res = a.assign(5.016, 10, true);
        CHECK(res.insert_gap);
        CHECK(res.gap_ts > ts1.last_ts);
        CHECK(res.first_ts > 5.016 - 0.05);
        CHECK(approx_eq(res.last_ts, 5.016, 1e-9));
    }

    // 5. Monotonic even on equal / backwards arrival_sec
    {
        wavedock::SerialTimestampAssigner a;
        const auto b0 = a.assign(2.0, 4, false);
        const auto b1 = a.assign(2.0, 4, false);
        const auto b2 = a.assign(1.5, 4, false);
        CHECK(b1.first_ts > b0.last_ts);
        CHECK(b2.first_ts > b1.last_ts);
        CHECK(b2.last_ts >= b2.first_ts);
    }
    {
        wavedock::SerialTimestampAssigner a;
        CHECK(!a.assign(0.0, 1, false).insert_gap);
        const auto prior = a.assign(2.0, 1, false);
        CHECK(!prior.insert_gap);
        const auto resumed = a.assign(4.0, 16, false);
        CHECK(resumed.insert_gap);
        CHECK(resumed.gap_ts > prior.last_ts && resumed.first_ts > resumed.gap_ts);
        CHECK(resumed.last_ts == 4.0);
        CHECK(resumed.last_ts - resumed.first_ts <= 0.002 + 1e-9);
    }
    {
        wavedock::SerialTimestampAssigner a;
        for (int s = 0; s <= 4; ++s) {
            CHECK(!a.assign(s, 1, false).insert_gap);
        }
        const auto resumed = a.assign(14.0, 16, false);
        CHECK(resumed.insert_gap);
        CHECK(resumed.gap_ts > 4.0 && resumed.first_ts > resumed.gap_ts);
        CHECK(resumed.last_ts == 14.0);
        CHECK(approx_eq(resumed.last_ts - resumed.first_ts, 0.05, 1e-9));
    }
    {
        wavedock::SerialTimestampAssigner a;
        a.assign(0.0, 1, false);
        a.assign(2.0, 1, false);
        CHECK(!a.assign(2.01, 1, false).insert_gap);
        CHECK(a.assign(2.5, 1, false).insert_gap);
    }

}

void test_review_hardening() {
    // 1. JustFloat unaligned cross-float fake tail in Frame 1 (00 00 00 00 80 7F 80 3F 00 00 80 7F x 3)
    {
        const uint8_t one_frame[12] = {
            0x00, 0x00, 0x00, 0x00,
            0x80, 0x7F, 0x80, 0x3F,
            0x00, 0x00, 0x80, 0x7F
        };
        std::vector<uint8_t> stream;
        for (int k = 0; k < 3; ++k) {
            stream.insert(stream.end(), std::begin(one_frame), std::end(one_frame));
        }
        for (size_t step : {size_t(1), size_t(3), size_t(5), stream.size()}) {
            wavedock::ProtocolParser p;
            p.set_protocol(wavedock::ProtocolType::JustFloat);
            std::vector<wavedock::ParsedFrame> out;
            for (size_t i = 0; i < stream.size(); i += step) {
                const size_t n = std::min(step, stream.size() - i);
                p.feed({stream.data() + i, n}, [&](const wavedock::ParsedFrame& f) { out.push_back(f); });
            }
            CHECK(out.size() == 3);
            for (const auto& f : out) {
                CHECK(f.values.size() == 2);
                if (f.values.size() == 2) {
                    CHECK(approx_eq(f.values[0], 0.0, 1e-9));
                    CHECK(f.values[1] > 1.0 && f.values[1] < 1.01);
                }
            }
        }
    }

    // 2. FireWater rejects >64 columns with corrupt 65th token, plus "+-1" and "++1"
    {
        wavedock::ProtocolParser p;
        p.set_protocol(wavedock::ProtocolType::FireWater);
        std::string line65;
        for (int i = 0; i < 64; ++i) {
            line65 += "1.0,";
        }
        line65 += "oops\n";
        std::string bad_num = "+-1,2\n++1,2\n1;+-2\n";
        size_t count = 0;
        p.feed({reinterpret_cast<const uint8_t*>(line65.data()), line65.size()},
               [&](const wavedock::ParsedFrame&) { ++count; });
        p.feed({reinterpret_cast<const uint8_t*>(bad_num.data()), bad_num.size()},
               [&](const wavedock::ParsedFrame&) { ++count; });
        CHECK(count == 0);
    }

    // 3. KeyValue rejects "bad:key=3" & invalid UTF-8 keys; 64-key cap skips unknown-key-only frames
    {
        wavedock::ProtocolParser p;
        p.set_protocol(wavedock::ProtocolType::KeyValue);
        const std::string bad_kv = "bad:key=3\n\xFF\xFE=1.0\n";
        size_t count = 0;
        p.feed({reinterpret_cast<const uint8_t*>(bad_kv.data()), bad_kv.size()},
               [&](const wavedock::ParsedFrame&) { ++count; });
        CHECK(count == 0);

        wavedock::TimeSeriesStore store(1000);
        for (size_t i = 0; i < wavedock::kMaxChannels; ++i) {
            store.append_keyed_frame(static_cast<double>(i) * 0.01,
                                     {"k" + std::to_string(i)}, {1.0});
        }
        CHECK(store.channel_count() == wavedock::kMaxChannels);
        const size_t before_rows = store.size();
        store.append_keyed_frame(10.0, {"unknown_65th"}, {99.0});
        CHECK(store.size() == before_rows);
    }

    // 4. Overflow-safe online mean with +-1e308 across blocks, eviction, and range stats
    {
        wavedock::TimeSeriesStore store(2500);
        for (int i = 0; i < 3000; ++i) {
            const double v = (i & 1) ? -1e308 : 1e308;
            store.append_frame(static_cast<double>(i) * 0.001, {v});
        }
        const auto& m = store.channel_meta(0);
        CHECK(m.has_data);
        CHECK(std::abs(m.avg_val / 1e308) < 1e-12);
        CHECK(m.min_val == -1e308);
        CHECK(m.max_val == 1e308);
        const auto rs = store.compute_range_stats(0, 0.5, 2.999);
        CHECK(rs.valid);
        CHECK(rs.count == 2500);
        CHECK(rs.min == -1e308 && rs.max == 1e308);
        CHECK(std::abs(rs.mean / 1e308) < 1e-12);
        CHECK(approx_eq(rs.rms / 1e308, 1.0, 1e-12));
    }

    // 5. nearest_index picks closer time across wide NaN span (and block skip)
    {
        wavedock::TimeSeriesStore store(10000);
        store.append_frame(0.0, {1.0});
        for (int i = 1; i <= 1500; ++i) {
            store.append_frame(90.0 + static_cast<double>(i) * 0.006,
                               {std::numeric_limits<double>::quiet_NaN()});
        }
        store.append_frame(100.4, {2.0});
        CHECK(store.size() == 1502);
        const auto idx = store.nearest_index(100.0);
        CHECK(idx.has_value());
        if (idx) {
            CHECK(approx_eq(store.timestamp_at(*idx), 100.4, 1e-6));
        }
    }

    // 6. extract_decimated multi-bucket NaN storm preserves gaps & never clips right edge
    {
        wavedock::TimeSeriesStore store(50000);
        double t = 0.0;
        const int buckets = 256;
        for (int b = 0; b < buckets; ++b) {
            for (int k = 0; k < 8; ++k) {
                store.append_frame(t, {1.0});
                t += 0.0001;
                store.append_gap(t);
                t += 0.0001;
            }
        }
        store.append_frame(t, {999.0});

        std::vector<double> ox;
        std::vector<double> oy;
        store.extract_decimated(0, 0.0, t, 256, ox, oy);
        CHECK(!oy.empty());
        bool found_right_spike = false;
        for (double y : oy) {
            if (std::isfinite(y) && approx_eq(y, 999.0, 1e-6)) {
                found_right_spike = true;
            }
        }
        CHECK(found_right_spike);
    }

    // A saturated bucket keeps the spike, skips a small segment, and must
    // break the line before emitting the continuation from the next bucket.
    {
        wavedock::TimeSeriesStore store(5000);
        const double nan = std::numeric_limits<double>::quiet_NaN();
        for (int i = 0; i < 25; ++i) {
            store.append_frame(i, {(i % 2 == 0) ? 1.0 : nan});
        }
        store.append_frame(25.0, {900.0});
        store.append_frame(26.0, {-900.0});
        store.append_frame(27.0, {nan});
        for (int i = 28; i <= 4096; ++i) {
            store.append_frame(i, {2.0});
        }

        // Put the entire error storm in the first bucket using a 32-sample bucket width.
        std::vector<double> ox;
        std::vector<double> oy;
        store.extract_decimated(0, 0.0, 8192.0, 256, ox, oy);
        CHECK(std::find(oy.begin(), oy.end(), 900.0) != oy.end());
        CHECK(std::find(oy.begin(), oy.end(), -900.0) != oy.end());
        CHECK(!ox.empty() && ox.back() == 4096.0);
        CHECK(ox.size() <= 256 * 20 + 32);
        for (size_t i = 1; i < oy.size(); ++i) {
            if (!std::isfinite(oy[i - 1]) || !std::isfinite(oy[i])) {
                continue;
            }
            const size_t previous = static_cast<size_t>(ox[i - 1]);
            const size_t current = static_cast<size_t>(ox[i]);
            CHECK(previous < current);
            for (size_t source = previous + 1; source < current; ++source) {
                CHECK(std::isfinite(store.value_at(0, source)));
            }
        }
    }

    // 7. create_export_snapshot COW safety + 1 GiB effective_max_points enforcement
    {
        wavedock::TimeSeriesStore cap_store(20000000);
        for (size_t c = 0; c < 64; ++c) {
            cap_store.append_keyed_frame(0.0, {"ch" + std::to_string(c)}, {1.0});
        }
        CHECK(cap_store.effective_max_points() <=
              wavedock::TimeSeriesStore::kMaxMemoryBytes / (65 * sizeof(double)));

        wavedock::TimeSeriesStore cow_store(10000);
        for (int i = 0; i < 1500; ++i) {
            cow_store.append_frame(static_cast<double>(i) * 0.001, {static_cast<double>(i)});
        }
        wavedock::ExportSnapshot snap = cow_store.create_export_snapshot();
        // Grow channels after creating snapshot -> must trigger COW without altering snap
        cow_store.append_frame(2.0, {10.0, 20.0});
        CHECK(snap.channel_names.size() == 1);
        CHECK(snap.total_samples == 1500);
        CHECK(snap.blocks.size() == 2);
        CHECK(snap.blocks[0]->ch.size() == 1);
        CHECK(cow_store.channel_count() == 2);
    }

    // 8. CsvExporter preserves pre-existing <target>.tmp & exports lossless round-trip values/timestamps
    {
        const auto uid = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::filesystem::path tmp_dir =
            std::filesystem::temp_directory_path() / ("wavedock_hardening_" + std::to_string(uid));
        std::filesystem::create_directories(tmp_dir);
        const std::filesystem::path csv_path = tmp_dir / "capture.csv";
        const std::filesystem::path preexisting_tmp = tmp_dir / "capture.csv.tmp";
        {
            std::ofstream ofs(preexisting_tmp, std::ios::binary);
            ofs << "KEEP_ME_INTACT";
        }

        wavedock::TimeSeriesStore store(100);
        const std::array<double, 6> values{
            1.2345678901234567, 0.000000000123456789, std::numeric_limits<double>::denorm_min(),
            1e308, -1e308, -0.0
        };
        const double timestamp = 1.0000000000000002;
        store.append_frame(timestamp, {values.begin(), values.end()});
        const auto snap = store.create_export_snapshot();
        std::string err;
        CHECK(wavedock::export_csv(csv_path, snap, &err));
        CHECK(wavedock::export_csv(csv_path, snap, &err));

        const auto read_text = [](const std::filesystem::path& path) {
            std::ifstream in(path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        };
        CHECK(read_text(preexisting_tmp) == "KEEP_ME_INTACT");
        const std::string expected_file = read_text(csv_path);
        std::barrier start(2);
        bool other_ok = false;
        std::thread other([&] {
            start.arrive_and_wait();
            other_ok = wavedock::export_csv(csv_path, snap);
        });
        start.arrive_and_wait();
        CHECK(wavedock::export_csv(csv_path, snap, &err));
        other.join();
        CHECK(other_ok);
        CHECK(read_text(csv_path) == expected_file);

        {
            std::ifstream in(csv_path);
            std::string header;
            std::string row;
            CHECK(static_cast<bool>(std::getline(in, header)));
            CHECK(static_cast<bool>(std::getline(in, row)));
            const char* cursor = row.c_str();
            char* end = nullptr;
            CHECK(std::strtod(cursor, &end) == timestamp);
            CHECK(*end == ',');
            for (double value : values) {
                if (*end != ',') {
                    CHECK(false);
                    break;
                }
                cursor = end + 1;
                const double parsed = std::strtod(cursor, &end);
                CHECK(end != cursor);
                CHECK(parsed == value);
                if (value == 0.0) {
                    CHECK(std::string(cursor, static_cast<size_t>(end - cursor)) == "0");
                    CHECK(!std::signbit(parsed));
                }
            }
            CHECK(*end == '\0');
        }

        const auto invalid_target = tmp_dir / "target_is_directory.csv";
        std::filesystem::create_directory(invalid_target);
        const auto existing_file = invalid_target / "keep.txt";
        {
            std::ofstream out(existing_file);
            out << "still here";
        }
        CHECK(!wavedock::export_csv(invalid_target, snap, &err));
        CHECK(!err.empty());
        CHECK(read_text(existing_file) == "still here");
        CHECK(!wavedock::export_csv(tmp_dir / "missing" / "capture.csv", snap, &err));
        const HANDLE locked = CreateFileW(csv_path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(locked != INVALID_HANDLE_VALUE);
        if (locked != INVALID_HANDLE_VALUE) {
            CHECK(!wavedock::export_csv(csv_path, snap, &err));
            CHECK(!err.empty());
            CloseHandle(locked);
        }
        CHECK(read_text(csv_path) == expected_file);
        for (const auto& entry : std::filesystem::directory_iterator(tmp_dir)) {
            CHECK(entry.path().filename().wstring().find(L".wavedock_") == std::wstring::npos);
        }

        std::error_code ec;
        std::filesystem::remove_all(tmp_dir, ec);
    }

    // 9. SerialTimestampAssigner warm-up multi-frame burst after idle does not stretch
    {
        wavedock::SerialTimestampAssigner a;
        const auto b0 = a.assign(0.0, 1, false);
        CHECK(!b0.insert_gap);
        const auto b1 = a.assign(2.0, 16, false);
        CHECK(b1.insert_gap);
        CHECK(b1.first_ts > 1.95);
        CHECK(approx_eq(b1.last_ts, 2.0, 1e-9));
    }
}

void test_exact_nearest_sample() {
    wavedock::TimeSeriesStore store(3000);
    constexpr size_t kNearest = 1301;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (size_t i = 0; i < 2500; ++i) {
        double y = 10.0;
        if (i < wavedock::TimeSeriesStore::kBlockSize) {
            y = nan;
        } else if (i == kNearest) {
            y = 2.0;
        } else if (i == 1050) {
            y = -50.0;
        } else if (i == 1590) {
            y = 50.0;
        }
        store.append_frame(static_cast<double>(i), {y});
    }
    CHECK(store.find_nearest_sample_in_range(0, 0, store.size(), 1301.2, 3.0, 1.0, 1.0) == kNearest);
    CHECK(store.find_nearest_sample_in_range(0, 0, 1024, 500.0, 10.0, 1.0, 1.0) == std::nullopt);
    CHECK(store.find_nearest_sample_in_range(0, 0, store.size(), 500.0, 10.0, 1.0, 1.0) == 1024u);
    CHECK(store.find_nearest_sample_in_range(0, kNearest + 1, 2048, 1301.2, 3.0, 1.0, 1.0) == 1302u);

    wavedock::TimeSeriesStore extremes;
    extremes.append_frame(0.0, {1e308});
    extremes.append_frame(1.0, {9e307});
    extremes.append_frame(2.0, {-1e308});
    CHECK(extremes.find_nearest_sample_in_range(0, 0, 2, 0.0, -1e308, 1.0, 1e-306) == 1u);
    CHECK(extremes.find_nearest_sample_in_range(0, 0, 2, 0.0, -1e308, 1.0, 1.0) == 1u);
    CHECK(extremes.find_nearest_sample_in_range(0, 0, 3, 0.0, -1e308, 1.0, 1.0) == 2u);
}

void test_safe_auto_y_limits() {
    for (const auto& [input_lo, input_hi] : std::array{
             std::pair{-1e308, 1e308}, std::pair{1e308, 1e308}, std::pair{-1e308, -1e308},
             std::pair{0.0, 0.0}, std::pair{45.0, 45.0}, std::pair{-2.0, 8.0},
             std::pair{1.0, std::nextafter(1.0, 2.0)}}) {
        const auto [lo, hi] = wavedock::compute_safe_auto_y_limits(input_lo, input_hi);
        CHECK(std::isfinite(lo) && std::isfinite(hi));
        CHECK(lo < hi && std::isfinite(hi - lo));
        CHECK(lo >= -8e307 && hi <= 8e307);
        CHECK(lo <= std::clamp(input_lo, -8e307, 8e307));
        CHECK(hi >= std::clamp(input_hi, -8e307, 8e307));
    }
    const auto [lo, hi] = wavedock::compute_safe_auto_y_limits(-2.0, 8.0);
    CHECK(approx_eq(lo, -2.8) && approx_eq(hi, 8.8));
}

void test_rx_activity() {
    using namespace std::chrono_literals;
    using wavedock::RxActivityInput;
    using wavedock::RxActivityState;
    RxActivityInput in;
    const RxActivityInput::TimePoint t0{10s};
    in.now = t0;
    CHECK(wavedock::classify_rx_activity(in) == RxActivityState::Disconnected);
    in.active = true;
    CHECK(wavedock::classify_rx_activity(in) == RxActivityState::NoData);

    in.has_raw_rx_byte = true;
    in.last_raw_rx_byte_time = t0;
    CHECK(wavedock::classify_rx_activity(in) == RxActivityState::ReceivingErrorBytes);

    // RawText records valid bytes and produces no parsed frames.
    wavedock::ProtocolParser raw;
    raw.set_protocol(wavedock::ProtocolType::RawText);
    const std::array<uint8_t, 3> bytes{'1', '2', '\n'};
    CHECK(raw.feed(bytes, {}) == 0);
    in.has_valid_rx_byte = true;
    in.last_valid_rx_byte_time = t0;
    CHECK(wavedock::classify_rx_activity(in) == RxActivityState::ReceivingBytesOnly);

    in.has_rx_frame = true;
    in.last_rx_frame_time = t0;
    CHECK(wavedock::classify_rx_activity(in) == RxActivityState::ReceivingFrames);
    in.last_rx_frame_time = t0 + 100ms;
    in.last_valid_rx_byte_time = t0 + 200ms;
    in.last_raw_rx_byte_time = t0 + 300ms;
    in.now = t0 + 1600ms;
    CHECK(wavedock::classify_rx_activity(in) == RxActivityState::ReceivingFrames);
    in.now += 1ms;
    CHECK(wavedock::classify_rx_activity(in) == RxActivityState::ReceivingBytesOnly);
    in.now = t0 + 1701ms;
    CHECK(wavedock::classify_rx_activity(in) == RxActivityState::ReceivingErrorBytes);
    in.now = t0 + 1800ms;
    CHECK(wavedock::classify_rx_activity(in) == RxActivityState::ReceivingErrorBytes);
    in.now += 1ms;
    CHECK(wavedock::classify_rx_activity(in) == RxActivityState::NoData);
}

void test_serial_lifecycle_without_hardware() {
    wavedock::SerialPort serial;
    std::string err;
    serial.close();
    serial.close();
    CHECK(!serial.open({}, &err));
    CHECK(!err.empty() && !serial.is_open());
    wavedock::SerialConfig missing;
    missing.port = "COM99999";
    CHECK(!serial.open(missing, &err));
    CHECK(!err.empty() && !serial.is_open());

    const std::array<uint8_t, 3> bytes{1, 2, 3};
    CHECK(!serial.write(bytes, &err));
    CHECK(!serial.write({}));
    CHECK(!err.empty());
    std::barrier start(2);
    std::atomic<bool> unexpected_write{false};
    std::thread writer([&] {
        start.arrive_and_wait();
        for (int i = 0; i < 3000; ++i) {
            if (serial.write(bytes)) {
                unexpected_write = true;
            }
            serial.set_dtr(true);
            serial.set_rts(false);
        }
    });
    start.arrive_and_wait();
    for (int i = 0; i < 3000; ++i) {
        serial.close();
    }
    writer.join();
    std::vector<wavedock::SerialEvent> events;
    CHECK(!unexpected_write && !serial.is_open());
    CHECK(serial.drain_events(events) == 0);
    CHECK(serial.rx_raw_bytes_total() == 0);
}

} // namespace

int main() {
    test_format_template();
    test_firewater_chunking_and_middle_empty();
    test_justfloat_false_tail_and_resync();
    test_justfloat_two_frame_sync();
    test_keyvalue_reordering_and_missing_keys();
    test_block_ring_eviction_and_rolling_stats();
    test_decimation_multi_segment_and_sample_at_gaps();
    test_csv_export_atomic_and_formula_escape();
    test_simulator_pause_deterministic();
    test_nearest_index_and_range();
    test_number_format_and_capacity_limit();
    test_phantom_channel_prevention();
    test_rate_meter();
    test_serial_timestamp_assigner();
    test_review_hardening();
    test_exact_nearest_sample();
    test_safe_auto_y_limits();
    test_rx_activity();
    test_serial_lifecycle_without_hardware();

    if (g_failures == 0) {
        std::cout << "All WaveDock core tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " test check(s) failed.\n";
    return 1;
}
