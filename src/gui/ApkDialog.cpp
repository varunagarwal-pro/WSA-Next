// WSA-Next © 2027 Marek Wesołowski - wesmar
#include <Windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <Shlwapi.h>
#include <ShObjIdl.h>
#include <wincodec.h>
#include "gui/ApkDialog.h"
#include "apk/Bundle.h"
#include "apk/Transfer.h"
#include "gui/Accessibility.h"
#include "gui/AppsPanel.h"
#include "gui/Theme.h"
#include "gui/Widgets.h"
#include "install/Package.h"
#include "resources/resource.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/Text.h"
#include "thumbnail/ApkIcon.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <format>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace WN::Ui {
namespace {

constexpr wchar_t kClass[] = L"WSANext.ApkDialog";
constexpr UINT kProgressMessage = WM_APP + 1, kDoneMessage = WM_APP + 2;
constexpr UINT_PTR kAnimationTimer = 1;
constexpr int kWidth = 480, kIcon = 48;  // DIP
constexpr int kTitleId = 1, kTextId = 2, kProgressId = 3, kNoteId = 4;

// What the file is to the app installed in Android: not installed (or Android not running), a
// newer version, the same one, an older one (which Android refuses).
enum class Kind { New, Update, Same, Older };
enum class Page { Question, Working, Done, Failed };

std::wstring VersionText(const std::wstring& name, std::uint64_t code) {
    return name.empty() ? std::to_wstring(code) : Text::Format(IDS_APK_VERSION, name, code);
}

// An app names itself: a name of any length must not make the window taller than the screen.
std::wstring Short(std::wstring text, std::size_t limit) {
    if (text.size() <= limit) return text;
    text.resize(limit - 1);
    if (IS_HIGH_SURROGATE(text.back())) text.pop_back();
    return text + L'…';
}

// What the worker tells the window.
struct News {
    std::mutex lock;
    Apk::Stage stage = Apk::Stage::Connecting;
    std::uint64_t done = 0, total = 0;
    std::optional<Result<std::wstring>> result;
};

// The question, then the progress, then the result, in one window that looks like WSA-Next's own
// (light or dark as Windows is, or as set in View > Theme).
class ApkWindow final : private Access::Content {
public:
    // `bundle` is nullptr for a file that cannot be read: the window only says so.
    ApkWindow(const std::wstring& file, const Apk::Bundle* bundle) : m_file(file), m_bundle(bundle) {
        if (bundle) m_label = Short(bundle->label, 80);
    }
    ApkWindow(const ApkWindow&) = delete;
    ApkWindow& operator=(const ApkWindow&) = delete;
    ~ApkWindow() {
        if (m_worker.joinable()) {
            m_worker.request_stop();
            m_worker.join();
        }
    }

    void Ask(Kind kind, std::wstring details) {
        m_kind = kind;
        m_page = Page::Question;
        m_text = std::move(details);
        switch (kind) {
        case Kind::New: m_title = Text::Format(IDS_APK_QUESTION, m_label), m_action = Text::Get(IDS_APK_INSTALL); break;
        case Kind::Update: m_title = Text::Format(IDS_APK_UPDATE_QUESTION, m_label), m_action = Text::Get(IDS_APK_UPDATE); break;
        case Kind::Same: m_title = Text::Format(IDS_APK_SAME_QUESTION, m_label), m_action = Text::Get(IDS_APK_REINSTALL); break;
        case Kind::Older:  // Android refuses it (a lower version code): nothing is sent
            m_title = Text::Format(IDS_APK_OLDER_QUESTION, m_label);
            m_note = Text::Get(IDS_APK_OLDER_TEXT);
            break;
        }
    }
    void Fail(std::wstring title, std::wstring text) {
        m_page = Page::Failed;
        m_title = std::move(title);
        m_text = Short(std::move(text), 1200);
        m_note.clear();
        m_action.clear();
    }

