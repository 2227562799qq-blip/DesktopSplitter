#include "TouchForwarder.h"
#include "Log.h"
#include "MonitorUtil.h"

#include <algorithm>

namespace ds {

bool TouchForwarder::Configure(const AppConfig& config, const RECT& physical) {
    Cancel();
    m_regions.clear();
    m_physical = physical;
    if (RectIsEmpty(physical)) return false;

    std::vector<MonitorEntry> monitors;
    EnumerateMonitors(monitors);
    for (const SegmentConfig& segment : config.segments) {
        const auto monitor = std::find_if(monitors.begin(), monitors.end(), [&](const MonitorEntry& entry) {
            return ::_wcsicmp(entry.device.c_str(), segment.virtualDevice.c_str()) == 0;
        });
        if (monitor == monitors.end() || RectIsEmpty(monitor->rect) ||
            IntersectArea(physical, monitor->rect) != 0) continue;

        const PhysRect& rect = segment.physRect;
        const RECT source = {
            physical.left + rect.x, physical.top + rect.y,
            physical.left + rect.x + rect.w, physical.top + rect.y + rect.h,
        };
        m_regions.push_back({source, monitor->rect});
    }
    DS_LOG(L"touch forwarding: %zu mapped segment(s)", m_regions.size());

    // An external USB digitizer can follow the Windows primary monitor if
    // Windows cannot associate it with its HDMI display.
    UINT32 count = 0;
    if (!::GetPointerDevices(&count, nullptr) || count == 0) return false;
    std::vector<POINTER_DEVICE_INFO> devices(count);
    if (!::GetPointerDevices(&count, devices.data())) return false;
    const HMONITOR covered = ::MonitorFromRect(&physical, MONITOR_DEFAULTTONULL);
    bool touchOnCoveredDisplay = false;
    for (UINT32 i = 0; i < count; ++i) {
        const auto& device = devices[i];
        if (device.pointerDeviceType != POINTER_DEVICE_TYPE_TOUCH) continue;
        const bool matches = covered && device.monitor == covered;
        touchOnCoveredDisplay |= matches;
        DS_LOG(L"touch device '%s': Windows monitor association %s",
               device.productString, matches ? L"matches covered display" : L"does not match covered display");
    }
    return touchOnCoveredDisplay && !m_regions.empty();
}

bool TouchForwarder::OnPointer(UINT message, UINT32 id) {
    if (message == WM_POINTERCAPTURECHANGED) {
        if (m_contact != 0 && id == m_contact) Cancel();
        // DefWindowProc still handles capture bookkeeping.
        return false;
    }

    POINTER_INFO source = {};
    if (!::GetPointerInfo(id, &source) || source.pointerType != PT_TOUCH) {
        if (m_contact != 0 && id == m_contact) {
            Cancel();
            return true;
        }
        return false;
    }

    if (message == WM_POINTERDOWN) {
        if (m_contact != 0) return true;
        if (source.pointerFlags & POINTER_FLAG_CANCELED) return true;
        POINT target = {};
        if (!MapPoint(source.ptPixelLocationRaw, target)) return false;

        // The original touch owns the primary pointer. Use a normal mouse
        // drag so desktop apps that only handle mouse buttons still respond.
        const bool swapped = ::GetSystemMetrics(SM_SWAPBUTTON) != 0;
        const int button = swapped ? VK_RBUTTON : VK_LBUTTON;
        if ((::GetAsyncKeyState(button) & 0x8000) != 0) return true;
        const DWORD buttonDown = swapped ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN;
        if (!SendMouse(buttonDown, &target)) return true;

        m_buttonUp = swapped ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
        m_contact = id;
        m_lastPoint = target;
        if (!m_loggedFirstTouch) {
            DS_LOG(L"touch forwarding: local touch (%ld,%ld) -> desktop (%ld,%ld)",
                   source.ptPixelLocationRaw.x, source.ptPixelLocationRaw.y, target.x, target.y);
            m_loggedFirstTouch = true;
        }
        return true;
    }

    if (id != m_contact || m_contact == 0) return false;
    if ((source.pointerFlags & POINTER_FLAG_CANCELED) != 0) {
        Cancel();
        return true;
    }

    POINT target = {};
    const bool mapped = MapPoint(source.ptPixelLocationRaw, target);
    if (message == WM_POINTERUP) {
        if (SendMouse(m_buttonUp, mapped ? &target : &m_lastPoint)) m_contact = 0;
        else Cancel();
    } else if (mapped && (target.x != m_lastPoint.x || target.y != m_lastPoint.y)) {
        if (!SendMouse(0, &target)) {
            Cancel();
            return true;
        }
        m_lastPoint = target;
    }
    return true;
}

bool TouchForwarder::MapPoint(POINT input, POINT& target) const {
    return RectContains(m_physical, input) && MapSplitTouch(m_regions, input, target);
}

void TouchForwarder::Cancel() {
    if (!m_contact) return;
    m_contact = 0;
    SendMouse(m_buttonUp);
}

bool TouchForwarder::SendMouse(DWORD flags, const POINT* target) const {
    INPUT input = {};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flags;
    if (target) {
        const LONG originX = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
        const LONG originY = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
        const LONG width = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const LONG height = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);
        const RECT desktop = {originX, originY, originX + width, originY + height};
        if (!RectContains(desktop, *target)) return false;
        input.mi.dx = NormalizeMouseAxis(target->x, originX, width);
        input.mi.dy = NormalizeMouseAxis(target->y, originY, height);
        input.mi.dwFlags |= MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    }
    if (::SendInput(1, &input, static_cast<int>(sizeof(input))) == 1) return true;
    DS_WARN(L"touch forwarding: SendInput failed (%lu)", ::GetLastError());
    return false;
}

} // namespace ds
