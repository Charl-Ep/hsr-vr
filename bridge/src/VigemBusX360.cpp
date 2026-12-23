#include "VigemBusX360.hpp"

#include <SetupAPI.h>
#include <winioctl.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace hksr::vr::bridge {
namespace {

// Official ViGEmBus device interface GUID {96E42B22-F5E9-42F8-B043-ED0F932F014F}
constexpr GUID kGuidVigemBusInterface = {
    0x96E42B22u, 0xF5E9u, 0x42F8u, {0xB0u, 0x43u, 0xEDu, 0x0Fu, 0x93u, 0x2Fu, 0x01u, 0x4Fu}};

constexpr ULONG kVigemCommonVersion = 0x0001u;
constexpr ULONG kVigemIoctlBase = 0x801u;
constexpr ULONG kVigemMaxTargets = 256u;

constexpr DWORD kIoctlVigemPluginTarget =
    CTL_CODE(FILE_DEVICE_BUS_EXTENDER, kVigemIoctlBase + 0x000u, METHOD_BUFFERED, FILE_WRITE_DATA);
constexpr DWORD kIoctlVigemUnplugTarget =
    CTL_CODE(FILE_DEVICE_BUS_EXTENDER, kVigemIoctlBase + 0x001u, METHOD_BUFFERED, FILE_WRITE_DATA);
constexpr DWORD kIoctlVigemCheckVersion =
    CTL_CODE(FILE_DEVICE_BUS_EXTENDER, kVigemIoctlBase + 0x002u, METHOD_BUFFERED, FILE_WRITE_DATA);
constexpr DWORD kIoctlVigemWaitDeviceReady =
    CTL_CODE(FILE_DEVICE_BUS_EXTENDER, kVigemIoctlBase + 0x003u, METHOD_BUFFERED, FILE_WRITE_DATA);
constexpr DWORD kIoctlXusbRequestNotification =
    CTL_CODE(FILE_DEVICE_BUS_EXTENDER, kVigemIoctlBase + 0x200u, METHOD_BUFFERED, FILE_WRITE_DATA | FILE_READ_DATA);
constexpr DWORD kIoctlXusbSubmitReport =
    CTL_CODE(FILE_DEVICE_BUS_EXTENDER, kVigemIoctlBase + 0x201u, METHOD_BUFFERED, FILE_WRITE_DATA);

struct VigemCheckVersionReq {
    ULONG size = sizeof(VigemCheckVersionReq);
    ULONG version = kVigemCommonVersion;
};

struct VigemPluginTargetReq {
    ULONG size = sizeof(VigemPluginTargetReq);
    ULONG serial_no = 0;
    ULONG target_type = 0; // 0 = Xbox360Wired
    USHORT vendor_id = 0x045Eu;
    USHORT product_id = 0x028Eu;
};

struct VigemUnplugTargetReq {
    ULONG size = sizeof(VigemUnplugTargetReq);
    ULONG serial_no = 0;
};

struct VigemWaitDeviceReadyReq {
    ULONG size = sizeof(VigemWaitDeviceReadyReq);
    ULONG serial_no = 0;
};

struct XusbWireReport {
    USHORT buttons = 0;
    BYTE left_trigger = 0;
    BYTE right_trigger = 0;
    SHORT thumb_lx = 0;
    SHORT thumb_ly = 0;
    SHORT thumb_rx = 0;
    SHORT thumb_ry = 0;
};

struct XusbSubmitReportReq {
    ULONG size = sizeof(XusbSubmitReportReq);
    ULONG serial_no = 0;
    XusbWireReport report{};
};

struct XusbRequestNotificationReq {
    ULONG size = sizeof(XusbRequestNotificationReq);
    ULONG serial_no = 0;
    UCHAR large_motor = 0;
    UCHAR small_motor = 0;
    UCHAR led_number = 0;
};

struct ScopedEvent {
    HANDLE h = nullptr;
    ScopedEvent() noexcept : h(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~ScopedEvent() noexcept {
        if (h)
            CloseHandle(h);
    }
    ScopedEvent(const ScopedEvent&) = delete;
    ScopedEvent& operator=(const ScopedEvent&) = delete;
};

bool SyncOverlappedIoctl(HANDLE device, DWORD ioctl, void* in_buf, DWORD in_size,
                         void* out_buf, DWORD out_size, HANDLE evt, DWORD* last_err_out = nullptr) noexcept {
    if (device == INVALID_HANDLE_VALUE || !evt)
        return false;
    ResetEvent(evt);
    OVERLAPPED ol{};
    ol.hEvent = evt;
    DWORD transferred = 0;
    const BOOL ok = DeviceIoControl(device, ioctl, in_buf, in_size, out_buf, out_size, &transferred, &ol);
    if (ok)
        return true;
    const DWORD err = GetLastError();
    if (err != ERROR_IO_PENDING) {
        if (last_err_out)
            *last_err_out = err;
        return false;
    }
    if (GetOverlappedResult(device, &ol, &transferred, TRUE) != FALSE)
        return true;
    if (last_err_out)
        *last_err_out = GetLastError();
    return false;
}

} // namespace

VigemBusX360::~VigemBusX360() {
    Shutdown();
}

void VigemBusX360::StopNotifyThread() noexcept {
    stop_notify_.store(true, std::memory_order_release);
    if (notify_stop_event_)
        SetEvent(notify_stop_event_);
    if (bus_handle_ != INVALID_HANDLE_VALUE)
        CancelIoEx(bus_handle_, nullptr);
    if (notify_thread_.joinable())
        notify_thread_.join();
}

void VigemBusX360::Shutdown() noexcept {
    if (shutting_down_)
        return;
    shutting_down_ = true;

    StopNotifyThread();

    const bool was_plugged = plugged_in_;
    const std::uint32_t prev_serial = serial_no_;
    plugged_in_ = false;
    serial_no_ = 0;

    if (bus_handle_ != INVALID_HANDLE_VALUE && was_plugged && prev_serial != 0) {
        // Non-recursive best-effort neutral release (P0 fix: never re-enter Shutdown from SubmitReport!)
        XusbSubmitReportReq neutral{};
        neutral.serial_no = prev_serial;
        if (submit_event_) {
            (void)SyncOverlappedIoctl(bus_handle_, kIoctlXusbSubmitReport, &neutral, sizeof(neutral),
                                      nullptr, 0, submit_event_);
        }
        ScopedEvent ev;
        VigemUnplugTargetReq unplug{};
        unplug.serial_no = prev_serial;
        if (ev.h) {
            (void)SyncOverlappedIoctl(bus_handle_, kIoctlVigemUnplugTarget, &unplug, sizeof(unplug),
                                      nullptr, 0, ev.h);
        }
    }

    has_last_report_ = false;
    last_report_ = {};
    rumble_large_.store(0, std::memory_order_relaxed);
    rumble_small_.store(0, std::memory_order_relaxed);

    if (bus_handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(bus_handle_);
        bus_handle_ = INVALID_HANDLE_VALUE;
    }
    if (submit_event_) {
        CloseHandle(submit_event_);
        submit_event_ = nullptr;
    }
    if (notify_stop_event_) {
        CloseHandle(notify_stop_event_);
        notify_stop_event_ = nullptr;
    }
    shutting_down_ = false;
}

void VigemBusX360::SetEnabled(bool enabled, std::uint64_t now_ms) {
    if (!enabled) {
        if (plugged_in_ || bus_handle_ != INVALID_HANDLE_VALUE) {
            Shutdown();
            status_ = "虚拟手柄已关闭";
        }
        return;
    }
    if (plugged_in_)
        return;

    // Backoff on missing driver: 2s -> 5s -> 10s (zero handle leak)
    const std::uint64_t backoff_ms = (failed_attempts_ < 2u) ? 2000u : ((failed_attempts_ < 5u) ? 5000u : 10000u);
    if (last_connect_attempt_ms_ != 0 && now_ms < last_connect_attempt_ms_ + backoff_ms)
        return;

    last_connect_attempt_ms_ = now_ms;
    if (TryConnectAndPlugIn()) {
        failed_attempts_ = 0;
    } else {
        ++failed_attempts_;
    }
}

bool VigemBusX360::TryConnectAndPlugIn() {
    Shutdown();

    HDEVINFO dev_info = SetupDiGetClassDevsW(&kGuidVigemBusInterface, nullptr, nullptr,
                                             DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (dev_info == INVALID_HANDLE_VALUE) {
        status_ = "未检测到 ViGEmBus 驱动";
        return false;
    }

    HANDLE opened = INVALID_HANDLE_VALUE;
    std::string last_err = "未检测到 ViGEmBus 设备 (请先安装 ViGEmBus 驱动)";

    SP_DEVICE_INTERFACE_DATA if_data{};
    if_data.cbSize = sizeof(if_data);
    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(dev_info, nullptr, &kGuidVigemBusInterface, idx, &if_data); ++idx) {
        DWORD req_size = 0;
        (void)SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, nullptr, 0, &req_size, nullptr);
        if (req_size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W))
            continue;

