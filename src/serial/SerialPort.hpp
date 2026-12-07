#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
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
        Disconnected,
        TxError,
        ControlStatus
    };

    Kind kind = Kind::Data;
    std::vector<uint8_t> bytes;
    std::chrono::steady_clock::time_point arrival_time{};
    size_t dropped_bytes = 0;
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
 * and ordered RX/status event delivery.
 */
class SerialPort {
public:
    SerialPort() = default;
    ~SerialPort();

    SerialPort(const SerialPort&) = delete;
    SerialPort& operator=(const SerialPort&) = delete;

    bool open(const SerialConfig& config, std::string* out_error = nullptr);
    void close();

    bool is_open() const noexcept { return open_.load(std::memory_order_acquire); }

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

    uint64_t rx_bytes_total() const noexcept { return rx_bytes_total_.load(std::memory_order_relaxed); }
    uint64_t rx_dropped_bytes() const noexcept { return rx_dropped_bytes_.load(std::memory_order_relaxed); }
    uint64_t tx_bytes_total() const noexcept { return tx_bytes_total_.load(std::memory_order_relaxed); }
    std::string last_error() const;

private:
    void io_loop();
    void enqueue_event(SerialEvent&& ev);
    void set_last_error(const std::string& err);

    void* handle_ = nullptr;     // HANDLE
    void* stop_event_ = nullptr; // HANDLE
    void* wake_event_ = nullptr; // HANDLE
    void* rx_event_ = nullptr;   // HANDLE
    void* tx_event_ = nullptr;   // HANDLE

    std::atomic<bool> open_{false};
    std::atomic<bool> accepting_writes_{false};
    std::thread io_thread_;

    mutable std::mutex event_mutex_;
    std::vector<SerialEvent> event_queue_;
    size_t queued_rx_bytes_ = 0;

    mutable std::mutex tx_mutex_;
    std::deque<uint8_t> tx_queue_;
    bool pending_dtr_req_ = false;
    bool pending_dtr_val_ = true;
    bool pending_rts_req_ = false;
    bool pending_rts_val_ = false;
    bool actual_dtr_ = true;
    bool actual_rts_ = false;

    mutable std::mutex err_mutex_;
    std::string last_error_;

    std::atomic<uint64_t> rx_bytes_total_{0};
    std::atomic<uint64_t> rx_dropped_bytes_{0};
    std::atomic<uint64_t> tx_bytes_total_{0};
};

} // namespace wavedock