    // False: the window could not be made.
    bool Run() {
        RegisterOnce();
        // On the screen with the mouse: the file was just double-clicked there.
        POINT mouse{};
        GetCursorPos(&mouse);
        MONITORINFO screen{sizeof screen};
        GetMonitorInfoW(MonitorFromPoint(mouse, MONITOR_DEFAULTTOPRIMARY), &screen);
        m_hwnd = CreateWindowExW(WS_EX_APPWINDOW, kClass, Text::Get(IDS_APK_TITLE).c_str(),
                                 WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN, screen.rcWork.left,
                                 screen.rcWork.top, 100, 100, nullptr, nullptr, GetModuleHandleW(nullptr), this);
        if (!m_hwnd) return false;
        m_window = m_hwnd;
        Center(screen.rcWork);
        ShowWindow(m_hwnd, SW_SHOWNORMAL);
        SetForegroundWindow(m_hwnd);
        FocusButton();
        MSG msg;
        while (!m_closed) {
            const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
            if (got <= 0) break;
            if (msg.message == WM_KEYDOWN && msg.wParam == 'C' && GetKeyState(VK_CONTROL) < 0) {
                CopyToClipboard(m_hwnd, m_title + L"\r\n" + m_text + (m_note.empty() ? L"" : L"\r\n" + m_note));
                continue;
            }
            if (!IsDialogMessageW(m_hwnd, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        m_window = nullptr;
        DestroyWindow(m_hwnd);
        return true;
    }

    [[nodiscard]] bool Installed() const noexcept { return m_page == Page::Done; }
    [[nodiscard]] bool Failed() const noexcept { return m_page == Page::Failed; }

private:
    static void RegisterOnce() {
        WNDCLASSEXW wc{sizeof wc};
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        if (GetClassInfoExW(instance, kClass, &wc)) return;
        wc.lpfnWndProc = Proc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_APP));
        wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
    }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        ApkWindow* self = nullptr;
        if (message == WM_NCCREATE) {
            self = static_cast<ApkWindow*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
            self->m_hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<ApkWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (message == WM_NCDESTROY) SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return self ? self->Handle(message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
    }

    void Build() {
        m_fonts.Create(GetDpiForWindow(m_hwnd));
        ApplyBackdrop(m_hwnd);
        m_primary = CreateButton(m_hwnd, IDOK, L"");
        m_close = CreateButton(m_hwnd, IDCANCEL, L"");
        RenderAppIcon();
        Show();
    }

    // The app's own icon as Explorer shows it on the file and WSA once the app is installed
    // (thumbnail/ApkIcon.h); WSA-Next's when the file has none that can be drawn. Premultiplied BGRA.
    void RenderAppIcon() {
        m_iconPx = m_fonts.S(kIcon);
        m_icon.clear();
        ComPtr<IStream> stream;
        if (m_bundle && SUCCEEDED(SHCreateStreamOnFileEx(m_file.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, FILE_ATTRIBUTE_NORMAL, FALSE,
                                                         nullptr, stream.GetAddressOf()))) {
            m_icon = Thumbnail::RenderIcon(stream.Get(), static_cast<UINT>(m_iconPx));
            for (std::size_t i = 0; i + 3 < m_icon.size(); i += 4)
                for (std::size_t c = 0; c < 3; ++c) m_icon[i + c] = static_cast<std::uint8_t>((m_icon[i + c] * m_icon[i + 3] + 127) / 255);
        }
        if (!m_icon.empty()) return;
        ComPtr<IWICImagingFactory> wic;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.GetAddressOf()))))
            m_icon = AndroidAppIcon(wic.Get(), {}, ModulePath(), -IDI_APP, m_iconPx);
    }

    // The page's buttons, text and size.
    void Show() {
        const bool primary = !m_action.empty();
        const HWND focus = GetFocus();
        SetWindowTextW(m_primary, m_action.c_str());
        ShowWindow(m_primary, primary ? SW_SHOWNA : SW_HIDE);
        const bool cancel = m_page == Page::Working || (m_page == Page::Question && primary);
        SetWindowTextW(m_close, Text::Get(cancel ? IDS_CANCEL : IDS_CLOSE).c_str());
        Layout();
        if (focus == m_primary || focus == m_close) FocusButton();
        RedrawWindow(m_hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
    void FocusButton() { SetFocus(m_action.empty() ? m_close : m_primary); }

    void Layout() {
        const auto& f = m_fonts;
        const float width = f.F(static_cast<float>(kWidth)), pad = f.F(24), right = width - pad;
        m_iconRect = {pad, pad, pad + static_cast<float>(m_iconPx), pad + static_cast<float>(m_iconPx)};
        const float left = m_iconRect.right + f.F(16), inner = right - left;
        float y = pad;
        auto paragraph = [&](D2D1_RECT_F& r, const std::wstring& text, Font font, float gap) {
            const float h = text.empty() ? 0 : std::ceil(TextHeight(f, font, text, inner));
            r = {left, y, right, y + h};
            if (h > 0) y += h + f.F(gap);
        };
        paragraph(m_titleRect, m_title, Font::Title, 10);
        if (m_page == Page::Working) {
            y += f.F(4);
            m_progressRect = {left, y, right, y + f.F(4)};
            y += f.F(14);
        }
        paragraph(m_textRect, m_text, Font::Body, 12);
        paragraph(m_noteRect, m_note, Font::Body, 12);
        y = std::max(y, m_iconRect.bottom + f.F(12)) + f.F(12);
        // The buttons stay where they are from one page to the next, unless a page needs more room.
        m_bodyHeight = std::max(m_bodyHeight, y);
        y = m_bodyHeight;
        const float footer = f.F(72), height = f.F(32);
        m_footer = {0, y, width, y + footer};
        float x = right;
        for (const HWND button : {m_close, m_primary}) {
            wchar_t text[160]{};
            GetWindowTextW(button, text, static_cast<int>(std::size(text)));
            const float w = std::ceil(std::max(f.F(124), TextWidth(f, Font::Body, text) + f.F(32)));
            x -= w;
            SetWindowPos(button, nullptr, static_cast<int>(x), static_cast<int>(y + (footer - height) / 2), static_cast<int>(w),
                         static_cast<int>(height), SWP_NOZORDER | SWP_NOACTIVATE);
            x -= f.F(8);
        }
        RECT rc{0, 0, static_cast<LONG>(width), static_cast<LONG>(std::ceil(y + footer))};
        AdjustWindowRectExForDpi(&rc, static_cast<DWORD>(GetWindowLongPtrW(m_hwnd, GWL_STYLE)), FALSE,
                                 static_cast<DWORD>(GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE)), f.dpi());
        SetWindowPos(m_hwnd, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    void Center(const RECT& work) {
        RECT r{};
        GetWindowRect(m_hwnd, &r);
        SetWindowPos(m_hwnd, nullptr, work.left + (work.right - work.left - (r.right - r.left)) / 2,
                     std::max(work.top, work.top + (work.bottom - work.top - (r.bottom - r.top)) * 2 / 5), 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    void PaintSurface() {
        PaintScope ps(m_hwnd);
        RECT client{};
        GetClientRect(m_hwnd, &client);
        const auto& f = m_fonts;
        Paint(ps.dc(), client, f, [&](Canvas& c) {
            c.Clear(Graphics::Get().Base());
            DrawIcon(c);
            c.Paragraph(m_title, m_titleRect, Font::Title, Color::Text);
            if (m_page == Page::Working) DrawProgress(c);
            if (!m_text.empty()) c.Paragraph(m_text, m_textRect, Font::Body, Color::Text2);
            if (!m_note.empty()) c.Paragraph(m_note, m_noteRect, Font::Body, Color::Text);
            c.Fill(m_footer, Color::Footer);
            c.Line({m_footer.left, m_footer.top + 0.5f}, {m_footer.right, m_footer.top + 0.5f}, Color::FooterLine);
        });
    }

    void DrawIcon(Canvas& c) {
        const auto& f = m_fonts;
        const auto size = static_cast<UINT32>(m_iconPx);
        ComPtr<ID2D1Bitmap> bitmap;
        if (!m_icon.empty() &&
            SUCCEEDED(c.target().CreateBitmap(D2D1::SizeU(size, size), m_icon.data(), size * 4,
                                              D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                              bitmap.GetAddressOf())))
            c.target().DrawBitmap(bitmap.Get(), m_iconRect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        // The result, as a mark on the icon's corner.
        wchar_t mark = 0;
        D2D1_COLOR_F color{};
        if (m_page == Page::Done) mark = Icon::StatusOk, color = Color::Success;
        else if (m_page == Page::Failed) mark = Icon::StatusError, color = Color::Critical;
        else if (m_kind == Kind::Older) mark = Icon::StatusWarn, color = Color::Caution;
        if (!mark) return;
        const D2D1_POINT_2F center{m_iconRect.right - f.F(3), m_iconRect.bottom - f.F(3)};
        c.Circle(center, f.F(11), Color::OpaqueBase);
        c.Text(std::wstring(1, mark), {center.x - f.F(11), center.y - f.F(11), center.x + f.F(11), center.y + f.F(11)}, Font::Icon, color,
               Align::Center);
    }

    void DrawProgress(Canvas& c) {
        const D2D1_RECT_F& t = m_progressRect;
        const float radius = (t.bottom - t.top) / 2, width = t.right - t.left;
        c.Fill(t, Color::Track, radius);
        if (m_percent < 0) {
            const float segment = width * 0.28f, phase = static_cast<float>((GetTickCount64() - m_animationStart) % 1600) / 1600.0f;
            const float x = t.left - segment + (width + segment) * phase;
            c.PushClip(t);
            c.Fill({std::max(x, t.left), t.top, std::min(x + segment, t.right), t.bottom}, Color::AccentText, radius);
            c.PopClip();
        } else if (m_percent > 0) {
            c.Fill({t.left, t.top, t.left + width * static_cast<float>(m_percent) / 100.0f, t.bottom}, Color::AccentText, radius);
        }
    }

    // -1: how long it takes is not known.
    void SetPercent(int percent) {
        const int before = m_percent;
        m_percent = percent;
        if (percent < 0) {
            if (before >= 0) m_animationStart = GetTickCount64();
            SetTimer(m_hwnd, kAnimationTimer, 15, nullptr);
        } else {
            KillTimer(m_hwnd, kAnimationTimer);
            m_access.PercentChanged(kProgressId, before, percent);
        }
        if (m_taskbar) {
            m_taskbar->SetProgressState(m_hwnd, percent < 0 ? TBPF_INDETERMINATE : TBPF_NORMAL);
            if (percent >= 0) m_taskbar->SetProgressValue(m_hwnd, static_cast<ULONGLONG>(percent), 100);
        }
        InvalidateBody();
    }
    void InvalidateBody() {
        const RECT r{0, 0, static_cast<LONG>(m_footer.right), static_cast<LONG>(m_footer.top)};
        InvalidateRect(m_hwnd, &r, FALSE);
    }

    void Start() {
        m_page = Page::Working;
        m_title = Text::Format(m_kind == Kind::Update ? IDS_APK_UPDATING : IDS_APK_INSTALLING, m_label);
        m_text = Text::Get(IDS_APK_CONNECTING);
        m_action.clear();
        m_animationStart = GetTickCount64();
        Show();
        SetPercent(-1);
        Say();
        m_worker = std::jthread([this](std::stop_token stop) {
            const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            auto result = Apk::Install(
                *m_bundle,
                [this](Apk::Stage stage, std::uint64_t done, std::uint64_t total) {
                    {
                        std::lock_guard guard(m_news.lock);
                        m_news.stage = stage;
                        m_news.done = done;
                        m_news.total = total;
                    }
                    if (const HWND w = m_window.load()) PostMessageW(w, kProgressMessage, 0, 0);
                },
                stop);
            {
                std::lock_guard guard(m_news.lock);
                m_news.result = std::move(result);
            }
            if (SUCCEEDED(com)) CoUninitialize();
            if (const HWND w = m_window.load(); w && !stop.stop_requested()) PostMessageW(w, kDoneMessage, 0, 0);
        });
    }

    void ShowNews() {
        if (m_page != Page::Working) return;
        Apk::Stage stage;
        std::uint64_t done = 0, total = 0;
        {
            std::lock_guard guard(m_news.lock);
            stage = m_news.stage;
            done = m_news.done;
            total = m_news.total;
        }
        const bool sending = stage == Apk::Stage::Sending;
        const int percent = sending ? total ? static_cast<int>(done * 100 / total) : 0 : -1;
        if (stage == m_shownStage && percent == m_percent) return;
        const bool newStage = stage != m_shownStage;
        m_shownStage = stage;
        m_text = sending ? Text::Format(IDS_APK_SENDING, FormatBytes(done), FormatBytes(total))
                         : Text::Get(stage == Apk::Stage::StartingAndroid ? IDS_APK_STARTING
                                     : stage == Apk::Stage::Installing    ? IDS_APK_PM
                                                                          : IDS_APK_CONNECTING);
        if (newStage) {
            Layout();  // the text can need another line
            m_access.Announce(m_text, Access::Speech::Progress);
        }
        SetPercent(percent);
    }

    void ShowResult() {
        if (m_page != Page::Working) return;
        if (m_worker.joinable()) m_worker.join();
        KillTimer(m_hwnd, kAnimationTimer);
        const Result<std::wstring>& result = *m_news.result;  // the worker is done
        if (result) {
            m_page = Page::Done;
            m_title = Text::Format(m_kind == Kind::Update ? IDS_APK_UPDATED : IDS_APK_DONE, m_label);
            m_text = Text::Get(IDS_APK_DONE_TEXT);
            m_action = Text::Get(IDS_APK_OPEN);
        } else {
            Fail(Text::Format(IDS_APK_FAILED, m_label), result.error());
        }
        if (m_taskbar) {
            m_taskbar->SetProgressState(m_hwnd, result ? TBPF_NOPROGRESS : TBPF_ERROR);
            if (!result) m_taskbar->SetProgressValue(m_hwnd, 100, 100);
        }
        Show();
        Say();
        // Somebody working elsewhere learns of it from the taskbar; the window does not jump forward.
        if (GetForegroundWindow() != m_hwnd) {
            FLASHWINFO flash{sizeof flash, m_hwnd, FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0};
            FlashWindowEx(&flash);
        }
    }

    // Screen readers: the window is named by its title and read whole as it opens.
    void Say() {
        m_access.ChildrenChanged();
        m_access.Announce(m_title + L" " + m_text, m_page == Page::Failed ? Access::Speech::Important : Access::Speech::Polite);
    }
    void AccessRoot(Access::Element& root) override {
        root.name = m_title;
        root.dialog = true;
    }
    void AccessElements(std::vector<Access::Element>& out) override {
        auto add = [&](int id, Access::Role role, const std::wstring& name, const D2D1_RECT_F& r) {
            Access::Element e;
            e.id = id;
            e.role = role;
            e.name = name;
            e.level = 1;
            e.bounds = {static_cast<LONG>(r.left), static_cast<LONG>(r.top), static_cast<LONG>(r.right), static_cast<LONG>(r.bottom)};
            if (role == Access::Role::ProgressBar) e.percent = m_percent;
            out.push_back(std::move(e));
        };
        add(kTitleId, Access::Role::Heading, m_title, m_titleRect);
        if (m_page == Page::Working) add(kProgressId, Access::Role::ProgressBar, m_title, m_progressRect);
        if (!m_text.empty()) add(kTextId, Access::Role::Text, m_text, m_textRect);
        if (!m_note.empty()) add(kNoteId, Access::Role::Text, m_note, m_noteRect);
        int id = 100;
        for (const HWND button : {m_primary, m_close}) {
            ++id;
            if (!(GetWindowLongPtrW(button, GWL_STYLE) & WS_VISIBLE)) continue;
            Access::Element e;
            e.id = id;
            e.role = Access::Role::Window;
            e.hwnd = button;
            out.push_back(std::move(e));
        }
    }

    LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam) {
        if (LRESULT result = 0; m_access.Handle(message, wParam, lParam, result)) return result;
        if (message == m_taskbarCreated && m_taskbarCreated) {
            if (!m_taskbar) CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(m_taskbar.GetAddressOf()));
            if (m_taskbar && FAILED(m_taskbar->HrInit())) m_taskbar.Reset();
            return 0;
        }
        switch (message) {
        case WM_CREATE:
            m_taskbarCreated = RegisterWindowMessageW(L"TaskbarButtonCreated");
            Build();
            m_access.Attach(m_hwnd, *this);
            return 0;
        case WM_DESTROY:
            KillTimer(m_hwnd, kAnimationTimer);
            m_access.Detach();
            return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: PaintSurface(); return 0;
        case WM_TIMER:
            if (wParam == kAnimationTimer && !IsIconic(m_hwnd)) InvalidateRect(m_hwnd, nullptr, FALSE);
            return 0;
        case WM_DPICHANGED: {
            const auto& r = *reinterpret_cast<const RECT*>(lParam);
            m_fonts.Create(HIWORD(wParam));
            RenderAppIcon();
            m_bodyHeight = 0;
            SetWindowPos(m_hwnd, nullptr, r.left, r.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            Layout();
            RedrawWindow(m_hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
            return 0;
        }
        case WM_SETTINGCHANGE:
        case WM_THEMECHANGED:
        case WM_DWMCOMPOSITIONCHANGED:  // light or dark, high contrast
            ApplyBackdrop(m_hwnd);
            RedrawWindow(m_hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
            return 0;
        case kProgressMessage: ShowNews(); return 0;
        case kDoneMessage: ShowResult(); return 0;
        case WM_DRAWITEM: {
            const auto& dis = *reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
            DrawButton(dis, m_fonts, {dis.hwndItem == m_primary ? ButtonKind::Accent : ButtonKind::Standard, 0, false});
            return TRUE;
        }
        case DM_GETDEFID: {
            // Enter presses the button with the focus. Not while the app installs: a second Enter
            // on Install would cancel it.
            if (m_page == Page::Working) return 0;
            return MAKELRESULT(m_action.empty() || GetFocus() == m_close ? IDCANCEL : IDOK, DC_HASDEFID);
        }
        case WM_COMMAND:
            if (LOWORD(wParam) == IDOK && !m_action.empty()) {
                if (m_page == Page::Question) Start();
                else if (m_page == Page::Done) {
                    (void)Install::LaunchApp(m_bundle->package);
                    m_closed = true;
                }
            } else if (LOWORD(wParam) == IDCANCEL) {
                m_closed = true;
            }
            return 0;
        case WM_CLOSE: m_closed = true; return 0;
        default: break;
        }
        return DefWindowProcW(m_hwnd, message, wParam, lParam);
    }

    const std::wstring& m_file;
    const Apk::Bundle* m_bundle;
    std::wstring m_label, m_title, m_text, m_note, m_action;  // m_action empty: only Cancel or Close
    Kind m_kind = Kind::New;
    Page m_page = Page::Question;
    HWND m_hwnd = nullptr, m_primary = nullptr, m_close = nullptr;
    Fonts m_fonts;
    std::vector<std::uint8_t> m_icon;
    int m_iconPx = 0;
    D2D1_RECT_F m_iconRect{}, m_titleRect{}, m_progressRect{}, m_textRect{}, m_noteRect{}, m_footer{};
    float m_bodyHeight = 0;
    int m_percent = -1;
    Apk::Stage m_shownStage = Apk::Stage::Connecting;
    ULONGLONG m_animationStart = 0;
    ComPtr<ITaskbarList3> m_taskbar;
    UINT m_taskbarCreated = 0;
    bool m_closed = false;
    Access::Window m_access;
    News m_news;
    std::atomic<HWND> m_window{nullptr};  // for the worker; nullptr once the window is going
    std::jthread m_worker;
};

// Without Direct2D there is nothing to draw with: the same words in a message box.
int Unpainted(const std::wstring& title, const std::wstring& text) {
    MessageBoxW(nullptr, text.c_str(), title.c_str(), MB_OK | MB_ICONERROR);
    return 1;
}

// Without the background host, Android is reached only as administrator (an unsigned build runs
// no host): this file again, after a UAC prompt.
bool RelaunchElevated(const std::wstring& file) {
    const std::wstring self = ModulePath(), arguments = std::format(L"open-apk \"{}\"", file);
    SHELLEXECUTEINFOW info{sizeof info};
    info.fMask = SEE_MASK_NOASYNC;
    info.lpVerb = L"runas";
    info.lpFile = self.c_str();
    info.lpParameters = arguments.c_str();
    info.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&info) != FALSE;
}

}  // namespace

int InstallApkDialog(const std::wstring& file) {
    const bool painted = Graphics::Get().Ready();
    const auto bundle = Apk::Bundle::Open(file);
    if (!bundle) {
        const std::wstring title = Text::Format(IDS_APK_UNREADABLE, Short(std::filesystem::path(file).filename().wstring(), 120));
        if (!painted) return Unpainted(title, bundle.error());
        ApkWindow window(file, nullptr);
        window.Fail(title, bundle.error());
        window.Run();
        return 1;
    }
    if (!IsElevated() && !Apk::HostListening()) return RelaunchElevated(file) ? 0 : 1;
    if (!painted) return Unpainted(Text::Get(IDS_APK_TITLE), Graphics::Get().Failure());

    std::wstring details = Text::Format(IDS_APK_DETAILS, bundle->package, VersionText(Short(bundle->versionName, 120), bundle->versionCode),
                                        FormatBytes(bundle->TotalBytes()));
    if (bundle->ApkCount() > 1) details += L"\n" + Text::Format(IDS_APK_SPLITS, bundle->ApkCount() - 1);  // beside the base APK
    if (bundle->ObbCount() > 0) details += L"\n" + Text::Format(IDS_APK_OBB, bundle->ObbCount());

    // Already installed? Asked only while Android runs; otherwise the question stays a plain one.
    bool known = false;
    Kind kind = Kind::New;
    if (const auto installed = Apk::QueryInstalled(bundle->package, known)) {
        details += L"\n" + Text::Format(IDS_APK_INSTALLED_VERSION, VersionText(Short(installed->name, 120), installed->code));
        kind = bundle->versionCode > installed->code ? Kind::Update : bundle->versionCode == installed->code ? Kind::Same : Kind::Older;
    }
    ApkWindow window(file, &*bundle);
    window.Ask(kind, std::move(details));
    if (!window.Run()) return 1;
    return window.Installed() ? 0 : window.Failed() ? 1 : 4;
}

}  // namespace WN::Ui
