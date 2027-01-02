// WSA-Next © 2027 Marek Wesołowski - wesmar
#include "gui/ShareMenu.h"
#include "apk/Transfer.h"
#include "bluetooth/Log.h"
#include "gui/AppsPanel.h"
#include "install/Package.h"
#include "install/Traces.h"
#include "support/Config.h"
#include "support/Text.h"
#include <Windows.h>
#include <ShlObj.h>
#include <shcore.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.ShareTarget.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#pragma comment(lib, "shcore.lib")

namespace WN::Ui {
namespace fs = std::filesystem;
namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kClass[] = L"WSANext.ShareMenu";

int Failed(const std::wstring& text) {
    MessageBoxW(nullptr, text.c_str(), Config::kAppTitle, MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    return 1;
}

fs::path KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &path))) return {};
    fs::path folder = path;
    CoTaskMemFree(path);
    return folder;
}

// A menu item's bitmap: 32-bit premultiplied BGRA, top-down, which menus draw with its alpha.
HBITMAP MenuBitmap(const std::vector<std::uint8_t>& pixels, int px) {
    if (pixels.size() != static_cast<std::size_t>(px) * static_cast<std::size_t>(px) * 4) return nullptr;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = px;
    info.bmiHeader.biHeight = -px;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bitmap && bits) std::memcpy(bits, pixels.data(), pixels.size());
    return bitmap;
}

// The Android app chosen in a menu at the mouse pointer: empty when the menu closed without a
// choice, nullopt when there was nothing to choose from (said in a message box).
std::optional<std::wstring> PickApp() {
    std::vector<Apk::LauncherApp> apps;
    for (Apk::LauncherApp& app : Apk::LauncherApps())  // a shortcut in two places is one app
        if (std::ranges::none_of(apps, [&](const Apk::LauncherApp& a) { return a.package == app.package; })) apps.push_back(std::move(app));
    if (apps.empty()) {
        Failed(Text::Get(IDS_SHARE_NO_APPS));
        return std::nullopt;
    }
    std::ranges::sort(apps, [](const Apk::LauncherApp& a, const Apk::LauncherApp& b) {
        return CompareStringEx(LOCALE_NAME_USER_DEFAULT, LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS, a.label.c_str(), -1, b.label.c_str(), -1,
                               nullptr, nullptr, 0) == CSTR_LESS_THAN;
    });

    // The menu's owner: an invisible window at the pointer (its monitor's DPI sizes the icons). It
    // must be the foreground window, or the menu would not close on a click elsewhere.
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    POINT pt{};
    GetCursorPos(&pt);
    HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, Config::kAppTitle, WS_POPUP, pt.x, pt.y, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
    if (!owner) return std::wstring();
    const int px = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForWindow(owner));

    HMENU menu = CreatePopupMenu();
    std::vector<HBITMAP> bitmaps;
    ComPtr<IWICImagingFactory> wic;
    const bool icons = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.GetAddressOf())));
    const fs::path pngs = KnownFolder(FOLDERID_LocalAppData) / L"Packages" / Config::kPackageFamily / L"LocalState";
    for (std::size_t i = 0; i < apps.size(); ++i) {
        std::wstring label;  // '&' would mark a mnemonic
        for (const wchar_t c : apps[i].label) label += c == L'&' ? std::wstring(L"&&") : std::wstring(1, c);
        MENUITEMINFOW item{sizeof item};
        item.fMask = MIIM_ID | MIIM_STRING;
        item.wID = static_cast<UINT>(i + 1);
        item.dwTypeData = label.data();
        if (icons) {
            HBITMAP bitmap = MenuBitmap(AndroidAppIcon(wic.Get(), pngs / (apps[i].package + L".png"), apps[i].icon, apps[i].iconIndex, px), px);
            if (bitmap) {
                item.fMask |= MIIM_BITMAP;
                item.hbmpItem = bitmap;
                bitmaps.push_back(bitmap);
            }
        }
        InsertMenuItemW(menu, static_cast<UINT>(i), TRUE, &item);
    }
    SetForegroundWindow(owner);
    const UINT align = GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
    const int chosen = static_cast<int>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | align, pt.x, pt.y, owner, nullptr));
    PostMessageW(owner, WM_NULL, 0, 0);
    DestroyMenu(menu);
    for (HBITMAP bitmap : bitmaps) DeleteObject(bitmap);
    DestroyWindow(owner);
    return chosen > 0 && static_cast<std::size_t>(chosen) <= apps.size() ? apps[static_cast<std::size_t>(chosen) - 1].package : std::wstring();
}

