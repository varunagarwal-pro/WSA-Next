// WSA-Next © 2027 Marek Wesołowski - wesmar
// An entry for Android apps in Windows' own Share window (D#120): what a browser, Explorer or any
// other app shares there goes to an Android app, as with "Send to > Android app" (gui/ShareMenu.h).
//
// Windows offers only programs with a package identity as targets. WSA-Next has none, and WSA's own
// package stays as Microsoft made it, so the entry is a small package of its own: a manifest in
// %LOCALAPPDATA%\WSA-Next\Share, with WSA-Next.exe in %ProgramFiles%\WSA-Next as its program (a
// package with an external location, Windows 10 2004 and newer). It is registered for this user the
// way WSA is, with Windows' developer mode, and holds nothing but that entry. Windows looks for its
// picture beside the program: Share\app.png there, made by the first one who may write it.
#pragma once
#include "support/Common.h"
#include <filesystem>

namespace WN::Install {

// The entry is there (registered) exactly when `wanted`, in the current language and for the program
// in `programFolder`; nothing happens when it is so already. Blocks for about a second when it is not.
Result<> KeepShareTarget(bool wanted, const std::filesystem::path& programFolder);
// The entry's picture in `programFolder` (an administrator's work); without it the entry has none.
void MakeSharePicture(const std::filesystem::path& programFolder);
void RemoveSharePicture(const std::filesystem::path& programFolder);

// Windows' Share window started this process.
[[nodiscard]] bool StartedByWindowsShare() noexcept;

}  // namespace WN::Install
