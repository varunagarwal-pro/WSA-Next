// WSA-Next © 2027 Marek Wesołowski - wesmar
#include "keymap/FullScreenButton.h"
#include "bluetooth/Log.h"
#include "support/Text.h"
#include <Windows.h>
#include <CommCtrl.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <algorithm>
#include <cstdint>
#include <string>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "uxtheme.lib")

namespace WN::Keymap {
namespace {

constexpr wchar_t kClass[] = L"WSA-Next.FullScreen";
constexpr int kButtonDip = 46;    // a caption button of Windows 11, as WsaClient draws them
constexpr int kHeightDip = 30;
constexpr int kZoomedDip = 3;     // how much lower its glyphs are in a maximized window
constexpr int kGlyphDip = 10;
constexpr int kKeepFreeDip = 140;  // of the bar: the app's name, and a place to drag the window by
constexpr wchar_t kGlyph[] = L"\uE740";  // FullScreen

int Scaled(int dip, unsigned dpi) noexcept { return MulDiv(dip, static_cast<int>(dpi), 96); }

DWORD Setting(const wchar_t* key, const wchar_t* name, DWORD fallback) noexcept {
    DWORD value = fallback, size = sizeof value;
    return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS ? value : fallback;
}

// Whether the bar is dark: WsaClient gives it the colours of Windows' own, light or dark as apps are,
// or the accent colour when Windows shows that on title bars.
bool DarkBar() noexcept {
    constexpr wchar_t kDwm[] = L"Software\\Microsoft\\Windows\\DWM";
    if (Setting(kDwm, L"ColorPrevalence", 0)) {
        const DWORD accent = Setting(kDwm, L"AccentColor", 0xFFD47800);  // ABGR
        return 5 * GetGValue(accent) + 2 * GetRValue(accent) + GetBValue(accent) <= 8 * 128;  // Windows' rule for the text on it
    }
    return Setting(L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", 1) == 0;
}

bool CaptionButton(LRESULT hit) noexcept { return hit == HTMINBUTTON || hit == HTMAXBUTTON || hit == HTCLOSE; }

// A bar with its buttons: `buttons` is their width at its right end, 0 when it has none.
struct Bar {
    HWND window = nullptr;
    unsigned dpi = 0;
    bool zoomed = false;
    int rows = 0;
    int buttons = 0;

    [[nodiscard]] bool Same(const Bar& other) const noexcept {
        return window == other.window && dpi == other.dpi && zoomed == other.zoomed && rows == other.rows;
    }
};

// The question under way: WsaClient answers through this thread's messages.
struct Question {
    Bar of;
    int width = 0;  // of the client area the places are measured in
    ULONG_PTR id = 0;
    int low = 0, high = 0;  // from the client area's left edge: at low is no button, at high one is
    int at = 0;
    enum class Step { Last, First, Search } step = Step::Last;
    bool running = false;
};

LRESULT CALLBACK ButtonProc(HWND window, UINT message, WPARAM wp, LPARAM lp);
void CALLBACK OnHit(HWND, UINT, ULONG_PTR id, LRESULT hit);
thread_local FullScreenButton::Impl* t_button = nullptr;

}  // namespace

struct FullScreenButton::Impl {
    HWND hwnd = nullptr, tip = nullptr;
    HDC dc = nullptr;
    HFONT font = nullptr;
    unsigned fontDpi = 0;
    std::optional<GameWindow> game;
    Bar bar;  // the last one that answered
    Question question;
    ULONG_PTR lastId = 0;
    std::wstring label;
    bool hover = false, pressed = false;

    Impl() {
        static const bool registered = [] {
            WNDCLASSEXW wc{sizeof wc};
            wc.lpfnWndProc = ButtonProc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.lpszClassName = kClass;
            const INITCOMMONCONTROLSEX controls{sizeof controls, ICC_BAR_CLASSES};  // the tooltip
            InitCommonControlsEx(&controls);
            return RegisterClassExW(&wc) != 0;
        }();
        (void)registered;
        t_button = this;
        label = Text::Get(IDS_FULLSCREEN_TIP);
        dc = CreateCompatibleDC(nullptr);
    }

    ~Impl() {
        t_button = nullptr;
        if (tip) DestroyWindow(tip);
        if (hwnd) DestroyWindow(hwnd);
        if (dc) DeleteDC(dc);
        if (font) DeleteObject(font);
    }

