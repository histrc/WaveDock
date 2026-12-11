#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace wavedock {

struct SerialPortInfo {
    std::string port_name;     // e.g. "COM3"
    std::string friendly_name; // e.g. "USB-SERIAL CH340 (COM3)"
};

struct SerialConfig {
    std::string port;
    uint32_t baud_rate = 115200;
    uint8_t data_bits = 8; // 5, 6, 7, 8
    uint8_t parity = 0;    // 0=None, 1=Odd, 2=Even, 3=Mark, 4=Space
    uint8_t stop_bits = 0; // 0=1, 1=1.5, 2=2
    bool dtr = true;
    bool rts = false;
};

struct SerialEvent {
    enum class Kind {
        Data,
        RxOverflow,
        CommError,
        Disconnected,
        TxError,
        ControlStatus
    };

    Kind kind = Kind::Data;
    uint64_t session_id = 0;
    std::vector<uint8_t> bytes;
    std::chrono::steady_clock::time_point arrival_time{};
    size_t dropped_bytes = 0;
    uint32_t comm_error_flags = 0;
    bool notify_user = true;
    bool resync = true;
    std::string message;
    bool dtr = false;
    bool rts = false;
};

/**
 * Enumerates active Windows COM ports using SetupAPI, sorted naturally by port number.
 */
std::vector<SerialPortInfo> enumerate_ports();

/**
 * Single-owner overlapped Win32 serial port engine with non-blocking TX queue
 * and ordered RX/status event delivery. open() and close() are serialized.
 * Writes, control requests, counters and event drains may run concurrently
 * with either. Callers must keep this object alive during public method calls.
 */
class SerialPort {
public:
    SerialPort();
    ~SerialPort();

    SerialPort(const SerialPort&) = delete;
    SerialPort& operator=(const SerialPort&) = delete;

    bool open(const SerialConfig& config, std::string* out_error = nullptr);
    void close();

    bool is_open() const noexcept;
    uint64_t session_id() const noexcept { return session_seq_.load(std::memory_order_acquire); }

    /**
     * Drains all ordered RX, overflow, control status, error, and disconnect events.
     */
    size_t drain_events(std::vector<SerialEvent>& out);

    /**
     * Enqueues bytes for asynchronous overlapped transmission on the I/O thread.
     */
    bool write(std::span<const uint8_t> data, std::string* out_error = nullptr);

    void set_dtr(bool enable);
    void set_rts(bool enable);

    uint64_t rx_bytes_total() const noexcept;
    uint64_t rx_raw_bytes_total() const noexcept;
    uint64_t rx_dropped_bytes() const noexcept;
    uint64_t rx_comm_errors() const noexcept;
    uint64_t tx_bytes_total() const noexcept;
    std::string last_error() const;

private:
    struct SessionState;
    struct EventSink;
    struct Worker {
        std::thread thread;
        std::shared_future<void> done;
    };

    static void io_loop(const std::shared_ptr<SessionState>& state,
                        const std::shared_ptr<EventSink>& sink);
    void close_locked();
    void reap_retired_workers();

    mutable std::mutex lifecycle_mutex_;
    std::atomic<std::shared_ptr<SessionState>> session_;
    const std::shared_ptr<EventSink> sink_;
    std::atomic<uint64_t> session_seq_{0};
    Worker worker_;
    std::vector<Worker> retiring_workers_;
};

} // namespace wavedock
