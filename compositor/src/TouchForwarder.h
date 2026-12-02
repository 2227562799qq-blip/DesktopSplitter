#pragma once

#include "Common.h"
#include "Geometry.h"

namespace ds {

// Owned by the compositor window thread. One native touch contact at a time
// supports taps, drags and holds on the captured desktop.
class TouchForwarder {
public:
    bool Configure(const AppConfig& config, const RECT& physical);
    bool OnPointer(UINT message, UINT32 id);
    void Cancel();

private:
    bool MapPoint(POINT input, POINT& target) const;
    bool SendMouse(DWORD flags, const POINT* target = nullptr) const;

    std::vector<TouchRegion> m_regions;
    RECT m_physical = {};
    UINT32 m_contact = 0;
    DWORD m_buttonUp = MOUSEEVENTF_LEFTUP;
    POINT m_lastPoint = {};
    bool m_loggedFirstTouch = false;
};

} // namespace ds