        std::vector<std::uint8_t> detail_buf(req_size, 0);
        auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(detail_buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, detail, req_size, nullptr, nullptr))
            continue;

        HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH |
                                   FILE_FLAG_OVERLAPPED,
                               nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            last_err = "无法打开 ViGEmBus 设备 win32=" + std::to_string(GetLastError());
            continue;
        }

        ScopedEvent ev;
        VigemCheckVersionReq ver{};
        DWORD io_err = 0;
        if (ev.h && SyncOverlappedIoctl(h, kIoctlVigemCheckVersion, &ver, sizeof(ver), nullptr, 0, ev.h, &io_err)) {
            opened = h;
            break;
        }
        CloseHandle(h);
        last_err = "ViGEmBus 协议版本不兼容 win32=" + std::to_string(io_err);
    }
    SetupDiDestroyDeviceInfoList(dev_info);

    if (opened == INVALID_HANDLE_VALUE) {
        status_ = last_err;
        return false;
    }

    bus_handle_ = opened;
    submit_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    notify_stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!submit_event_ || !notify_stop_event_) {
        Shutdown();
        status_ = "CreateEventW 失败";
        return false;
    }

    // Find a free serial slot and plug in a virtual wired Xbox 360 controller
    ScopedEvent plugin_ev;
    ScopedEvent wait_ev;
    if (!plugin_ev.h || !wait_ev.h) {
        Shutdown();
        status_ = "CreateEventW 失败";
        return false;
    }

    bool attached = false;
    for (ULONG serial = 1; serial <= kVigemMaxTargets; ++serial) {
        VigemPluginTargetReq plug{};
        plug.serial_no = serial;
        plug.target_type = 0; // Xbox360Wired
        plug.vendor_id = 0x045Eu;
        plug.product_id = 0x028Eu;

        if (!SyncOverlappedIoctl(bus_handle_, kIoctlVigemPluginTarget, &plug, sizeof(plug), nullptr, 0, plugin_ev.h))
            continue;

        VigemWaitDeviceReadyReq wait_req{};
        wait_req.serial_no = serial;
        DWORD wait_err = 0;
        if (SyncOverlappedIoctl(bus_handle_, kIoctlVigemWaitDeviceReady, &wait_req, sizeof(wait_req),
                                nullptr, 0, wait_ev.h, &wait_err) ||
            wait_err == ERROR_INVALID_PARAMETER) {
            serial_no_ = serial;
            attached = true;
            break;
        }

        // Wait failed for a real reason: cleanly unplug this serial slot before trying next / aborting
        VigemUnplugTargetReq unplug{};
        unplug.serial_no = serial;
        (void)SyncOverlappedIoctl(bus_handle_, kIoctlVigemUnplugTarget, &unplug, sizeof(unplug),
                                  nullptr, 0, plugin_ev.h);
        break;
    }

    if (!attached) {
        Shutdown();
        status_ = "虚拟 Xbox 360 手柄插入失败";
        return false;
    }

    plugged_in_ = true;
    has_last_report_ = false;
    (void)SubmitNeutral();

    // Launch joinable rumble notification loop (cleanly cancelled & drained on Shutdown)
    stop_notify_.store(false, std::memory_order_release);
    notify_thread_ = std::thread([this]() { NotifyThreadMain(); });

    status_ = "已接入虚拟 Xbox 360 手柄 (ViGEmBus Direct)";
    return true;
}