    bool Window() {
        if (hwnd) return true;
        hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, kClass, label.c_str(), WS_POPUP, 0, 0, 0, 0,
                               nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!hwnd) return false;
        tip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TRANSPARENT, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, 0, 0, 0, 0,
                              hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        Tip(TTM_ADDTOOLW);
        return true;
    }

    void Tip(UINT message) {
        if (!tip) return;
        TTTOOLINFOW tool{sizeof tool};
        tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        tool.hwnd = hwnd;
        tool.uId = reinterpret_cast<UINT_PTR>(hwnd);
        tool.lpszText = label.data();
        SendMessageW(tip, message, 0, reinterpret_cast<LPARAM>(&tool));
    }

    void Hide() {
        hover = pressed = false;
        if (hwnd && IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_HIDE);
    }

    void Follow(const std::optional<GameWindow>& now) {
        game = now;
        // The whole monitor is full screen already, also while WsaClient shows its bar there.
        if (!game || EqualRect(&game->client, &game->monitor) || game->content.top <= game->client.top) return Hide();
        const Bar here{game->window, game->dpi, IsZoomed(game->window) != FALSE, game->content.top - game->client.top, 0};
        if (here.Same(bar)) return Place();
        Hide();
        const int wide = game->client.right - game->client.left;
        if (question.running && question.of.Same(here) && question.width == wide) return;
        question = {};
        question.of = here;
        question.width = wide;
        question.id = ++lastId;
        question.running = true;
        question.low = here.rows;  // past the app's icon
        question.high = wide - Scaled(kButtonDip, game->dpi) / 2;
        Ask(question.high);
    }

    void Ask(int at) {
        question.at = at;
        if (!game || game->window != question.of.window ||
            !SendMessageCallbackW(game->window, WM_NCHITTEST, 0, MAKELPARAM(game->client.left + at, game->client.top + question.of.rows / 2), OnHit,
                                  question.id))
            question.running = false;
    }

    void Answer(LRESULT hit) {
        const bool button = CaptionButton(hit);
        switch (question.step) {
        case Question::Step::Last:
            if (!button) return Found(0);
            question.step = Question::Step::First;
            return Ask(question.low);
        case Question::Step::First:
            if (button) return Found(0);
            question.step = Question::Step::Search;
            break;
        case Question::Step::Search:
            (button ? question.high : question.low) = question.at;
            break;
        }
        if (question.high - question.low > 1) return Ask(question.low + (question.high - question.low) / 2);
        Found(question.high);
    }

    void Found(int first) {
        question.running = false;
        if (!game) return;
        bar = question.of;
        bar.buttons = first > 0 ? question.width - first : 0;
        if (!bar.buttons) {
            bar = {};  // it was just being resized, perhaps: asked again with the next change
            return Hide();
        }
        Place();
    }

    void Place() {
        const GameWindow& g = *game;
        const int width = Scaled(kButtonDip, g.dpi);
        const int left = g.client.right - bar.buttons - width;
        if (!bar.buttons || left - g.client.left < Scaled(kKeepFreeDip, g.dpi) || !Window()) return Hide();
        // A window that is not maximized keeps its top row for the frame; a maximized one has rows above
        // the screen, and WsaClient draws the glyphs of its buttons a little lower there.
        const int height = Scaled(kHeightDip, g.dpi);
        const int top = bar.zoomed ? std::max(g.client.top, g.monitor.top) : g.client.top + 1;
        const int bottom = g.client.top + std::min(bar.rows, height);
        if (bottom <= top) return Hide();
        const int glyph = g.client.top + (bar.zoomed ? Scaled(kZoomedDip, g.dpi) : 0) - top;
        Paint({left, top}, {width, bottom - top}, {0, glyph, width, glyph + height});
        if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }

    void Repaint() {
        if (game && hwnd && IsWindowVisible(hwnd)) Place();
    }

