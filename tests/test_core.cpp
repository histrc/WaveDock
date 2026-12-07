#include "core/CsvExporter.hpp"
#include "core/FormatTemplate.hpp"
#include "core/SignalSimulator.hpp"
#include "core/TimeSeriesStore.hpp"
#include "protocol/ProtocolParser.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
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
}

void test_csv_export_atomic_and_formula_escape() {
    wavedock::TimeSeriesStore store(100);
    store.append_keyed_frame(1e12, {"=CMD", "+sum"}, {1.5, -2.5});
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
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty()) {
            ++rows;
        }
    }
    CHECK(rows == 2);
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

} // namespace

int main() {
    test_format_template();
    test_firewater_chunking_and_middle_empty();
    test_justfloat_false_tail_and_resync();
    test_keyvalue_reordering_and_missing_keys();
    test_block_ring_eviction_and_rolling_stats();
    test_decimation_multi_segment_and_sample_at_gaps();
    test_csv_export_atomic_and_formula_escape();
    test_simulator_pause_deterministic();
    test_nearest_index_and_range();

    if (g_failures == 0) {
        std::cout << "All WaveDock core tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " test check(s) failed.\n";
    return 1;
}
