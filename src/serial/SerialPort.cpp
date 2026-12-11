#include "serial/SerialPort.hpp"

#include <windows.h>
#include <setupapi.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <deque>
#include <cwchar>

namespace wavedock {

namespace {

// Microsoft GUID_DEVINTERFACE_COMPORT: {86E0D1E0-8089-11D0-9CE4-08003E301F73}
constexpr GUID kComPortInterfaceGuid = {
    0x86E0D1E0L, 0x8089, 0x11D0, {0x9C, 0xE4, 0x08, 0x00, 0x3E, 0x30, 0x1F, 0x73}
};

constexpr size_t kMaxRxStagingBytes = 8 * 1024 * 1024;
constexpr size_t kMaxTxQueueBytes = 2 * 1024 * 1024;
constexpr DWORD kTxTimeoutMs = 500;
constexpr int kMaxConsecutiveCommErrors = 5;
constexpr DWORD kDataCommErrorMask = CE_RXOVER | CE_OVERRUN | CE_FRAME | CE_RXPARITY;

struct UniqueWinHandle {
    HANDLE h = nullptr;
    UniqueWinHandle() = default;
    explicit UniqueWinHandle(HANDLE handle) : h(handle == INVALID_HANDLE_VALUE ? nullptr : handle) {}
    ~UniqueWinHandle() { reset(); }
    UniqueWinHandle(const UniqueWinHandle&) = delete;
    UniqueWinHandle& operator=(const UniqueWinHandle&) = delete;
    void reset(HANDLE next = nullptr) {
        if (h) {
            CloseHandle(h);
        }
        h = (next == INVALID_HANDLE_VALUE) ? nullptr : next;
    }
    explicit operator bool() const { return h != nullptr; }
};

std::string wide_to_utf8(const wchar_t* wstr, int len) {
    if (!wstr || len <= 0) {
        return {};
    }
    int utf8_len = WideCharToMultiByte(CP_UTF8, 0, wstr, len, nullptr, 0, nullptr, nullptr);
    if (utf8_len <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(utf8_len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, len, out.data(), utf8_len, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string format_win32_error(DWORD code) {
    wchar_t* msg_buf = nullptr;
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                  FORMAT_MESSAGE_IGNORE_INSERTS;
    DWORD len = FormatMessageW(flags, nullptr, code,
                               MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                               reinterpret_cast<LPWSTR>(&msg_buf), 0, nullptr);
    std::string result;
    if (len > 0 && msg_buf) {
        result = wide_to_utf8(msg_buf, static_cast<int>(len));
        LocalFree(msg_buf);
        while (!result.empty() &&
               (result.back() == '\r' || result.back() == '\n' || result.back() == ' ')) {
            result.pop_back();
        }
    } else {
        result = "Win32 error " + std::to_string(code);
    }
    return result;
}

int parse_com_number(const std::string& port_name) {
    if (port_name.size() > 3 &&
        (port_name[0] == 'C' || port_name[0] == 'c') &&
        (port_name[1] == 'O' || port_name[1] == 'o') &&
        (port_name[2] == 'M' || port_name[2] == 'm')) {
        return std::atoi(port_name.c_str() + 3);
    }
    return 999999;
}

bool is_fatal_comm_error(DWORD err) {
    return err == ERROR_ACCESS_DENIED ||
           err == ERROR_BAD_COMMAND ||
           err == ERROR_GEN_FAILURE ||
           err == ERROR_DEVICE_NOT_CONNECTED ||
           err == ERROR_INVALID_HANDLE ||
           err == ERROR_FILE_NOT_FOUND;
}

bool validate_serial_config(const SerialConfig& config, std::string& out_err) {
    if (config.port.empty()) {
        out_err = "未选择串口";
        return false;
    }
    if (config.baud_rate < 110) {
        out_err = "波特率无效";
        return false;
    }
    if (config.data_bits < 5 || config.data_bits > 8) {
        out_err = "数据位必须为 5~8";
        return false;
    }
    if (config.parity > 4) {
        out_err = "校验位参数无效";
        return false;
    }
    if (config.stop_bits > 2) {
        out_err = "停止位参数无效";
        return false;
    }
    if (config.data_bits == 5 && config.stop_bits == TWOSTOPBITS) {
        out_err = "5 位数据位不支持 2 个停止位";
        return false;
    }
    if (config.data_bits > 5 && config.stop_bits == ONE5STOPBITS) {
        out_err = "6/7/8 位数据位不支持 1.5 个停止位";
        return false;
    }
    return true;
}

std::string format_comm_error_flags(DWORD flags) {
    std::string out;
    auto append = [&](const char* label) {
        if (!out.empty()) {
            out += " / ";
        }
        out += label;
    };
    if (flags & CE_RXOVER) {
        append("驱动RX缓冲溢出(RXOVER)");
    }
    if (flags & CE_OVERRUN) {
        append("硬件FIFO溢出(OVERRUN)");
    }
    if (flags & CE_FRAME) {
        append("帧格式错误(FRAME，请检查波特率/停止位)");
    }
    if (flags & CE_RXPARITY) {
        append("校验错误(PARITY，请检查校验位)");
    }
    return out;
}

} // namespace

std::vector<SerialPortInfo> enumerate_ports() {
    std::vector<SerialPortInfo> result;

    HDEVINFO dev_info = SetupDiGetClassDevsW(
        &kComPortInterfaceGuid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (dev_info == INVALID_HANDLE_VALUE) {
        return result;
    }

    SP_DEVINFO_DATA dev_data{};
    dev_data.cbSize = sizeof(SP_DEVINFO_DATA);

    for (DWORD idx = 0; SetupDiEnumDeviceInfo(dev_info, idx, &dev_data); ++idx) {
        std::string port_name;
        HKEY hkey = SetupDiOpenDevRegKey(
            dev_info, &dev_data, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (hkey != INVALID_HANDLE_VALUE) {
            wchar_t port_buf[128]{};
            DWORD buf_size = sizeof(port_buf);
            LSTATUS st = RegGetValueW(
                hkey, nullptr, L"PortName",
                RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
                nullptr, port_buf, &buf_size);
            if (st == ERROR_SUCCESS && buf_size >= sizeof(wchar_t)) {
                const size_t max_chars = std::min<size_t>(std::size(port_buf), buf_size / sizeof(wchar_t));
                const size_t actual_len = static_cast<size_t>(
                    std::find(port_buf, port_buf + max_chars, L'\0') - port_buf);
                port_name = wide_to_utf8(port_buf, static_cast<int>(actual_len));
            }
            RegCloseKey(hkey);
        }

        if (port_name.empty()) {
            continue;
        }

        std::string friendly = port_name;
        wchar_t desc_buf[512]{};
        DWORD desc_size = 0;
        DWORD prop_type = 0;
        if (SetupDiGetDeviceRegistryPropertyW(
                dev_info, &dev_data, SPDRP_FRIENDLYNAME, &prop_type,
                reinterpret_cast<PBYTE>(desc_buf), sizeof(desc_buf), &desc_size) &&
            (prop_type == REG_SZ || prop_type == REG_EXPAND_SZ) &&
            desc_size >= sizeof(wchar_t)) {
            const size_t max_chars = std::min<size_t>(std::size(desc_buf), desc_size / sizeof(wchar_t));
            const size_t actual_len = static_cast<size_t>(
                std::find(desc_buf, desc_buf + max_chars, L'\0') - desc_buf);
            std::string f = wide_to_utf8(desc_buf, static_cast<int>(actual_len));
            if (!f.empty()) {
                friendly = std::move(f);
            }
        }

        auto dup = std::find_if(result.begin(), result.end(), [&](const SerialPortInfo& info) {
            return info.port_name == port_name;
        });
        if (dup == result.end()) {
            result.push_back({std::move(port_name), std::move(friendly)});
        }
    }

    SetupDiDestroyDeviceInfoList(dev_info);

    std::sort(result.begin(), result.end(), [](const SerialPortInfo& a, const SerialPortInfo& b) {
        int na = parse_com_number(a.port_name);
        int nb = parse_com_number(b.port_name);
        if (na != nb) {
            return na < nb;
        }
        return a.port_name < b.port_name;
    });

    return result;
}

struct SerialPort::SessionState {
    explicit SessionState(uint64_t id) : session_id(id) {}

    const uint64_t session_id;
    UniqueWinHandle handle;
    UniqueWinHandle stop_event;
    UniqueWinHandle wake_event;
    UniqueWinHandle rx_event;
    UniqueWinHandle tx_event;
    UniqueWinHandle comm_event;
    bool ev_err_supported = false;

    std::mutex tx_mutex;
    bool accepting_writes = true;
    std::deque<uint8_t> tx_queue;
    bool pending_dtr_req = false;
    bool pending_dtr_val = true;
    bool pending_rts_req = false;
    bool pending_rts_val = false;
    bool actual_dtr = true;
    bool actual_rts = false;

    std::atomic<uint64_t> rx_bytes_total{0};
    std::atomic<uint64_t> rx_raw_bytes_total{0};
    std::atomic<uint64_t> rx_dropped_bytes{0};
    std::atomic<uint64_t> rx_comm_errors{0};
    std::atomic<uint64_t> tx_bytes_total{0};

    void release_handles() {
        handle.reset();
        stop_event.reset();
        wake_event.reset();
        rx_event.reset();
        tx_event.reset();
        comm_event.reset();
    }

    void account_dropped(size_t bytes, bool already_counted_as_raw) {
        rx_dropped_bytes.fetch_add(bytes, std::memory_order_relaxed);
        if (!already_counted_as_raw) {
            rx_raw_bytes_total.fetch_add(bytes, std::memory_order_relaxed);
        }
    }
};

struct SerialPort::EventSink {
    // Session activation, retirement and worker publication share this lock.
    std::mutex event_mutex;
    std::vector<SerialEvent> event_queue;
    size_t queued_rx_bytes = 0;
    uint64_t active_session_id = 0;
    std::atomic<bool> open{false};

    std::mutex err_mutex;
    std::string last_error;

    void set_last_error(const std::string& error) {
        std::lock_guard lock(err_mutex);
        last_error = error;
    }

    void set_session_error(uint64_t id, const std::string& error) {
        std::lock_guard lock(event_mutex);
        if (active_session_id == id) {
            set_last_error(error);
        }
    }

    void enqueue_event(SessionState& state, SerialEvent&& ev) {
        std::lock_guard lock(event_mutex);
        if (active_session_id != ev.session_id) {
            return;
        }
        if (ev.kind == SerialEvent::Kind::Data) {
            if (queued_rx_bytes + ev.bytes.size() > kMaxRxStagingBytes) {
                const size_t dropped = ev.bytes.size();
                state.account_dropped(dropped, true);
                if (!event_queue.empty() && event_queue.back().kind == SerialEvent::Kind::RxOverflow) {
                    event_queue.back().dropped_bytes += dropped;
                    event_queue.back().arrival_time = ev.arrival_time;
                } else {
                    SerialEvent ov;
                    ov.kind = SerialEvent::Kind::RxOverflow;
                    ov.session_id = ev.session_id;
                    ov.arrival_time = ev.arrival_time;
                    ov.dropped_bytes = dropped;
                    ov.message = "RX 接收队列已满，发生数据丢帧并已触发重同步";
                    event_queue.push_back(std::move(ov));
                }
                return;
            }
            const size_t count = ev.bytes.size();
            event_queue.push_back(std::move(ev));
            state.rx_bytes_total.fetch_add(count, std::memory_order_relaxed);
            queued_rx_bytes += count;
            return;
        }
        event_queue.push_back(std::move(ev));
    }

    void disconnect(uint64_t id, const std::string& reason) {
        std::lock_guard lock(event_mutex);
        if (active_session_id != id) {
            return;
        }
        open.store(false, std::memory_order_release);
        set_last_error(reason);
        SerialEvent ev;
        ev.kind = SerialEvent::Kind::Disconnected;
        ev.session_id = id;
        ev.arrival_time = std::chrono::steady_clock::now();
        ev.message = reason;
        event_queue.push_back(std::move(ev));
    }
};

SerialPort::SerialPort() : sink_(std::make_shared<EventSink>()) {}

SerialPort::~SerialPort() {
    close();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    for (auto& worker : retiring_workers_) {
        if (worker.done.wait_until(deadline) == std::future_status::ready) {
            worker.thread.join();
        } else {
            worker.thread.detach();
        }
    }
}

bool SerialPort::open(const SerialConfig& config, std::string* out_error) {
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    close_locked();

    std::string val_err;
    if (!validate_serial_config(config, val_err)) {
        sink_->set_last_error(val_err);
        if (out_error) {
            *out_error = val_err;
        }
        return false;
    }

    std::string device_path = config.port;
    if (device_path.rfind("\\\\.\\", 0) != 0) {
        device_path = "\\\\.\\" + device_path;
    }

    auto state = std::make_shared<SessionState>(session_seq_.load(std::memory_order_relaxed) + 1);
    auto& h = state->handle;
    h.reset(CreateFileW(
        utf8_to_wide(device_path).c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
        nullptr));

    if (!h) {
        std::string err = "打开串口失败 (" + config.port + "): " + format_win32_error(GetLastError());
        sink_->set_last_error(err);
        if (out_error) {
            *out_error = err;
        }
        return false;
    }

    SetupComm(h.h, 262144, 32768);

    DCB dcb{};
    dcb.DCBlength = sizeof(DCB);
    if (!GetCommState(h.h, &dcb)) {
        std::string err = "读取串口配置失败: " + format_win32_error(GetLastError());
        sink_->set_last_error(err);
        if (out_error) {
            *out_error = err;
        }
        return false;
    }

    dcb.BaudRate = config.baud_rate;
    dcb.ByteSize = config.data_bits;
    dcb.Parity = config.parity;
    dcb.StopBits = config.stop_bits;
    dcb.fBinary = TRUE;
    dcb.fParity = (config.parity != NOPARITY) ? TRUE : FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = config.dtr ? DTR_CONTROL_ENABLE : DTR_CONTROL_DISABLE;
    dcb.fRtsControl = config.rts ? RTS_CONTROL_ENABLE : RTS_CONTROL_DISABLE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fTXContinueOnXoff = FALSE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fErrorChar = FALSE;
    dcb.fNull = FALSE;
    dcb.fAbortOnError = FALSE;

    if (!SetCommState(h.h, &dcb)) {
        std::string err = "设置串口参数失败: " + format_win32_error(GetLastError());
        sink_->set_last_error(err);
        if (out_error) {
            *out_error = err;
        }
        return false;
    }

    COMMTIMEOUTS timeouts{};
    timeouts.ReadIntervalTimeout = 2;
    timeouts.ReadTotalTimeoutMultiplier = 0;
    timeouts.ReadTotalTimeoutConstant = 15;
    timeouts.WriteTotalTimeoutMultiplier = 0;
    timeouts.WriteTotalTimeoutConstant = 0;
    if (!SetCommTimeouts(h.h, &timeouts)) {
        std::string err = "设置串口超时失败: " + format_win32_error(GetLastError());
        sink_->set_last_error(err);
        if (out_error) {
            *out_error = err;
        }
        return false;
    }

    PurgeComm(h.h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    DWORD init_err = 0;
    ClearCommError(h.h, &init_err, nullptr);
    state->ev_err_supported = SetCommMask(h.h, EV_ERR) != FALSE;

    const auto create_event = [](UniqueWinHandle& event, BOOL manual_reset) {
        event.reset(CreateEventW(nullptr, manual_reset, FALSE, nullptr));
        return static_cast<bool>(event);
    };
    if (!create_event(state->stop_event, TRUE) || !create_event(state->wake_event, FALSE) ||
        !create_event(state->rx_event, TRUE) || !create_event(state->tx_event, TRUE)) {
        std::string err = "创建串口事件对象失败: " + format_win32_error(GetLastError());
        sink_->set_last_error(err);
        if (out_error) {
            *out_error = err;
        }
        return false;
    }

    if (state->ev_err_supported && !create_event(state->comm_event, TRUE)) {
        state->ev_err_supported = false;
    }

    state->actual_dtr = config.dtr;
    state->actual_rts = config.rts;
    try {
        // Reserve the retirement slot before starting the worker so close never allocates.
        retiring_workers_.reserve(retiring_workers_.size() + 1);
        std::promise<void> done;
        worker_.done = done.get_future().share();
        std::lock_guard lock(sink_->event_mutex);
        sink_->set_last_error({});
        worker_.thread = std::thread([state = state, sink = sink_, done = std::move(done)]() mutable {
            try {
                io_loop(state, sink);
            } catch (...) {
                {
                    std::lock_guard lock(state->tx_mutex);
                    state->accepting_writes = false;
                }
                try {
                    sink->disconnect(state->session_id, "串口后台线程异常退出");
                } catch (...) {
                    // disconnect marks the session closed before storing diagnostic text.
                }
            }
            state.reset();
            done.set_value();
        });
        sink_->active_session_id = state->session_id;
        session_seq_.store(state->session_id, std::memory_order_release);
        session_.store(state, std::memory_order_release);
        sink_->open.store(true, std::memory_order_release);
    } catch (...) {
        std::string err = "启动串口后台线程失败";
        sink_->set_last_error(err);
        if (out_error) {
            *out_error = err;
        }
        return false;
    }

    return true;
}

void SerialPort::reap_retired_workers() {
    for (auto& worker : retiring_workers_) {
        if (worker.done.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            worker.thread.join();
        }
    }
    std::erase_if(retiring_workers_, [](const Worker& worker) { return !worker.thread.joinable(); });
}

void SerialPort::close() {
    std::lock_guard lifecycle_lock(lifecycle_mutex_);
    close_locked();
}

void SerialPort::close_locked() {
    auto state = session_.exchange(nullptr, std::memory_order_acq_rel);
    {
        std::lock_guard lock(sink_->event_mutex);
        sink_->active_session_id = 0;
        sink_->open.store(false, std::memory_order_release);
        session_seq_.fetch_add(1, std::memory_order_acq_rel);
        sink_->event_queue.clear();
        sink_->queued_rx_bytes = 0;
    }
    reap_retired_workers();
    if (!state) {
        return;
    }

    {
        std::lock_guard lock(state->tx_mutex);
        state->accepting_writes = false;
        state->tx_queue.clear();
    }
    SetEvent(state->stop_event.h);
    CancelIoEx(state->handle.h, nullptr);
    if (worker_.done.wait_for(std::chrono::milliseconds(150)) == std::future_status::ready) {
        worker_.thread.join();
        state->release_handles();
        worker_.done = {};
    } else {
        retiring_workers_.push_back(std::move(worker_));
    }
}

bool SerialPort::is_open() const noexcept {
    return sink_->open.load(std::memory_order_acquire);
}

void SerialPort::io_loop(const std::shared_ptr<SessionState>& state,
                         const std::shared_ptr<EventSink>& sink) {
    using Clock = std::chrono::steady_clock;
    const uint64_t sid = state->session_id;
    const HANDLE h = state->handle.h;
    const HANDLE stop_evt = state->stop_event.h;
    const HANDLE wake_evt = state->wake_event.h;
    const HANDLE rx_evt = state->rx_event.h;
    const HANDLE tx_evt = state->tx_event.h;
    const HANDLE comm_evt = state->comm_event.h;

    std::array<uint8_t, 8192> rx_buf{};
    std::vector<uint8_t> tx_buf;
    size_t tx_buf_offset = 0;

    OVERLAPPED rx_ov{};
    OVERLAPPED tx_ov{};
    OVERLAPPED comm_ov{};
    DWORD comm_evt_mask = 0;
    bool rx_pending = false;
    bool tx_pending = false;
    bool comm_pending = false;
    bool rx_discard_pending = false;
    bool tx_cancelling = false;
    bool ev_err_supported = state->ev_err_supported;
    constexpr auto kCommPollInterval = std::chrono::milliseconds(200);
    auto tx_deadline = Clock::now();
    auto next_comm_poll = Clock::now() + kCommPollInterval;
    auto last_comm_err_emit = Clock::time_point{};
    auto last_comm_err_arrival = Clock::time_point{};
    DWORD pending_log_flags = 0;
    int consec_comm_errors = 0;
    bool running = true;

    // The overlapped structures, event mask and buffers must outlive canceled I/O,
    // including when event allocation or formatting throws inside the loop.
    auto reap_pending_io = [&] {
        if (rx_pending || tx_pending || comm_pending) {
            CancelIoEx(h, nullptr);
            DWORD count = 0;
            if (rx_pending && GetOverlappedResult(h, &rx_ov, &count, TRUE)) {
                state->account_dropped(count, false);
            }
            if (tx_pending) {
                GetOverlappedResult(h, &tx_ov, &count, TRUE);
            }
            if (comm_pending) {
                GetOverlappedResult(h, &comm_ov, &count, TRUE);
            }
        }
    };
    struct PendingIoGuard {
        decltype(reap_pending_io)& reap;
        ~PendingIoGuard() { reap(); }
    } pending_io_guard{reap_pending_io};

    auto enqueue_event = [&](SerialEvent&& ev) { sink->enqueue_event(*state, std::move(ev)); };
    auto set_last_error = [&](const std::string& err) { sink->set_session_error(sid, err); };

    auto publish_comm_error = [&](DWORD flags, size_t dropped_bytes, Clock::time_point arrival,
                                  bool notify, bool resync) {
        SerialEvent ev;
        ev.kind = SerialEvent::Kind::CommError;
        ev.session_id = sid;
        ev.arrival_time = arrival;
        ev.dropped_bytes = dropped_bytes;
        ev.comm_error_flags = flags;
        ev.notify_user = notify;
        ev.resync = resync;
        if (notify) {
            ev.message = "串口底层通信错误 (" + format_comm_error_flags(flags) +
                         ")，可能已发生丢字节或误码并已触发重同步";
        }
        enqueue_event(std::move(ev));
    };

    auto flush_pending_comm_err_log = [&] {
        const auto now = Clock::now();
        if (pending_log_flags != 0 && now - last_comm_err_emit >= std::chrono::seconds(1)) {
            publish_comm_error(pending_log_flags, 0, last_comm_err_arrival, true, false);
            pending_log_flags = 0;
            last_comm_err_emit = now;
        }
    };

    auto fail_disconnect = [&](const std::string& reason) {
        {
            std::lock_guard lock(state->tx_mutex);
            state->accepting_writes = false;
        }
        sink->disconnect(sid, reason);
        running = false;
    };

    auto handle_comm_error = [&](DWORD flags, const COMSTAT& stat, DWORD discarded_read) {
        const auto now = Clock::now();
        if (rx_pending) {
            rx_discard_pending = true;
            CancelIoEx(h, &rx_ov);
        }
        const DWORD queued = stat.cbInQue;
        const bool purged = PurgeComm(h, PURGE_RXCLEAR) != FALSE;
        const DWORD purge_error = purged ? ERROR_SUCCESS : GetLastError();
        const DWORD discarded_queue = purged ? queued : 0;
        state->account_dropped(discarded_read, true);
        state->account_dropped(discarded_queue, false);
        state->rx_comm_errors.fetch_add(1, std::memory_order_relaxed);
        pending_log_flags |= flags;
        last_comm_err_arrival = now;
        const bool notify = last_comm_err_emit == Clock::time_point{} ||
                            now - last_comm_err_emit >= std::chrono::seconds(1);
        publish_comm_error(notify ? pending_log_flags : flags,
                           static_cast<size_t>(discarded_read) + discarded_queue, now, notify, true);
        if (notify) {
            pending_log_flags = 0;
            last_comm_err_emit = now;
        }
        if (!purged) {
            fail_disconnect("清理串口接收缓冲区失败: " + format_win32_error(purge_error));
        }
    };

    auto handle_rx_error = [&](DWORD err) {
        if (WaitForSingleObject(stop_evt, 0) == WAIT_OBJECT_0) {
            running = false;
        } else if (is_fatal_comm_error(err) || err == ERROR_OPERATION_ABORTED ||
                   ++consec_comm_errors > kMaxConsecutiveCommErrors) {
            fail_disconnect("串口读取异常并断开: " + format_win32_error(err));
        }
    };

    auto check_comm_errors = [&] {
        DWORD flags = 0;
        COMSTAT stat{};
        if (!ClearCommError(h, &flags, &stat)) {
            handle_rx_error(GetLastError());
        } else if ((flags & kDataCommErrorMask) != 0) {
            handle_comm_error(flags & kDataCommErrorMask, stat, 0);
        }
    };

    auto handle_rx_bytes = [&](DWORD count) {
        if (count == 0) {
            return;
        }
        const auto arrival = Clock::now();
        state->rx_raw_bytes_total.fetch_add(count, std::memory_order_relaxed);
        DWORD flags = 0;
        COMSTAT stat{};
        if (!ClearCommError(h, &flags, &stat)) {
            const DWORD err = GetLastError();
            state->account_dropped(count, true);
            publish_comm_error(0, count, arrival, false, true);
            handle_rx_error(err);
            return;
        }
        if ((flags & kDataCommErrorMask) != 0) {
            handle_comm_error(flags & kDataCommErrorMask, stat, count);
            return;
        }
        consec_comm_errors = 0;
        SerialEvent ev;
        ev.kind = SerialEvent::Kind::Data;
        ev.session_id = sid;
        ev.arrival_time = arrival;
        ev.bytes.assign(rx_buf.begin(), rx_buf.begin() + count);
        enqueue_event(std::move(ev));
    };

    auto fail_tx = [&](const std::string& reason) {
        {
            std::lock_guard<std::mutex> lock(state->tx_mutex);
            state->tx_queue.clear();
        }
        tx_buf.clear();
        tx_buf_offset = 0;
        set_last_error(reason);
        SerialEvent ev;
        ev.kind = SerialEvent::Kind::TxError;
        ev.session_id = sid;
        ev.arrival_time = std::chrono::steady_clock::now();
        ev.message = reason;
        enqueue_event(std::move(ev));
    };

    auto reap_tx = [&] {
        DWORD written = 0;
        const BOOL ok = GetOverlappedResult(h, &tx_ov, &written, FALSE);
        const DWORD err = ok ? ERROR_SUCCESS : GetLastError();
        if (err == ERROR_IO_INCOMPLETE) {
            return;
        }
        const bool was_cancelling = tx_cancelling;
        tx_pending = false;
        tx_cancelling = false;
        if (ok && written > 0) {
            tx_buf_offset += written;
            state->tx_bytes_total.fetch_add(written, std::memory_order_relaxed);
        } else if (was_cancelling && (ok || err == ERROR_OPERATION_ABORTED)) {
            fail_tx("串口发送超时");
        } else if (ok) {
            fail_tx("串口发送写入 0 字节");
        } else if (err == ERROR_OPERATION_ABORTED &&
                   WaitForSingleObject(stop_evt, 0) == WAIT_OBJECT_0) {
            running = false;
        } else {
            fail_tx("串口发送失败: " + format_win32_error(err));
        }
    };

    auto check_tx_deadline = [&] {
        if (tx_pending && !tx_cancelling && Clock::now() >= tx_deadline) {
            if (!CancelIoEx(h, &tx_ov) && GetLastError() == ERROR_NOT_FOUND) {
                reap_tx();
            }
            tx_cancelling = tx_pending;
        }
    };

    auto check_ready_tx = [&] {
        if (tx_pending && WaitForSingleObject(tx_evt, 0) == WAIT_OBJECT_0) {
            reap_tx();
        }
        check_tx_deadline();
    };

    auto poll_comm_errors = [&] {
        const auto now = Clock::now();
        if (now >= next_comm_poll) {
            next_comm_poll = now + kCommPollInterval;
            check_comm_errors();
            flush_pending_comm_err_log();
        }
    };

    while (running && WaitForSingleObject(stop_evt, 0) != WAIT_OBJECT_0) {
        if (ev_err_supported && !comm_pending) {
            ResetEvent(comm_evt);
            comm_ov = {};
            comm_ov.hEvent = comm_evt;
            comm_evt_mask = 0;
            if (WaitCommEvent(h, &comm_evt_mask, &comm_ov)) {
                if ((comm_evt_mask & EV_ERR) != 0) {
                    check_comm_errors();
                }
            } else {
                const DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    comm_pending = true;
                } else {
                    ev_err_supported = false;
                    if (is_fatal_comm_error(err)) {
                        handle_rx_error(err);
                    }
                }
            }
        }
        poll_comm_errors();
        check_ready_tx();

        int sync_reads = 0;
        while (running && !rx_pending && sync_reads < 4 &&
               WaitForSingleObject(stop_evt, 0) != WAIT_OBJECT_0) {
            ResetEvent(rx_evt);
            rx_ov = {};
            rx_ov.hEvent = rx_evt;
            DWORD bytes_read = 0;
            if (ReadFile(h, rx_buf.data(), static_cast<DWORD>(rx_buf.size()), &bytes_read, &rx_ov)) {
                consec_comm_errors = 0;
                handle_rx_bytes(bytes_read);
                ++sync_reads;
                if (bytes_read == 0) {
                    break;
                }
            } else {
                const DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    rx_pending = true;
                } else {
                    handle_rx_error(err);
                }
            }
        }
        check_ready_tx();
        if (!running || WaitForSingleObject(stop_evt, 0) == WAIT_OBJECT_0) {
            break;
        }

        // 2. Process queued DTR/RTS control requests
        bool do_dtr = false;
        bool dtr_val = false;
        bool do_rts = false;
        bool rts_val = false;
        {
            std::lock_guard<std::mutex> lock(state->tx_mutex);
            if (state->pending_dtr_req) {
                do_dtr = true;
                dtr_val = state->pending_dtr_val;
                state->pending_dtr_req = false;
            }
            if (state->pending_rts_req) {
                do_rts = true;
                rts_val = state->pending_rts_val;
                state->pending_rts_req = false;
            }
        }
        if (do_dtr || do_rts) {
            bool ctrl_ok = true;
            std::string ctrl_err;
            if (do_dtr) {
                if (EscapeCommFunction(h, dtr_val ? SETDTR : CLRDTR)) {
                    state->actual_dtr = dtr_val;
                } else {
                    ctrl_ok = false;
                    ctrl_err = "设置 DTR 失败: " + format_win32_error(GetLastError());
                }
            }
            if (do_rts) {
                if (EscapeCommFunction(h, rts_val ? SETRTS : CLRRTS)) {
                    state->actual_rts = rts_val;
                } else {
                    ctrl_ok = false;
                    if (!ctrl_err.empty()) ctrl_err += "; ";
                    ctrl_err += "设置 RTS 失败: " + format_win32_error(GetLastError());
                }
            }
            SerialEvent ev;
            ev.kind = SerialEvent::Kind::ControlStatus;
            ev.session_id = sid;
            ev.arrival_time = std::chrono::steady_clock::now();
            ev.dtr = state->actual_dtr;
            ev.rts = state->actual_rts;
            if (!ctrl_ok) {
                ev.message = ctrl_err;
                set_last_error(ctrl_err);
            }
            enqueue_event(std::move(ev));
        }

        // 3. Arm overlapped TX if idle and bytes are pending
        int sync_writes = 0;
        while (running && !tx_pending && sync_writes < 4 &&
               WaitForSingleObject(stop_evt, 0) != WAIT_OBJECT_0) {
            if (tx_buf_offset >= tx_buf.size()) {
                tx_buf.clear();
                tx_buf_offset = 0;
                std::lock_guard<std::mutex> lock(state->tx_mutex);
                if (state->tx_queue.empty()) {
                    break;
                }
                const size_t chunk = std::min<size_t>(state->tx_queue.size(), 16384);
                tx_buf.reserve(chunk);
                for (size_t i = 0; i < chunk; ++i) {
                    tx_buf.push_back(state->tx_queue.front());
                    state->tx_queue.pop_front();
                }
            }

            ResetEvent(tx_evt);
            tx_ov = {};
            tx_ov.hEvent = tx_evt;
            DWORD written = 0;
            const DWORD to_write = static_cast<DWORD>(tx_buf.size() - tx_buf_offset);
            BOOL ok = WriteFile(h, tx_buf.data() + tx_buf_offset, to_write, &written, &tx_ov);
            if (ok) {
                if (written == 0) {
                    fail_tx("串口发送写入 0 字节");
                    break;
                }
                tx_buf_offset += written;
                state->tx_bytes_total.fetch_add(written, std::memory_order_relaxed);
                ++sync_writes;
            } else {
                DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    tx_pending = true;
                    tx_cancelling = false;
                    tx_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kTxTimeoutMs);
                } else {
                    fail_tx("串口发送失败: " + format_win32_error(err));
                    break;
                }
            }
        }
        if (!running) {
            break;
        }

        check_tx_deadline();

        std::array<HANDLE, 5> wait_handles{stop_evt, wake_evt};
        DWORD wait_count = 2;
        const auto add_pending = [&](bool pending, HANDLE event) -> DWORD {
            if (!pending) {
                return MAXDWORD;
            }
            wait_handles[wait_count] = event;
            return WAIT_OBJECT_0 + wait_count++;
        };
        const DWORD idx_comm = add_pending(comm_pending, comm_evt);
        const DWORD idx_rx = add_pending(rx_pending, rx_evt);
        const DWORD idx_tx = add_pending(tx_pending, tx_evt);

        const auto ms_until = [](Clock::time_point deadline) -> DWORD {
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
            return static_cast<DWORD>(std::max<int64_t>(0, remaining.count()));
        };
        DWORD timeout_ms = std::min<DWORD>(200, ms_until(next_comm_poll));
        if (!rx_pending) {
            timeout_ms = std::min<DWORD>(timeout_ms, sync_reads == 4 ? 0 : 10);
        }
        if (tx_pending) {
            timeout_ms = std::min<DWORD>(timeout_ms, tx_cancelling ? 50 : ms_until(tx_deadline));
        } else if (sync_writes == 4) {
            timeout_ms = 0;
        }

        const DWORD res = WaitForMultipleObjects(wait_count, wait_handles.data(), FALSE, timeout_ms);
        if (res == WAIT_FAILED) {
            fail_disconnect("串口事件等待失败: " + format_win32_error(GetLastError()));
            break;
        }
        if (res == WAIT_OBJECT_0 || WaitForSingleObject(stop_evt, 0) == WAIT_OBJECT_0) {
            break;
        }

        if (comm_pending && (res == idx_comm || WaitForSingleObject(comm_evt, 0) == WAIT_OBJECT_0)) {
            DWORD ignored = 0;
            const BOOL ok = GetOverlappedResult(h, &comm_ov, &ignored, FALSE);
            const DWORD err = ok ? ERROR_SUCCESS : GetLastError();
            if (err != ERROR_IO_INCOMPLETE) {
                comm_pending = false;
                if (ok && (comm_evt_mask & EV_ERR) != 0) {
                    check_comm_errors();
                } else if (!ok) {
                    ev_err_supported = false;
                    if (is_fatal_comm_error(err)) {
                        handle_rx_error(err);
                    }
                }
            }
        }
        if (running) {
            poll_comm_errors();
        }
        if (rx_pending && (res == idx_rx || WaitForSingleObject(rx_evt, 0) == WAIT_OBJECT_0)) {
            DWORD bytes_read = 0;
            const BOOL ok = GetOverlappedResult(h, &rx_ov, &bytes_read, FALSE);
            const DWORD err = ok ? ERROR_SUCCESS : GetLastError();
            if (err != ERROR_IO_INCOMPLETE) {
                rx_pending = false;
                if (rx_discard_pending || !running) {
                    rx_discard_pending = false;
                    if (ok && bytes_read > 0) {
                        state->account_dropped(bytes_read, false);
                        publish_comm_error(0, bytes_read, Clock::now(), false, false);
                    } else if (!ok && err != ERROR_OPERATION_ABORTED && running) {
                        handle_rx_error(err);
                    }
                } else if (ok) {
                    consec_comm_errors = 0;
                    handle_rx_bytes(bytes_read);
                } else {
                    handle_rx_error(err);
                }
            }
        }
        if (tx_pending && (res == idx_tx || WaitForSingleObject(tx_evt, 0) == WAIT_OBJECT_0)) {
            reap_tx();
        }
        check_tx_deadline();
    }
}

size_t SerialPort::drain_events(std::vector<SerialEvent>& out) {
    std::lock_guard lock(sink_->event_mutex);
    auto& queue = sink_->event_queue;
    const size_t n = queue.size();
    if (n == 0) {
        return 0;
    }
    if (out.empty()) {
        out.swap(queue);
    } else {
        out.reserve(out.size() + n);
        for (auto& ev : queue) {
            out.push_back(std::move(ev));
        }
        queue.clear();
    }
    sink_->queued_rx_bytes = 0;
    return n;
}

bool SerialPort::write(std::span<const uint8_t> data, std::string* out_error) {
    auto state = session_.load(std::memory_order_acquire);
    if (state) {
        std::lock_guard lock(state->tx_mutex);
        if (state->accepting_writes) {
            if (data.size() > kMaxTxQueueBytes - state->tx_queue.size()) {
                const std::string err = "串口发送队列已满";
                sink_->set_session_error(state->session_id, err);
                if (out_error) {
                    *out_error = err;
                }
                return false;
            }
            if (!data.empty()) {
                state->tx_queue.insert(state->tx_queue.end(), data.begin(), data.end());
                SetEvent(state->wake_event.h);
            }
            return true;
        }
    }
    if (out_error) {
        *out_error = "串口未打开";
    }
    return false;
}

void SerialPort::set_dtr(bool enable) {
    if (auto state = session_.load(std::memory_order_acquire)) {
        std::lock_guard lock(state->tx_mutex);
        if (state->accepting_writes) {
            state->pending_dtr_req = true;
            state->pending_dtr_val = enable;
            SetEvent(state->wake_event.h);
        }
    }
}

void SerialPort::set_rts(bool enable) {
    if (auto state = session_.load(std::memory_order_acquire)) {
        std::lock_guard lock(state->tx_mutex);
        if (state->accepting_writes) {
            state->pending_rts_req = true;
            state->pending_rts_val = enable;
            SetEvent(state->wake_event.h);
        }
    }
}

uint64_t SerialPort::rx_bytes_total() const noexcept {
    const auto state = session_.load(std::memory_order_acquire);
    return state ? state->rx_bytes_total.load(std::memory_order_relaxed) : 0;
}

uint64_t SerialPort::rx_raw_bytes_total() const noexcept {
    const auto state = session_.load(std::memory_order_acquire);
    return state ? state->rx_raw_bytes_total.load(std::memory_order_relaxed) : 0;
}

uint64_t SerialPort::rx_dropped_bytes() const noexcept {
    const auto state = session_.load(std::memory_order_acquire);
    return state ? state->rx_dropped_bytes.load(std::memory_order_relaxed) : 0;
}

uint64_t SerialPort::rx_comm_errors() const noexcept {
    const auto state = session_.load(std::memory_order_acquire);
    return state ? state->rx_comm_errors.load(std::memory_order_relaxed) : 0;
}

uint64_t SerialPort::tx_bytes_total() const noexcept {
    const auto state = session_.load(std::memory_order_acquire);
    return state ? state->tx_bytes_total.load(std::memory_order_relaxed) : 0;
}

std::string SerialPort::last_error() const {
    std::lock_guard lock(sink_->err_mutex);
    return sink_->last_error;
}

} // namespace wavedock