    // The glyph in white on black gives its coverage; the rest is nearly clear, but there for the mouse.
    void Paint(POINT at, SIZE size, RECT glyph) {
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof info.bmiHeader;
        info.bmiHeader.biWidth = size.cx;
        info.bmiHeader.biHeight = -size.cy;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HBITMAP bitmap = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        if (!bitmap) return;
        if (!font || fontDpi != game->dpi) {
            if (font) DeleteObject(font);
            fontDpi = game->dpi;
            const auto make = [&](const wchar_t* face) {
                return CreateFontW(-Scaled(kGlyphDip, fontDpi), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
            };
            font = make(L"Segoe Fluent Icons");  // Windows 11
            const HGDIOBJ before = SelectObject(dc, font);
            wchar_t face[LF_FACESIZE]{};
            GetTextFaceW(dc, LF_FACESIZE, face);
            SelectObject(dc, before);
            if (_wcsicmp(face, L"Segoe Fluent Icons") != 0) {
                DeleteObject(font);
                font = make(L"Segoe MDL2 Assets");
            }
        }
        const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
        const HGDIOBJ oldFont = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        DrawTextW(dc, kGlyph, 1, &glyph, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        GdiFlush();
        const bool dark = DarkBar();
        const std::uint32_t ink = dark ? 255 : 0;
        const std::uint32_t back = pressed && hover ? 0x10 : hover ? 0x1A : 1;  // as Windows' own buttons answer the mouse
        auto* pixel = static_cast<std::uint32_t*>(bits);
        for (const auto* end = pixel + static_cast<std::size_t>(size.cx) * static_cast<std::size_t>(size.cy); pixel != end; ++pixel) {
            const std::uint32_t alpha = std::max(back, (*pixel >> 8) & 0xFF);
            const std::uint32_t c = ink * alpha / 255;
            *pixel = alpha << 24 | c << 16 | c << 8 | c;
        }
        POINT from{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(hwnd, nullptr, &at, &size, dc, &from, 0, &blend, ULW_ALPHA);
        SelectObject(dc, oldFont);
        SelectObject(dc, oldBitmap);
        DeleteObject(bitmap);
        if (tip) SetWindowTheme(tip, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
    }

    void Click() {
        if (!game || GetForegroundWindow() != game->window) return;
        INPUT keys[2]{};
        for (INPUT& key : keys) {
            key.type = INPUT_KEYBOARD;
            key.ki.wVk = VK_F11;
            key.ki.wScan = static_cast<WORD>(MapVirtualKeyW(VK_F11, MAPVK_VK_TO_VSC));
            key.ki.dwExtraInfo = kFullScreenInput;
        }
        keys[1].ki.dwFlags = KEYEVENTF_KEYUP;
        if (SendInput(2, keys, sizeof keys[0]) != 2) Bt::Log("full screen button: F11 was not sent (error {})", GetLastError());
    }

    LRESULT OnMessage(UINT message, WPARAM wp, LPARAM lp) {
        switch (message) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;  // the app stays the window in front
        case WM_CLOSE: return 0;
        case WM_SETTINGCHANGE:
            Repaint();  // light or dark
            break;
        case WM_MOUSEMOVE: {
            RECT area{};
            GetClientRect(hwnd, &area);
            const POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            const bool over = PtInRect(&area, pt) != FALSE;  // held, it gets moves from outside too
            if (over == hover) break;
            hover = over;
            TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, hwnd, 0};
            if (over) TrackMouseEvent(&track);
            Repaint();
            break;
        }
        case WM_MOUSELEAVE:
            hover = false;
            Repaint();
            break;
        case WM_LBUTTONDOWN:
            pressed = true;
            SetCapture(hwnd);
            Repaint();
            break;
        case WM_LBUTTONUP: {
            const bool clicked = pressed && hover;
            pressed = false;
            ReleaseCapture();
            Repaint();
            if (clicked) Click();
            break;
        }
        case WM_CAPTURECHANGED:
            pressed = false;
            break;
        default: break;
        }
        return DefWindowProcW(hwnd, message, wp, lp);
    }
};

namespace {

LRESULT CALLBACK ButtonProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (t_button && t_button->hwnd == window) {
        if (message == WM_NCDESTROY) t_button->hwnd = t_button->tip = nullptr;  // Place makes them again
        else return t_button->OnMessage(message, wp, lp);
    }
    return DefWindowProcW(window, message, wp, lp);
}

void CALLBACK OnHit(HWND, UINT, ULONG_PTR id, LRESULT hit) {
    if (t_button && t_button->question.running && id == t_button->question.id) t_button->Answer(hit);
}

}  // namespace

FullScreenButton::FullScreenButton() : m(std::make_unique<Impl>()) {}
FullScreenButton::~FullScreenButton() = default;

void FullScreenButton::Follow(const std::optional<GameWindow>& game) { m->Follow(game); }

void FullScreenButton::RefreshLabels() {
    m->label = Text::Get(IDS_FULLSCREEN_TIP);
    if (!m->hwnd) return;
    SetWindowTextW(m->hwnd, m->label.c_str());
    m->Tip(TTM_UPDATETIPTEXTW);
}

}  // namespace WN::Keymap