std::wstring WithoutBlanks(const std::wstring& text) {
    constexpr wchar_t kBlanks[] = L" \t\r\n";
    const std::size_t first = text.find_first_not_of(kBlanks);
    if (first == std::wstring::npos) return {};
    return text.substr(first, text.find_last_not_of(kBlanks) - first + 1);
}

// The text on the Windows clipboard without the blanks around it, empty without any.
std::wstring ClipboardText() {
    std::wstring text;
    if (!OpenClipboard(nullptr)) return text;
    if (HANDLE data = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* chars = static_cast<const wchar_t*>(GlobalLock(data))) {
            text.assign(chars, wcsnlen(chars, GlobalSize(data) / sizeof(wchar_t)));
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return WithoutBlanks(text);
}

using namespace winrt::Windows::ApplicationModel::DataTransfer;

// What another app shared, in files and text WsaClient and Android can take.
struct Shared {
    ShareTarget::ShareOperation operation{nullptr};  // told when everything is handed over
    std::vector<fs::path> files;
    std::wstring text;
    std::wstring error;
};

// Copies of what has no file of its own, or only one its app may delete as soon as it has shared it.
// Android reads a shared file when its app asks for it, so they stay for a day.
fs::path CopiesFolder() {
    const fs::path data = Bt::LogFolder();  // %LOCALAPPDATA%\WSA-Next
    if (data.empty()) return {};
    const fs::path folder = data / L"Shared";
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ignored;
        if (fs::file_time_type::clock::now() - it->last_write_time(ignored) > std::chrono::hours(24)) fs::remove_all(it->path(), ignored);
    }
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const fs::path own = folder / std::format(L"{:08X}{:08X}", now.dwHighDateTime, now.dwLowDateTime);
    ec.clear();
    fs::create_directories(own, ec);
    return ec ? fs::path() : own;
}

bool Temporary(const std::wstring& path) {
    std::wstring lower = path;
    CharLowerBuffW(lower.data(), static_cast<DWORD>(lower.size()));
    return lower.contains(L"\\appdata\\local\\temp\\") || lower.contains(L"\\tempstate\\") || lower.contains(L"\\ac\\temp\\");
}

// A picture without a file (a screenshot, an image copied out of a page) as a PNG file.
HRESULT SavePicture(const winrt::Windows::Storage::Streams::IRandomAccessStream& picture, const fs::path& path) {
    ComPtr<IStream> in;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> source;
    ComPtr<IWICStream> out;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    HRESULT hr = CreateStreamOverRandomAccessStream(static_cast<::IUnknown*>(winrt::get_abi(picture)), IID_PPV_ARGS(in.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = wic->CreateDecoderFromStream(in.Get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.GetAddressOf());
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, source.GetAddressOf());
    if (SUCCEEDED(hr)) hr = wic->CreateStream(out.GetAddressOf());
    if (SUCCEEDED(hr)) hr = out->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
    if (SUCCEEDED(hr)) hr = encoder->Initialize(out.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(frame.GetAddressOf(), nullptr);
    if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr)) hr = frame->WriteSource(source.Get(), nullptr);
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    return hr;
}

