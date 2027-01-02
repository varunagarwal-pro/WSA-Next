// WSA-Next © 2027 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include <ShObjIdl.h>
#include <ShlObj.h>
#include <UIAutomation.h>
#include <inputpaneinterop.h>
#include <roapi.h>
#include <windows.ui.viewmanagement.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>
#include "host/TouchKeyboard.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "host/LastWindow.h"
#include "support/Browser.h"
#include "support/Handle.h"
#include <cstdint>
#include <iterator>
#include <string>
#include <thread>
#include <utility>

#pragma comment(lib, "runtimeobject.lib")

namespace WN::Host {
namespace {
using Microsoft::WRL::ComPtr;

// Must match device/wsa/wsa_x86_64/touch/protocol.h.
constexpr std::uint32_t kKeyboardPort = 0x57534B42;  // "WSKB"
constexpr char kShow = 1;

constexpr UINT WM_ANDROID = WM_APP + 1;  // wParam: the byte from Android

// What the keyboard's button on the taskbar does. Windows has no documented call that always
// shows the keyboard: IInputPane2::TryShow answers "shown" and shows nothing. The class is there
// while the keyboard's program runs.
struct __declspec(uuid("37c994e7-432b-4834-a2f7-dce1f13b834b")) ITipInvocation : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE Toggle(HWND window) = 0;
};
constexpr CLSID kTipInvocation{0x4ce576fa, 0x83dc, 0x4f88, {0x95, 0x1c, 0x9d, 0x07, 0x82, 0xb4, 0xe3, 0x76}};

// Windows says that the keyboard is there only once it has slid in, half a second after the call.
constexpr ULONGLONG kSlideInMs = 1000;
// How long a program in front may take to say what has its focus.
constexpr DWORD kAnswerMs = 500;
// A touch is the last input when nothing else came later than this after it.
constexpr int kSameInputMs = 100;

// "Show the touch keyboard: Always" in Windows' settings. 0 is never and 1, the default, only
// without a keyboard attached.
bool AlwaysWanted() {
    DWORD value = 0, size = sizeof value;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\TabletTip\\1.7", L"TouchKeyboardTapInvoke", RRF_RT_REG_DWORD, nullptr,
                        &value, &size) == ERROR_SUCCESS &&
           value == 2;
}

// Whether the keyboard is on the screen, docked or floating.
bool OnScreen() {
    ComPtr<IFrameworkInputPane> pane;
    RECT place{};
    return SUCCEEDED(CoCreateInstance(CLSID_FrameworkInputPane, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(pane.GetAddressOf()))) &&
           SUCCEEDED(pane->Location(&place)) && !IsRectEmpty(&place);
}

// Whether the program in front, not WSA, has its focus in something one writes into. Notepad has a
// caret that Windows knows; browsers, Terminal and Store apps draw their own, so UI Automation says
// it: a text field, or a text that is not read-only. When it does not answer, it may be one.
bool OtherTextField() {
    const HWND front = GetForegroundWindow();
    if (!front || OfWsaClient(front)) return false;
    GUITHREADINFO gui{sizeof gui};
    if (GetGUIThreadInfo(0, &gui) && gui.hwndCaret) return true;
    ComPtr<IUIAutomation2> automation;
    ComPtr<IUIAutomationElement> focused;
    CONTROLTYPEID type = 0;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation8, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(automation.GetAddressOf())))) return true;
    automation->put_ConnectionTimeout(kAnswerMs);
    automation->put_TransactionTimeout(kAnswerMs);
    if (FAILED(automation->GetFocusedElement(focused.GetAddressOf())) || !focused || FAILED(focused->get_CurrentControlType(&type))) return true;
    if (type == UIA_EditControlTypeId) return true;
    const auto is = [&](PROPERTYID property) {
        VARIANT value;
        VariantInit(&value);
        const bool yes = SUCCEEDED(focused->GetCurrentPropertyValue(property, &value)) && value.vt == VT_BOOL && value.boolVal != VARIANT_FALSE;
        VariantClear(&value);
        return yes;
    };
    return is(UIA_IsTextPatternAvailablePropertyId) && !(is(UIA_IsValuePatternAvailablePropertyId) && is(UIA_ValueIsReadOnlyPropertyId));
}

// Starts the keyboard's program, which shows the keyboard. Explorer starts it: it is the user's
// program and must not get this host's administrator rights.
bool StartKeyboard() {
    PWSTR common = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFilesCommon, KF_FLAG_DEFAULT, nullptr, &common))) return false;
    const std::wstring program = std::wstring(common) + L"\\microsoft shared\\ink\\TabTip.exe";
    CoTaskMemFree(common);
    return OpenThroughExplorer(program.c_str());
}

class TouchKeyboard {
public:
    // An app asks for a keyboard; again at each click into its text field.
    void Show() {
        const HWND window = GetForegroundWindow();
        if (!AndroidWindow(window) || !AlwaysWanted() || TouchWasLast()) return;
        const ULONGLONG now = GetTickCount64();
        if ((m_shown && now - m_shownAt < kSlideInMs) || OnScreen()) return;
        ComPtr<ITipInvocation> tip;
        HRESULT hr = CoCreateInstance(kTipInvocation, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(tip.GetAddressOf()));
        if (SUCCEEDED(hr)) hr = tip->Toggle(GetDesktopWindow());
        else if (hr == REGDB_E_CLASSNOTREG && StartKeyboard()) hr = S_OK;  // not running yet
        if (FAILED(hr)) {
            Bt::Log("touch keyboard: Windows does not show it (0x{:08X})", static_cast<unsigned>(hr));
            return;
        }
        m_shown = window;
        m_shownAt = now;
    }

