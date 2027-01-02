// WSA-Next © 2027 Marek Wesołowski - wesmar
// A full screen button on the title bar of the Android app in front (D#151), beside WsaClient's own
// three. F11 makes the window full screen, and few people know it. WsaClient draws that bar itself,
// so the button is a small window of ours over it, which sends F11 when it is clicked. In full screen
// WsaClient has its own button to leave it, on a bar that comes when the mouse is at the top edge.
//
// Where WsaClient's buttons begin is asked of its window (WM_NCHITTEST), once per window, DPI and
// maximized state and without waiting for it, as in GameWindow.cpp. All calls on the watch's thread.
#pragma once
#include "keymap/GameWindow.h"
#include <memory>
#include <optional>

namespace WN::Keymap {

// dwExtraInfo of the F11 the button sends: for WsaClient, not for key maps or shortcuts.
inline constexpr ULONG_PTR kFullScreenInput = 0x57534653;  // 'WSFS'

class FullScreenButton {
public:
    FullScreenButton();
    ~FullScreenButton();
    FullScreenButton(const FullScreenButton&) = delete;
    FullScreenButton& operator=(const FullScreenButton&) = delete;

    // The Android app in front, where its window is now; nullopt hides the button.
    void Follow(const std::optional<GameWindow>& game);
    void RefreshLabels();  // the language changed

    struct Impl;

private:
    std::unique_ptr<Impl> m;
};

}  // namespace WN::Keymap