void VigemBusX360::NotifyThreadMain() noexcept {
    ScopedEvent ev;
    if (!ev.h || !notify_stop_event_)
        return;

    while (!stop_notify_.load(std::memory_order_acquire)) {
        HANDLE h = bus_handle_;
        const std::uint32_t sn = serial_no_;
        if (h == INVALID_HANDLE_VALUE || sn == 0)
            break;

        XusbRequestNotificationReq req{};
        req.serial_no = sn;
        ResetEvent(ev.h);
        OVERLAPPED ol{};
        ol.hEvent = ev.h;
        DWORD transferred = 0;

        BOOL ok = DeviceIoControl(h, kIoctlXusbRequestNotification, &req, sizeof(req),
                                  &req, sizeof(req), &transferred, &ol);
        if (!ok) {
            const DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING)
                break;
            // Wait on BOTH stop event and overlapped completion so StopNotifyThread can never deadlock!
            HANDLE waits[2] = {notify_stop_event_, ev.h};
            const DWORD wr = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (wr == WAIT_OBJECT_0) {
                // Cancel this exact IRP from inside the thread and drain it before stack OVERLAPPED dies!
                (void)CancelIoEx(h, &ol);
                (void)GetOverlappedResult(h, &ol, &transferred, TRUE);
                break;
            }
            if (wr != WAIT_OBJECT_0 + 1u || GetOverlappedResult(h, &ol, &transferred, FALSE) == FALSE)
                break;
        }

        if (stop_notify_.load(std::memory_order_acquire))
            break;

        rumble_large_.store(req.large_motor, std::memory_order_relaxed);
        rumble_small_.store(req.small_motor, std::memory_order_relaxed);
    }
}

