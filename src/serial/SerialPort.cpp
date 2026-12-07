#include "serial/SerialPort.hpp"

#include <windows.h>
#include <setupapi.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <cstring>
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
    HANDLE release() {
        HANDLE tmp = h;
        h = nullptr;
        return tmp;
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

SerialPort::~SerialPort() {
    close();
}

bool SerialPort::open(const SerialConfig& config, std::string* out_error) {
    close();

    std::string val_err;
    if (!validate_serial_config(config, val_err)) {
        set_last_error(val_err);
        if (out_error) {
            *out_error = val_err;
        }
        return false;
    }

    std::string device_path = config.port;
    if (device_path.rfind("\\\\.\\", 0) != 0) {
        device_path = "\\\\.\\" + device_path;
    }

    UniqueWinHandle h(CreateFileW(
        utf8_to_wide(device_path).c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
        nullptr));

    if (!h) {
        std::string err = "打开串口失败 (" + config.port + "): " + format_win32_error(GetLastError());
        set_last_error(err);
        if (out_error) {
            *out_error = err;
        }
        return false;
    }

    SetupComm(h.h, 65536, 16384);

    DCB dcb{};
    dcb.DCBlength = sizeof(DCB);
    if (!GetCommState(h.h, &dcb)) {
        std::string err = "读取串口配置失败: " + format_win32_error(GetLastError());
        set_last_error(err);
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
        set_last_error(err);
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
        set_last_error(err);
        if (out_error) {
            *out_error = err;
        }
        return false;
    }

    PurgeComm(h.h, PURGE_RXCLEAR | PURGE_TXCLEAR);

    UniqueWinHandle stop_evt(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    UniqueWinHandle wake_evt(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    UniqueWinHandle rx_evt(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    UniqueWinHandle tx_evt(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!stop_evt || !wake_evt || !rx_evt || !tx_evt) {
        std::string err = "创建串口事件对象失败: " + format_win32_error(GetLastError());
        set_last_error(err);
        if (out_error) {
            *out_error = err;
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(event_mutex_);
        event_queue_.clear();
        queued_rx_bytes_ = 0;
    }
    {
        std::lock_guard<std::mutex> lock(tx_mutex_);
        tx_queue_.clear();
        pending_dtr_req_ = false;
        pending_rts_req_ = false;
        actual_dtr_ = config.dtr;
        actual_rts_ = config.rts;
    }
    rx_bytes_total_.store(0, std::memory_order_relaxed);
    rx_dropped_bytes_.store(0, std::memory_order_relaxed);
    tx_bytes_total_.store(0, std::memory_order_relaxed);
    set_last_error({});

    handle_ = h.release();
    stop_event_ = stop_evt.release();
    wake_event_ = wake_evt.release();
    rx_event_ = rx_evt.release();
    tx_event_ = tx_evt.release();
    open_.store(true, std::memory_order_release);
    accepting_writes_.store(true, std::memory_order_release);

    try {
        io_thread_ = std::thread(&SerialPort::io_loop, this);
    } catch (...) {
        accepting_writes_.store(false, std::memory_order_release);
        open_.store(false, std::memory_order_release);
        if (handle_) { CloseHandle(static_cast<HANDLE>(handle_)); handle_ = nullptr; }
        if (stop_event_) { CloseHandle(static_cast<HANDLE>(stop_event_)); stop_event_ = nullptr; }
        if (wake_event_) { CloseHandle(static_cast<HANDLE>(wake_event_)); wake_event_ = nullptr; }
        if (rx_event_) { CloseHandle(static_cast<HANDLE>(rx_event_)); rx_event_ = nullptr; }
        if (tx_event_) { CloseHandle(static_cast<HANDLE>(tx_event_)); tx_event_ = nullptr; }
        std::string err = "启动串口后台线程失败";
        set_last_error(err);
        if (out_error) {
            *out_error = err;
        }
        return false;
    }

    return true;
}

void SerialPort::close() {
    accepting_writes_.store(false, std::memory_order_release);
    open_.store(false, std::memory_order_release);

    if (stop_event_) {
        SetEvent(static_cast<HANDLE>(stop_event_));
    }

    if (io_thread_.joinable()) {
        io_thread_.join();
    }

    if (handle_) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
    if (stop_event_) {
        CloseHandle(static_cast<HANDLE>(stop_event_));
        stop_event_ = nullptr;
    }
    if (wake_event_) {
        CloseHandle(static_cast<HANDLE>(wake_event_));
        wake_event_ = nullptr;
    }
    if (rx_event_) {
        CloseHandle(static_cast<HANDLE>(rx_event_));
        rx_event_ = nullptr;
    }
    if (tx_event_) {
        CloseHandle(static_cast<HANDLE>(tx_event_));
        tx_event_ = nullptr;
    }

    std::lock_guard<std::mutex> lock(tx_mutex_);
    tx_queue_.clear();
}

void SerialPort::enqueue_event(SerialEvent&& ev) {
    std::lock_guard<std::mutex> lock(event_mutex_);
    if (ev.kind == SerialEvent::Kind::Data) {
        if (queued_rx_bytes_ + ev.bytes.size() > kMaxRxStagingBytes) {
            const size_t dropped = ev.bytes.size();
            rx_dropped_bytes_.fetch_add(dropped, std::memory_order_relaxed);
            if (!event_queue_.empty() && event_queue_.back().kind == SerialEvent::Kind::RxOverflow) {
                event_queue_.back().dropped_bytes += dropped;
            } else {
                SerialEvent ov;
                ov.kind = SerialEvent::Kind::RxOverflow;
                ov.arrival_time = ev.arrival_time;
                ov.dropped_bytes = dropped;
                ov.message = "RX 接收队列已满，发生数据丢帧并已触发重同步";
                event_queue_.push_back(std::move(ov));
            }
            return;
        }
        rx_bytes_total_.fetch_add(ev.bytes.size(), std::memory_order_relaxed);
        queued_rx_bytes_ += ev.bytes.size();
    }
    event_queue_.push_back(std::move(ev));
}

void SerialPort::io_loop() {
    HANDLE h = static_cast<HANDLE>(handle_);
    HANDLE stop_evt = static_cast<HANDLE>(stop_event_);
    HANDLE wake_evt = static_cast<HANDLE>(wake_event_);
    HANDLE rx_evt = static_cast<HANDLE>(rx_event_);
    HANDLE tx_evt = static_cast<HANDLE>(tx_event_);

    std::vector<uint8_t> rx_buf(8192);
    std::vector<uint8_t> tx_buf;
    size_t tx_buf_offset = 0;

    OVERLAPPED rx_ov{};
    rx_ov.hEvent = rx_evt;
    OVERLAPPED tx_ov{};
    tx_ov.hEvent = tx_evt;

    bool rx_pending = false;
    bool tx_pending = false;
    auto tx_deadline = std::chrono::steady_clock::now();
    int consec_comm_errors = 0;
    bool running = true;

    auto handle_rx_bytes = [&](DWORD count) {
        if (count == 0) {
            return;
        }
        SerialEvent ev;
        ev.kind = SerialEvent::Kind::Data;
        ev.arrival_time = std::chrono::steady_clock::now();
        ev.bytes.assign(rx_buf.begin(), rx_buf.begin() + count);
        enqueue_event(std::move(ev));
    };

    auto fail_disconnect = [&](const std::string& reason) {
        set_last_error(reason);
        accepting_writes_.store(false, std::memory_order_release);
        open_.store(false, std::memory_order_release);
        SerialEvent ev;
        ev.kind = SerialEvent::Kind::Disconnected;
        ev.arrival_time = std::chrono::steady_clock::now();
        ev.message = reason;
        enqueue_event(std::move(ev));
        running = false;
    };

    auto handle_rx_error = [&](DWORD err) {
        if (err == ERROR_OPERATION_ABORTED &&
            WaitForSingleObject(stop_evt, 0) == WAIT_OBJECT_0) {
            running = false;
            return;
        }
        if (is_fatal_comm_error(err) || err == ERROR_OPERATION_ABORTED) {
            fail_disconnect("串口连接已断开: " + format_win32_error(err));
            return;
        }
        DWORD com_err = 0;
        if (!ClearCommError(h, &com_err, nullptr) || ++consec_comm_errors > kMaxConsecutiveCommErrors) {
            fail_disconnect("串口读取异常并断开: " + format_win32_error(err));
        }
    };

    auto fail_tx = [&](const std::string& reason) {
        {
            std::lock_guard<std::mutex> lock(tx_mutex_);
            tx_queue_.clear();
        }
        tx_buf.clear();
        tx_buf_offset = 0;
        set_last_error(reason);
        SerialEvent ev;
        ev.kind = SerialEvent::Kind::TxError;
        ev.arrival_time = std::chrono::steady_clock::now();
        ev.message = reason;
        enqueue_event(std::move(ev));
    };

    while (running) {
        if (WaitForSingleObject(stop_evt, 0) == WAIT_OBJECT_0) {
            break;
        }

        // 1. Arm overlapped RX if idle (bounded synchronous bursts)
        int sync_reads = 0;
        while (running && !rx_pending && sync_reads < 8) {
            ResetEvent(rx_evt);
            std::memset(&rx_ov, 0, sizeof(rx_ov));
            rx_ov.hEvent = rx_evt;
            DWORD bytes_read = 0;
            BOOL ok = ReadFile(h, rx_buf.data(), static_cast<DWORD>(rx_buf.size()), &bytes_read, &rx_ov);
            if (ok) {
                consec_comm_errors = 0;
                handle_rx_bytes(bytes_read);
                ++sync_reads;
                if (bytes_read == 0) {
                    // Timeout returned synchronously with 0 bytes; fall through to wait/tx check.
                    break;
                }
            } else {
                DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    rx_pending = true;
                } else {
                    handle_rx_error(err);
                }
            }
        }
        if (!running) {
            break;
        }

        // 2. Process queued DTR/RTS control requests
        bool do_dtr = false;
        bool dtr_val = false;
        bool do_rts = false;
        bool rts_val = false;
        {
            std::lock_guard<std::mutex> lock(tx_mutex_);
            if (pending_dtr_req_) {
                do_dtr = true;
                dtr_val = pending_dtr_val_;
                pending_dtr_req_ = false;
            }
            if (pending_rts_req_) {
                do_rts = true;
                rts_val = pending_rts_val_;
                pending_rts_req_ = false;
            }
        }
        if (do_dtr || do_rts) {
            bool ctrl_ok = true;
            std::string ctrl_err;
            if (do_dtr) {
                if (EscapeCommFunction(h, dtr_val ? SETDTR : CLRDTR)) {
                    actual_dtr_ = dtr_val;
                } else {
                    ctrl_ok = false;
                    ctrl_err = "设置 DTR 失败: " + format_win32_error(GetLastError());
                }
            }
            if (do_rts) {
                if (EscapeCommFunction(h, rts_val ? SETRTS : CLRRTS)) {
                    actual_rts_ = rts_val;
                } else {
                    ctrl_ok = false;
                    if (!ctrl_err.empty()) ctrl_err += "; ";
                    ctrl_err += "设置 RTS 失败: " + format_win32_error(GetLastError());
                }
            }
            SerialEvent ev;
            ev.kind = SerialEvent::Kind::ControlStatus;
            ev.arrival_time = std::chrono::steady_clock::now();
            ev.dtr = actual_dtr_;
            ev.rts = actual_rts_;
            if (!ctrl_ok) {
                ev.message = ctrl_err;
                set_last_error(ctrl_err);
            }
            enqueue_event(std::move(ev));
        }

        // 3. Arm overlapped TX if idle and bytes are pending
        while (running && !tx_pending) {
            if (tx_buf_offset >= tx_buf.size()) {
                tx_buf.clear();
                tx_buf_offset = 0;
                std::lock_guard<std::mutex> lock(tx_mutex_);
                if (tx_queue_.empty()) {
                    break;
                }
                const size_t chunk = std::min<size_t>(tx_queue_.size(), 16384);
                tx_buf.reserve(chunk);
                for (size_t i = 0; i < chunk; ++i) {
                    tx_buf.push_back(tx_queue_.front());
                    tx_queue_.pop_front();
                }
            }

            ResetEvent(tx_evt);
            std::memset(&tx_ov, 0, sizeof(tx_ov));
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
                tx_bytes_total_.fetch_add(written, std::memory_order_relaxed);
            } else {
                DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    tx_pending = true;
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

        // 4. Wait for stop, wake, rx completion, or tx completion
        std::array<HANDLE, 4> wait_handles{};
        DWORD wait_count = 0;
        const DWORD idx_stop = wait_count;
        wait_handles[wait_count++] = stop_evt;
        const DWORD idx_wake = wait_count;
        wait_handles[wait_count++] = wake_evt;
        DWORD idx_rx = DWORD(-1);
        if (rx_pending) {
            idx_rx = wait_count;
            wait_handles[wait_count++] = rx_evt;
        }
        DWORD idx_tx = DWORD(-1);
        if (tx_pending) {
            idx_tx = wait_count;
            wait_handles[wait_count++] = tx_evt;
        }

        DWORD timeout_ms = INFINITE;
        if (tx_pending) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= tx_deadline) {
                timeout_ms = 0;
            } else {
                timeout_ms = static_cast<DWORD>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(tx_deadline - now).count() + 1);
            }
        } else if (!rx_pending) {
            timeout_ms = 10;
        }

        const DWORD res = WaitForMultipleObjects(wait_count, wait_handles.data(), FALSE, timeout_ms);
        if (res == WAIT_OBJECT_0 + idx_stop) {
            break;
        }
        if (res == WAIT_OBJECT_0 + idx_wake) {
            continue;
        }
        if (rx_pending && res == WAIT_OBJECT_0 + idx_rx) {
            DWORD bytes_read = 0;
            BOOL ok = GetOverlappedResult(h, &rx_ov, &bytes_read, FALSE);
            rx_pending = false;
            ResetEvent(rx_evt);
            if (ok) {
                consec_comm_errors = 0;
                handle_rx_bytes(bytes_read);
            } else {
                handle_rx_error(GetLastError());
            }
            continue;
        }
        if (tx_pending && res == WAIT_OBJECT_0 + idx_tx) {
            DWORD written = 0;
            BOOL ok = GetOverlappedResult(h, &tx_ov, &written, FALSE);
            tx_pending = false;
            ResetEvent(tx_evt);
            if (!ok) {
                DWORD err = GetLastError();
                if (err == ERROR_OPERATION_ABORTED &&
                    WaitForSingleObject(stop_evt, 0) == WAIT_OBJECT_0) {
                    break;
                }
                fail_tx("串口发送失败: " + format_win32_error(err));
            } else if (written == 0) {
                fail_tx("串口发送超时");
            } else {
                tx_buf_offset += written;
                tx_bytes_total_.fetch_add(written, std::memory_order_relaxed);
            }
            continue;
        }
        if (res == WAIT_TIMEOUT && tx_pending) {
            CancelIoEx(h, &tx_ov);
            DWORD written = 0;
            GetOverlappedResult(h, &tx_ov, &written, TRUE);
            tx_pending = false;
            ResetEvent(tx_evt);
            fail_tx("串口发送超时");
        }
    }

    if (rx_pending || tx_pending) {
        CancelIoEx(h, nullptr);
        DWORD dummy = 0;
        if (rx_pending) {
            GetOverlappedResult(h, &rx_ov, &dummy, TRUE);
        }
        if (tx_pending) {
            GetOverlappedResult(h, &tx_ov, &dummy, TRUE);
        }
    }
}

size_t SerialPort::drain_events(std::vector<SerialEvent>& out) {
    std::lock_guard<std::mutex> lock(event_mutex_);
    const size_t n = event_queue_.size();
    if (n == 0) {
        return 0;
    }
    if (out.empty()) {
        out.swap(event_queue_);
    } else {
        for (auto& ev : event_queue_) {
            out.push_back(std::move(ev));
        }
        event_queue_.clear();
    }
    queued_rx_bytes_ = 0;
    return n;
}

bool SerialPort::write(std::span<const uint8_t> data, std::string* out_error) {
    if (!accepting_writes_.load(std::memory_order_acquire) || !open_.load(std::memory_order_acquire)) {
        if (out_error) {
            *out_error = "串口未打开";
        }
        return false;
    }
    if (data.empty()) {
        return true;
    }

    {
        std::lock_guard<std::mutex> lock(tx_mutex_);
        if (tx_queue_.size() + data.size() > kMaxTxQueueBytes) {
            std::string err = "串口发送队列已满";
            set_last_error(err);
            if (out_error) {
                *out_error = err;
            }
            return false;
        }
        tx_queue_.insert(tx_queue_.end(), data.begin(), data.end());
    }

    if (wake_event_) {
        SetEvent(static_cast<HANDLE>(wake_event_));
    }
    return true;
}

void SerialPort::set_dtr(bool enable) {
    if (!open_.load(std::memory_order_acquire)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(tx_mutex_);
        pending_dtr_req_ = true;
        pending_dtr_val_ = enable;
    }
    if (wake_event_) {
        SetEvent(static_cast<HANDLE>(wake_event_));
    }
}

void SerialPort::set_rts(bool enable) {
    if (!open_.load(std::memory_order_acquire)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(tx_mutex_);
        pending_rts_req_ = true;
        pending_rts_val_ = enable;
    }
    if (wake_event_) {
        SetEvent(static_cast<HANDLE>(wake_event_));
    }
}

void SerialPort::set_last_error(const std::string& err) {
    std::lock_guard<std::mutex> lock(err_mutex_);
    last_error_ = err;
}

std::string SerialPort::last_error() const {
    std::lock_guard<std::mutex> lock(err_mutex_);
    return last_error_;
}

} // namespace wavedock
