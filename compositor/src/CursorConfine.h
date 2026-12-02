#pragma once

#include "Common.h"

namespace ds {

class TouchForwarder;

// Routes mouse input on the compositor and keeps relative mouse movement on
// the visible desktops. All state belongs to the window thread.
class CursorConfiner {
public:
    ~CursorConfiner();
    bool Install(const std::wstring& physicalDevice, TouchForwarder& input, bool confine);
    void Release();

private:
    static LRESULT CALLBACK MouseHook(int code, WPARAM message, LPARAM data);
    bool OnMouse(UINT message, const MSLLHOOKSTRUCT& mouse);

    HHOOK m_hook = nullptr;
    TouchForwarder* m_input = nullptr;
    RECT m_panel = {};
    std::vector<RECT> m_allowed;
    bool m_confine = false;
};

} // namespace ds
