#pragma once

#include "Common.h"
#include "Geometry.h"

namespace ds {

constexpr ULONG_PTR kForwardedMouseTag = 0x44535054;

inline bool IsPointerCompatibilityMouse(ULONG_PTR extraInfo) {
    return (extraInfo & 0xffffff00u) == 0xff515700u;
}

// Owned by the compositor window thread. One native touch contact at a time
// supports taps, drags and holds on the captured desktop.
class TouchForwarder {
public:
    void Configure(const AppConfig& config, const RECT& physical);
    bool OnPointer(UINT message, UINT32 id);
    bool OnMouse(UINT message, const MSLLHOOKSTRUCT& mouse);
    bool MapPoint(POINT input, POINT& target) const;
    void CancelAll();
    void Cancel();

private:
    bool SendMouse(DWORD flags, const POINT* target = nullptr, DWORD data = 0) const;

    std::vector<TouchRegion> m_regions;
    RECT m_physical = {};
    UINT32 m_contact = 0;
    DWORD m_buttonUp = MOUSEEVENTF_LEFTUP;
    POINT m_lastPoint = {};
    bool m_loggedFirstTouch = false;
    bool m_loggedFirstMouse = false;
    DWORD m_mouseReleaseFlags = 0;
    DWORD m_mouseXButtons = 0;
};

} // namespace ds
