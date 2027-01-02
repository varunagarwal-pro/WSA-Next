// WSA-Next © 2027 Marek Wesołowski - wesmar
// The Windows touch keyboard for Android's text fields (#326).
//
// WSA's input method passes on what is typed on Windows and has no keys of its own, so the keyboard
// on the screen is the Windows one. WsaClient tells Windows that text can be typed in its window,
// but it never asks for that keyboard. Windows brings it up for a finger by itself; after a mouse
// click into an Android text field it stayed away, also for a user who wants it there always.
//
// So Android says when an app asks for a keyboard and when it no longer wants one: wsa-touch, vsock
// port "WSKB" (device/wsa/wsa_x86_64/touch/protocol.h, frameworks/base 0026). This host shows and
// hides the Windows keyboard then, as the Windows setting says: Settings > Time & language > Typing >
// Touch keyboard > Show the touch keyboard, "Always". With the other choices, and after a touch, it
// leaves the keyboard to Windows. Images without that port never answer; the host keeps trying as
// for its other bridges.
#pragma once
#include <stop_token>

namespace WN::Host {

void RunTouchKeyboard(std::stop_token stop);

}  // namespace WN::Host