bool VigemBusX360::SubmitReportRaw(const Xbox360Report& report, DWORD* last_err_out) noexcept {
    if (!plugged_in_ || bus_handle_ == INVALID_HANDLE_VALUE || !submit_event_ || serial_no_ == 0)
        return false;
    XusbSubmitReportReq req{};
    req.serial_no = serial_no_;
    req.report.buttons = report.buttons;
    req.report.left_trigger = report.left_trigger;
    req.report.right_trigger = report.right_trigger;
    req.report.thumb_lx = report.thumb_lx;
    req.report.thumb_ly = report.thumb_ly;
    req.report.thumb_rx = report.thumb_rx;
    req.report.thumb_ry = report.thumb_ry;
    return SyncOverlappedIoctl(bus_handle_, kIoctlXusbSubmitReport, &req, sizeof(req),
                               nullptr, 0, submit_event_, last_err_out);
}

bool VigemBusX360::SubmitReport(const Xbox360Report& report) noexcept {
    if (!plugged_in_ || bus_handle_ == INVALID_HANDLE_VALUE || !submit_event_ || serial_no_ == 0)
        return false;
    if (has_last_report_ && report == last_report_)
        return true;

    DWORD err = 0;
    if (!SubmitReportRaw(report, &err)) {
        if (err == ERROR_DEVICE_NOT_CONNECTED || err == ERROR_INVALID_HANDLE) {
            Shutdown();
            status_ = "ViGEmBus 连接中断，等待重连";
        }
        return false;
    }

    last_report_ = report;
    has_last_report_ = true;
    return true;
}

bool VigemBusX360::SubmitNeutral() noexcept {
    return SubmitReport(Xbox360Report{});
}

void VigemBusX360::ReadRumble(float& large_motor_out, float& small_motor_out) const noexcept {
    large_motor_out = static_cast<float>(rumble_large_.load(std::memory_order_relaxed)) / 255.0f;
    small_motor_out = static_cast<float>(rumble_small_.load(std::memory_order_relaxed)) / 255.0f;
}

} // namespace hksr::vr::bridge
