// WSA-Next © 2027 Marek Wesołowski - wesmar
#include "install/ShareTarget.h"
#include "bluetooth/Log.h"
#include "support/Config.h"
#include "support/Text.h"
#include <Windows.h>
#include <appmodel.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Management.Deployment.h>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <thread>

namespace WN::Install {
namespace fs = std::filesystem;
using namespace winrt::Windows::Management::Deployment;
using Microsoft::WRL::ComPtr;
using winrt::Windows::Foundation::Uri;
namespace {

constexpr wchar_t kName[] = L"wesmar.WSA-Next.Share";
constexpr wchar_t kPublisher[] = L"CN=wesmar";
constexpr wchar_t kPicture[] = L"Share\\app.png";  // in the program's folder

fs::path Folder() {
    const fs::path data = Bt::LogFolder();  // %LOCALAPPDATA%\WSA-Next
    return data.empty() ? fs::path() : data / L"Share";
}

std::wstring Xml(std::wstring_view text) {
    std::wstring out;
    for (const wchar_t c : text) {
        switch (c) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        default: out += c;
        }
    }
    return out;
}

// Everything Windows needs to know of the entry. `build` is the package's version: Windows takes a
// changed manifest (another language) only under another one.
std::string Manifest(unsigned build) {
    const std::wstring name = Xml(Text::Get(IDS_SENDTO_ANDROID_APP));
    return ToUtf8(std::format(
        LR"xml(<?xml version="1.0" encoding="utf-8"?>
<Package xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10"
         xmlns:uap="http://schemas.microsoft.com/appx/manifest/uap/windows10"
         xmlns:uap10="http://schemas.microsoft.com/appx/manifest/uap/windows10/10"
         xmlns:rescap="http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities"
         IgnorableNamespaces="uap uap10 rescap">
  <Identity Name="{0}" Publisher="{1}" Version="1.0.{2}.0" ProcessorArchitecture="neutral" />
  <Properties>
    <DisplayName>{3}</DisplayName>
    <PublisherDisplayName>{4}</PublisherDisplayName>
    <Logo>{5}</Logo>
    <uap10:AllowExternalContent>true</uap10:AllowExternalContent>
  </Properties>
  <Resources><Resource Language="en-us" /></Resources>
  <Dependencies><TargetDeviceFamily Name="Windows.Desktop" MinVersion="10.0.19041.0" MaxVersionTested="10.0.26100.0" /></Dependencies>
  <Capabilities><rescap:Capability Name="runFullTrust" /></Capabilities>
  <Applications>
    <Application Id="Share" Executable="{6}" uap10:TrustLevel="mediumIL" uap10:RuntimeBehavior="win32App">
      <uap:VisualElements AppListEntry="none" DisplayName="{3}" Description="{4}" BackgroundColor="transparent" Square150x150Logo="{5}" Square44x44Logo="{5}" />
      <Extensions>
        <uap:Extension Category="windows.shareTarget">
          <uap:ShareTarget>
            <uap:SupportedFileTypes><uap:SupportsAnyFileType /></uap:SupportedFileTypes>
            <uap:DataFormat>Text</uap:DataFormat>
            <uap:DataFormat>WebLink</uap:DataFormat>
            <uap:DataFormat>Bitmap</uap:DataFormat>
            <uap:DataFormat>StorageItems</uap:DataFormat>
          </uap:ShareTarget>
        </uap:Extension>
      </Extensions>
    </Application>
  </Applications>
</Package>
)xml",
        kName, kPublisher, build, name, Config::kAppTitle, kPicture, Config::kExeName));
}