    // No app wants a keyboard any more: takes away the one shown above. One that Windows brought up
    // is its own business. In a text field of another program the user went to it stays, and is
    // still the one shown above when they come back.
    void Hide() {
        if (!m_shown || OtherTextField()) return;
        const HWND window = std::exchange(m_shown, nullptr);
        ComPtr<IInputPaneInterop> interop;
        ComPtr<ABI::Windows::UI::ViewManagement::IInputPane2> pane;
        boolean hidden = FALSE;
        HRESULT hr = RoGetActivationFactory(
            Microsoft::WRL::Wrappers::HStringReference(RuntimeClass_Windows_UI_ViewManagement_InputPane).Get(), IID_PPV_ARGS(interop.GetAddressOf()));
        if (SUCCEEDED(hr)) hr = interop->GetForWindow(IsWindow(window) ? window : GetForegroundWindow(), IID_PPV_ARGS(pane.GetAddressOf()));
        if (SUCCEEDED(hr)) hr = pane->TryHide(&hidden);
        if (FAILED(hr)) Bt::Log("touch keyboard: Windows does not hide it (0x{:08X})", static_cast<unsigned>(hr));
    }

    // A finger or a pen, anywhere.
    void Touched() { m_touchedAt = static_cast<DWORD>(GetMessageTime()); }

private:
    // Windows shows its keyboard for a finger itself, and a second call would take it away again.
    bool TouchWasLast() const {
        LASTINPUTINFO last{sizeof last};
        return m_touchedAt && GetLastInputInfo(&last) && static_cast<int>(last.dwTime - m_touchedAt) < kSameInputMs;
    }

    HWND m_shown = nullptr;  // the Android window the keyboard was shown for
    ULONGLONG m_shownAt = 0;
    DWORD m_touchedAt = 0;
};

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* keyboard = reinterpret_cast<TouchKeyboard*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (keyboard && message == WM_ANDROID) {
        if (wParam == kShow) keyboard->Show();
        else keyboard->Hide();
        return 0;
    }
    if (keyboard && message == WM_INPUT) keyboard->Touched();
    return DefWindowProcW(window, message, wParam, lParam);
}

// The keyboard's calls want a single-threaded apartment, and touches come as messages: a thread
// with a window of its own, to which the connection hands what Android says.
void KeyboardThread(std::stop_token stop, HANDLE ready, HWND& target) {
    const HRESULT runtime = RoInitialize(RO_INIT_SINGLETHREADED);  // COM and the Windows Runtime
    WNDCLASSW cls{};
    cls.lpfnWndProc = WindowProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"WSANext.TouchKeyboard";
    RegisterClassW(&cls);
    TouchKeyboard keyboard;
    const HWND window = CreateWindowExW(0, cls.lpszClassName, nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, cls.hInstance, nullptr);
    if (window) {
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&keyboard));
        // Touch screens and pens (HID usage page "digitizers"), whichever window has them.
        const RAWINPUTDEVICE devices[] = {{0x0D, 0x04, RIDEV_INPUTSINK, window}, {0x0D, 0x02, RIDEV_INPUTSINK, window}};
        RegisterRawInputDevices(devices, static_cast<UINT>(std::size(devices)), sizeof devices[0]);
    }
    target = window;
    SetEvent(ready);
    if (window) {
        const DWORD thread = GetCurrentThreadId();
        const std::stop_callback quit(stop, [thread] { PostThreadMessageW(thread, WM_QUIT, 0, 0); });
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
        const RAWINPUTDEVICE none[] = {{0x0D, 0x04, RIDEV_REMOVE, nullptr}, {0x0D, 0x02, RIDEV_REMOVE, nullptr}};
        RegisterRawInputDevices(none, static_cast<UINT>(std::size(none)), sizeof none[0]);
        DestroyWindow(window);
    }
    UnregisterClassW(cls.lpszClassName, cls.hInstance);
    if (SUCCEEDED(runtime)) RoUninitialize();
}

}  // namespace

void RunTouchKeyboard(std::stop_token stop) {
    const KernelHandle ready(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    HWND window = nullptr;
    std::jthread keyboard([&](std::stop_token end) { KeyboardThread(end, ready.get(), window); });
    WaitForSingleObject(ready.get(), INFINITE);
    if (!window) {
        Bt::Log("touch keyboard: no window for it");
        return;
    }
    Guest::Serve(
        kKeyboardPort, "Android touch keyboard",
        [window](std::uintptr_t socket, std::stop_token) {
            char byte = 0;
            while (::recv(static_cast<SOCKET>(socket), &byte, 1, 0) == 1) PostMessageW(window, WM_ANDROID, static_cast<WPARAM>(byte), 0);
            PostMessageW(window, WM_ANDROID, 0, 0);  // Android went away, with its text field
        },
        stop);
}

}  // namespace WN::Host