// Files before a picture, a picture before text: an app that shares several means the first, and the
// rest stands in for it where it is not taken. A link and a text belong together.
void Read(Shared& shared) {
    namespace Storage = winrt::Windows::Storage;
    const auto arguments = winrt::Windows::ApplicationModel::AppInstance::GetActivatedEventArgs()
                               .try_as<winrt::Windows::ApplicationModel::Activation::ShareTargetActivatedEventArgs>();
    if (!arguments) return;
    shared.operation = arguments.ShareOperation();
    shared.operation.ReportStarted();
    const DataPackageView data = shared.operation.Data();
    if (data.Contains(StandardDataFormats::StorageItems())) {
        Storage::StorageFolder copies{nullptr};
        for (const auto& item : data.GetStorageItemsAsync().get()) {
            const auto file = item.try_as<Storage::StorageFile>();
            if (!file) continue;  // a folder: Android's apps take files
            const std::wstring path(file.Path());
            std::error_code ec;
            if (!path.empty() && !Temporary(path) && fs::is_regular_file(path, ec)) {
                shared.files.emplace_back(path);
                continue;
            }
            if (!copies) copies = Storage::StorageFolder::GetFolderFromPathAsync(CopiesFolder().wstring()).get();
            const auto copy = file.CopyAsync(copies, file.Name(), Storage::NameCollisionOption::GenerateUniqueName).get();
            shared.files.emplace_back(std::wstring(copy.Path()));
        }
    }
    if (shared.files.empty() && data.Contains(StandardDataFormats::Bitmap())) {
        SYSTEMTIME now{};
        GetLocalTime(&now);
        const fs::path picture = CopiesFolder() / std::format(L"{:04}-{:02}-{:02} {:02}.{:02}.{:02}.png", now.wYear, now.wMonth, now.wDay,
                                                              now.wHour, now.wMinute, now.wSecond);
        winrt::check_hresult(SavePicture(data.GetBitmapAsync().get().OpenReadAsync().get(), picture));
        shared.files.push_back(picture);
    }
    if (shared.files.empty()) {
        if (data.Contains(StandardDataFormats::Text())) shared.text = WithoutBlanks(std::wstring(data.GetTextAsync().get()));
        if (data.Contains(StandardDataFormats::WebLink())) {
            const std::wstring link(data.GetWebLinkAsync().get().RawUri());
            if (!shared.text.contains(link)) shared.text += (shared.text.empty() ? L"" : L"\n") + link;
        }
    }
    shared.operation.ReportDataRetrieved();
}

int HandOver(const std::wstring& package, const std::wstring& text, const std::vector<fs::path>& files) {
    if (!files.empty()) {
        if (auto r = Install::ShareWithAndroidApp(package, files); !r) return Failed(r.error());
        return 0;
    }
    if (!Install::AndroidPackageName(package)) return Failed(Text::Get(IDS_UNKNOWN_ERROR));
    if (auto r = Apk::ShareText(package, text, {}); !r) return Failed(r.error());
    return 0;
}

}  // namespace

int ShareFromWindows() {
    Shared shared;
    // Windows' asynchronous calls may be waited for only outside a window's apartment.
    std::thread([&] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        try {
            Read(shared);
        } catch (const winrt::hresult_error& e) {
            shared.error = ErrorText(Text::Get(IDS_SENDTO_ANDROID_APP), static_cast<unsigned long>(e.code()));
        }
    }).join();
    int result = 2;
    if (!shared.error.empty()) result = Failed(shared.error);
    else if (shared.files.empty() && shared.text.empty()) result = Failed(Text::Get(IDS_SHARE_NOTHING));
    else if (const auto picked = PickApp(); !picked) result = 1;
    else if (!picked->empty()) result = HandOver(*picked, shared.text, shared.files);
    try {
        if (shared.operation) shared.operation.ReportCompleted();
    } catch (const winrt::hresult_error&) {  // the app that shared has closed
    }
    return result;
}

int ShareWithAndroid(int argc, wchar_t** argv) {
    std::wstring package;
    std::optional<std::wstring> text;
    std::vector<fs::path> files;
    for (int i = 0; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"--package") == 0 && i + 1 < argc && package.empty()) {
            package = argv[++i];
            continue;
        }
        if (_wcsicmp(argv[i], L"--text") == 0 && i + 1 < argc && !text) {
            text = argv[++i];
            continue;
        }
        if (_wcsicmp(argv[i], L"--clipboard") == 0 && !text) {
            text = ClipboardText();
            continue;
        }
        files.emplace_back(argv[i]);
    }
    if (files.empty() == !text) return Failed(L"WSA-Next.exe share [--package <package>] <file>... | --text <text> | --clipboard");
    if (text && text->empty()) return Failed(Text::Get(IDS_SHARE_NO_TEXT));
    if (package.empty()) {
        const auto picked = PickApp();
        if (!picked) return 1;
        if (picked->empty()) return 2;
        package = *picked;
    }
    return HandOver(package, text.value_or(std::wstring()), files);
}

}  // namespace WN::Ui
