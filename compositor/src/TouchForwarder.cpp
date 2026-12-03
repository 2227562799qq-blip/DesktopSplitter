#include "TouchForwarder.h"
#include "Log.h"
#include "MonitorUtil.h"

#include <algorithm>

namespace ds {

void TouchForwarder::Configure(const AppConfig& config, const RECT& physical) {
    CancelAll();
    m_regions.clear();
    m_physical = physical;
    if (RectIsEmpty(physical)) return;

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
    DS_LOG(L"input forwarding: %zu mapped segment(s)", m_regions.size());

    // An external USB digitizer can follow the Windows primary monitor if
    // Windows cannot associate it with its HDMI display.
    UINT32 count = 0;
    if (!::GetPointerDevices(&count, nullptr) || count == 0) return;
    std::vector<POINTER_DEVICE_INFO> devices(count);
    if (!::GetPointerDevices(&count, devices.data())) return;
    const HMONITOR covered = ::MonitorFromRect(&physical, MONITOR_DEFAULTTONULL);
    for (UINT32 i = 0; i < count; ++i) {
        const auto& device = devices[i];
        if (device.pointerDeviceType != POINTER_DEVICE_TYPE_TOUCH) continue;
        const bool matches = covered && device.monitor == covered;
        DS_LOG(L"touch device '%s': Windows monitor association %s",
               device.productString, matches ? L"matches covered display" : L"does not match covered display");
    }
}

bool TouchForwarder::OnMouse(UINT message, const MSLLHOOKSTRUCT& mouse) {
    // A relative mouse already on the virtual desktop should slide along the
    // edge instead of jumping to a different point when it crosses onto the panel.
    if (message == WM_MOUSEMOVE && !(mouse.flags & LLMHF_INJECTED)) return false;

    DWORD flags = 0, release = 0, data = 0;
    bool down = false;
    switch (message) {
    case WM_MOUSEMOVE: break;
    case WM_LBUTTONDOWN: down = true; flags = MOUSEEVENTF_LEFTDOWN; release = MOUSEEVENTF_LEFTUP; break;
    case WM_LBUTTONUP: flags = release = MOUSEEVENTF_LEFTUP; break;
    case WM_RBUTTONDOWN: down = true; flags = MOUSEEVENTF_RIGHTDOWN; release = MOUSEEVENTF_RIGHTUP; break;
    case WM_RBUTTONUP: flags = release = MOUSEEVENTF_RIGHTUP; break;
    case WM_MBUTTONDOWN: down = true; flags = MOUSEEVENTF_MIDDLEDOWN; release = MOUSEEVENTF_MIDDLEUP; break;
    case WM_MBUTTONUP: flags = release = MOUSEEVENTF_MIDDLEUP; break;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
        down = message == WM_XBUTTONDOWN;
        flags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
        data = HIWORD(mouse.mouseData);
        if (data != XBUTTON1 && data != XBUTTON2) return false;
        break;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        flags = message == WM_MOUSEWHEEL ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
        data = static_cast<DWORD>(static_cast<SHORT>(HIWORD(mouse.mouseData)));
        break;
    default: return false;
    }

    // Windows receives an up already on a virtual monitor directly. Clear our
    // bookkeeping for it the same way as for an up we forward ourselves.
    if (!down) {
        m_mouseReleaseFlags &= ~release;
        if (flags == MOUSEEVENTF_XUP) m_mouseXButtons &= ~data;
    }
    POINT target = {};
    if (!MapPoint(mouse.pt, target) || !SendMouse(flags, &target, data)) return false;
    if (down) {
        m_mouseReleaseFlags |= release;
        if (flags == MOUSEEVENTF_XDOWN) m_mouseXButtons |= data;
    }
    if (!m_loggedFirstMouse) {
        DS_LOG(L"mouse forwarding: panel (%ld,%ld) -> desktop (%ld,%ld)",
               mouse.pt.x, mouse.pt.y, target.x, target.y);
        m_loggedFirstMouse = true;
    }
    return true;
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
    if (!SendMouse(m_buttonUp)) m_mouseReleaseFlags |= m_buttonUp;
}

void TouchForwarder::CancelAll() {
    Cancel();
    // While Winlogon owns input, an up may fail. Configure retries these
    // releases when the normal desktop becomes available again.
    if (m_mouseReleaseFlags && SendMouse(m_mouseReleaseFlags)) m_mouseReleaseFlags = 0;
    if ((m_mouseXButtons & XBUTTON1) && SendMouse(MOUSEEVENTF_XUP, nullptr, XBUTTON1))
        m_mouseXButtons &= ~static_cast<DWORD>(XBUTTON1);
    if ((m_mouseXButtons & XBUTTON2) && SendMouse(MOUSEEVENTF_XUP, nullptr, XBUTTON2))
        m_mouseXButtons &= ~static_cast<DWORD>(XBUTTON2);
}

bool TouchForwarder::SendMouse(DWORD flags, const POINT* target, DWORD data) const {
    INPUT input = {};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flags;
    input.mi.dwExtraInfo = kForwardedMouseTag;
    input.mi.mouseData = data;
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
