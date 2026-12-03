#include "CursorConfine.h"
#include "MonitorUtil.h"
#include "TouchForwarder.h"
#include "Log.h"

#include <algorithm>

namespace ds {
namespace {
CursorConfiner* g_instance = nullptr;
}

CursorConfiner::~CursorConfiner() {
    Release();
}

bool CursorConfiner::Install(const std::wstring& physicalDevice, TouchForwarder& input, bool confine) {
    Release();
    std::vector<MonitorEntry> monitors;
    EnumerateMonitors(monitors);
    for (const MonitorEntry& monitor : monitors) {
        if (RectIsEmpty(monitor.rect)) continue;
        if (::_wcsicmp(monitor.device.c_str(), physicalDevice.c_str()) == 0)
            m_panel = monitor.rect;
        else
            m_allowed.push_back(monitor.rect);
    }
    if (RectIsEmpty(m_panel) || m_allowed.empty()) return false;
    m_input = &input;
    m_confine = confine;

    POINT cursor = {}, target = {};
    if (m_confine && ::GetCursorPos(&cursor) && RectContains(m_panel, cursor)) {
        if (!input.MapPoint(cursor, target)) {
            const RECT& first = m_allowed.front();
            target = {std::clamp(cursor.x, first.left, first.right - 1),
                      std::clamp(cursor.y, first.top, first.bottom - 1)};
        }
        ::SetCursorPos(target.x, target.y);
    }

    g_instance = this;
    m_hook = ::SetWindowsHookExW(WH_MOUSE_LL, MouseHook, ::GetModuleHandleW(nullptr), 0);
    if (!m_hook) {
        DS_WARN(L"mouse routing: WH_MOUSE_LL unavailable (%lu)", ::GetLastError());
        g_instance = nullptr;
    }
    return m_hook != nullptr;
}

void CursorConfiner::Release() {
    if (g_instance == this) g_instance = nullptr;
    if (m_hook) ::UnhookWindowsHookEx(m_hook);
    m_hook = nullptr;
    m_input = nullptr;
    m_panel = {};
    m_allowed.clear();
}

LRESULT CALLBACK CursorConfiner::MouseHook(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION && g_instance && data &&
        g_instance->OnMouse(static_cast<UINT>(message), *reinterpret_cast<const MSLLHOOKSTRUCT*>(data)))
        return 1;
    return ::CallNextHookEx(nullptr, code, message, data);
}

bool CursorConfiner::OnMouse(UINT message, const MSLLHOOKSTRUCT& mouse) {
    // Our replacement input must pass through. WM_POINTER handles the real
    // contact separately from any compatibility mouse messages Windows emits.
    if (mouse.dwExtraInfo == kForwardedMouseTag || IsPointerCompatibilityMouse(mouse.dwExtraInfo))
        return false;
    if (m_input->OnMouse(message, mouse)) return true;
    if (!m_confine || message != WM_MOUSEMOVE || (mouse.flags & LLMHF_INJECTED) ||
        !RectContains(m_panel, mouse.pt)) return false;

    POINT previous = {};
    if (!::GetCursorPos(&previous)) return false;
    POINT corrected = SlideAlongEdge(m_panel, previous, mouse.pt);
    if (!PointOnAnyRect(m_allowed, corrected)) {
        if (RectContains(m_panel, previous)) {
            if (!m_input->MapPoint(mouse.pt, corrected)) return false;
        } else {
            corrected = previous;
        }
    }
    // This warp targets an allowed monitor and therefore passes through even
    // when Windows reports it as an injected move.
    return ::SetCursorPos(corrected.x, corrected.y) != FALSE;
}

} // namespace ds