std::string ReadAll(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

Result<> WriteAll(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    if (!out) return Fail(ErrorText(path.wstring(), ERROR_WRITE_FAULT));
    return {};
}

// The program's Android icon as the PNG file a package wants.
HRESULT WriteIcon(const fs::path& path) {
    constexpr int kPx = 256;
    const auto icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_ANDROID_SETTINGS), IMAGE_ICON, kPx, kPx, 0));
    if (!icon) return HRESULT_FROM_WIN32(GetLastError());
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = wic->CreateBitmapFromHICON(icon, bitmap.GetAddressOf());
    if (SUCCEEDED(hr)) hr = wic->CreateStream(stream.GetAddressOf());
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
    if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(frame.GetAddressOf(), nullptr);
    if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr)) hr = frame->WriteSource(bitmap.Get(), nullptr);
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    DestroyIcon(icon);
    return hr;
}

struct Registered {
    winrt::hstring fullName;
    unsigned build = 0;
};

std::optional<Registered> Find(const PackageManager& manager) {
    for (const auto& package : manager.FindPackagesForUser(L"", kName, kPublisher))
        return Registered{package.Id().FullName(), package.Id().Version().Build};
    return std::nullopt;
}

Result<> Outcome(const DeploymentResult& result) {
    if (SUCCEEDED(result.ExtendedErrorCode())) return {};
    return Fail(std::format(L"{} (0x{:08X})", std::wstring(result.ErrorText()), static_cast<unsigned>(result.ExtendedErrorCode())));
}

Result<> Keep(bool wanted, const fs::path& programFolder) {
    const fs::path folder = Folder();
    if (folder.empty()) return Fail(Text::Get(IDS_UNKNOWN_ERROR));
    const PackageManager manager;
    const auto registered = Find(manager);
    std::error_code ec;
    if (!wanted) {
        if (registered)
            if (auto r = Outcome(manager.RemovePackageAsync(registered->fullName).get()); !r) return r;
        fs::remove_all(folder, ec);
        return {};
    }
    const fs::path manifest = folder / Config::kPackageManifest;
    if (registered && ReadAll(manifest) == Manifest(registered->build)) return {};
    fs::create_directories(folder, ec);
    MakeSharePicture(programFolder);
    if (auto r = WriteAll(manifest, Manifest(registered ? (registered->build + 1) % 0x10000 : 1)); !r) return r;
    RegisterPackageOptions options;
    options.DeveloperMode(true);
    options.ForceUpdateFromAnyVersion(true);
    options.ExternalLocationUri(Uri(programFolder.wstring()));
    return Outcome(manager.RegisterPackageByUriAsync(Uri(manifest.wstring()), options).get());
}

}  // namespace

void MakeSharePicture(const fs::path& programFolder) {
    const fs::path picture = programFolder / kPicture;
    std::error_code ec;
    if (fs::exists(picture, ec)) return;
    fs::create_directories(picture.parent_path(), ec);
    if (ec) return;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);  // WIC; the caller's thread may have it already
    if (FAILED(WriteIcon(picture))) fs::remove(picture, ec);
    if (SUCCEEDED(com)) CoUninitialize();
}

void RemoveSharePicture(const fs::path& programFolder) {
    std::error_code ec;
    fs::remove(programFolder / kPicture, ec);
    fs::remove((programFolder / kPicture).parent_path(), ec);  // only when it is empty
}

Result<> KeepShareTarget(bool wanted, const fs::path& programFolder) {
    Result<> result;
    // Windows' asynchronous calls may be waited for only outside a window's apartment.
    std::thread([&] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        try {
            result = Keep(wanted, programFolder);
        } catch (const winrt::hresult_error& e) {
            result = Fail(std::format(L"{} (0x{:08X})", std::wstring(e.message()), static_cast<unsigned>(e.code())));
        }
    }).join();
    return result;
}

bool StartedByWindowsShare() noexcept {
    wchar_t name[PACKAGE_FAMILY_NAME_MAX_LENGTH + 1]{};
    UINT32 length = static_cast<UINT32>(std::size(name));
    return GetCurrentPackageFamilyName(&length, name) == ERROR_SUCCESS && std::wstring_view(name).starts_with(kName);
}

}  // namespace WN::Install
