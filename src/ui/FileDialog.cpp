#include "ui/FileDialog.h"
#include <vangui.h>
#include <algorithm>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <shobjidl.h>   // IFileOpenDialog / FOS_PICKFOLDERS
#include <shlobj.h>     // SHBrowseForFolderW fallback
#ifdef _MSC_VER
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#endif
#endif

namespace nfsmw {

namespace fs = std::filesystem;

#ifdef _WIN32
// --- Native Windows open/save dialog ------------------------------------------
namespace {

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n ? n - 1 : 0, L'\0');
    if (n) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}

/// Build a comdlg filter like: "Supported files\0*.bun;*.bin\0All files\0*.*\0\0"
std::wstring BuildFilter(const std::vector<std::string>& extensions) {
    std::wstring patterns;
    for (const auto& e : extensions) {
        if (!patterns.empty()) patterns += L";";
        patterns += L"*" + Widen(e);
    }
    std::wstring f;
    if (!patterns.empty()) {
        f += L"Supported files (" + patterns + L")";
        f.push_back(L'\0');
        f += patterns;
        f.push_back(L'\0');
    }
    f += L"All files (*.*)";
    f.push_back(L'\0');
    f += L"*.*";
    f.push_back(L'\0');
    f.push_back(L'\0');
    return f;
}

} // namespace

void FileDialog::Show(std::string title, Mode mode,
                      std::vector<std::string> extensions,
                      std::function<void(const fs::path&)> onAccept,
                      std::string defaultName) {
    // Synchronous native dialog; the render loop resumes afterwards.
    const std::wstring wTitle  = Widen(title);
    const std::wstring wFilter = BuildFilter(extensions);

    wchar_t fileBuf[MAX_PATH] = L"";
    if (!defaultName.empty()) {
        std::wstring w = Widen(defaultName);
        wcsncpy_s(fileBuf, w.c_str(), MAX_PATH - 1);
    }

    OPENFILENAMEW ofn{};
    ofn.lStructSize  = sizeof(ofn);
    // Issue #40 fix: GetActiveWindow() returns NULL when the app is not the
    // foreground window, causing the dialog to appear without a parent and
    // potentially land behind the main window on multi-monitor setups.
    // The caller should supply the GLFW window's HWND via SetOwnerHWND(); fall
    // back to GetActiveWindow() only if it was never set.
    ofn.hwndOwner    = ownerHWND_ ? ownerHWND_ : GetActiveWindow();
    ofn.lpstrFilter  = wFilter.c_str();
    ofn.nFilterIndex = 1;
    ofn.lpstrFile    = fileBuf;
    ofn.nMaxFile     = MAX_PATH;
    ofn.lpstrTitle   = wTitle.c_str();
    ofn.Flags        = OFN_NOCHANGEDIR | OFN_EXPLORER;

    std::wstring defExt;
    if (!extensions.empty() && extensions[0].size() > 1) {
        defExt = Widen(extensions[0].substr(1)); // drop the dot
        ofn.lpstrDefExt = defExt.c_str();
    }

    BOOL ok;
    if (mode == Mode::Open) {
        ofn.Flags |= OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        ok = GetOpenFileNameW(&ofn);
    } else {
        ofn.Flags |= OFN_OVERWRITEPROMPT;
        ok = GetSaveFileNameW(&ofn);
    }

    if (ok && onAccept)
        onAccept(fs::path(fileBuf));
}

namespace {

/// Modern themed folder picker (Vista+). Returns empty on cancel/failure.
std::wstring PickFolderModern(const std::wstring& title, HWND owner) {
    std::wstring result;
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dlg))))
        return result;

    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (!title.empty()) dlg->SetTitle(title.c_str());

    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                result = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    return result;
}

/// Legacy fallback if the modern COM dialog is unavailable.
std::wstring PickFolderLegacy(const std::wstring& title, HWND owner) {
    wchar_t buf[MAX_PATH] = L"";
    BROWSEINFOW bi{};
    bi.hwndOwner = owner;
    bi.lpszTitle = title.c_str();
    bi.ulFlags   = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return {};
    std::wstring result;
    if (SHGetPathFromIDListW(pidl, buf)) result = buf;
    CoTaskMemFree(pidl);
    return result;
}

} // namespace

void FileDialog::PickFolder(std::string title,
                            std::function<void(const fs::path&)> onAccept) {
    const std::wstring wTitle = Widen(title);
    HWND owner = ownerHWND_ ? ownerHWND_ : GetActiveWindow();

    // COM may already be initialised by the host; tolerate both outcomes.
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool didInit = SUCCEEDED(hr) && hr != S_FALSE;

    std::wstring picked = PickFolderModern(wTitle, owner);
    if (picked.empty())
        picked = PickFolderLegacy(wTitle, owner);

    if (didInit) CoUninitialize();

    if (!picked.empty() && onAccept)
        onAccept(fs::path(picked));
}

void FileDialog::Draw() {
    // Native dialogs are synchronous; nothing to draw per-frame.
}

bool FileDialog::MatchesFilter(const fs::path&) const { return true; }

#else
// --- Portable VanGui fallback (non-Windows builds) ------------------------------

void FileDialog::Show(std::string title, Mode mode,
                      std::vector<std::string> extensions,
                      std::function<void(const fs::path&)> onAccept,
                      std::string defaultName) {
    title_      = std::move(title);
    mode_       = mode;
    extensions_ = std::move(extensions);
    onAccept_   = std::move(onAccept);
    fileName_   = std::move(defaultName);
    error_.clear();
    if (cwd_.empty() || !fs::exists(cwd_))
        cwd_ = fs::current_path();
    open_ = true;
    justOpened_ = true;
}

void FileDialog::PickFolder(std::string title,
                            std::function<void(const fs::path&)> onAccept) {
    title_      = std::move(title);
    mode_       = Mode::PickFolder;
    extensions_.clear();
    onAccept_   = std::move(onAccept);
    fileName_.clear();
    error_.clear();
    if (cwd_.empty() || !fs::exists(cwd_))
        cwd_ = fs::current_path();
    open_ = true;
    justOpened_ = true;
}

bool FileDialog::MatchesFilter(const fs::path& p) const {
    if (mode_ == Mode::PickFolder) return false; // folders only; no files listed
    if (extensions_.empty()) return true;
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return std::find(extensions_.begin(), extensions_.end(), ext) != extensions_.end();
}

void FileDialog::RefreshDirCache() {
    cachedDirs_.clear();
    cachedFiles_.clear();
    std::error_code ec;
    for (auto& entry : fs::directory_iterator(cwd_, ec)) {
        if (entry.is_directory(ec)) cachedDirs_.push_back(entry);
        else if (MatchesFilter(entry.path())) cachedFiles_.push_back(entry);
    }
    auto byName = [](const fs::directory_entry& a, const fs::directory_entry& b) {
        return a.path().filename() < b.path().filename();
    };
    std::sort(cachedDirs_.begin(), cachedDirs_.end(), byName);
    std::sort(cachedFiles_.begin(), cachedFiles_.end(), byName);
    cachedCwd_ = cwd_;
    dirCacheValid_ = true;
}

void FileDialog::Draw() {
    if (!open_) return;
    if (justOpened_) {
        VanGui::OpenPopup(title_.c_str());
        justOpened_ = false;
    }

    VanGui::SetNextWindowSize(VanVec2(640, 460), VanGuiCond_FirstUseEver);
    if (!VanGui::BeginPopupModal(title_.c_str(), &open_)) return;

    if (VanGui::Button("Up")) {
        if (cwd_.has_parent_path() && cwd_.parent_path() != cwd_)
            cwd_ = cwd_.parent_path();
    }
    VanGui::SameLine();
    VanGui::TextWrapped("%s", cwd_.string().c_str());
    VanGui::Separator();

    if (!dirCacheValid_ || cachedCwd_ != cwd_) RefreshDirCache();

    const float footer = VanGui::GetFrameHeightWithSpacing() * 2.4f;
    if (VanGui::BeginChild("##files", VanVec2(0, -footer), VanGuiChildFlags_Borders)) {
        for (auto& d : cachedDirs_) {
            std::string label = "[dir] " + d.path().filename().string();
            if (VanGui::Selectable(label.c_str(), false,
                                  VanGuiSelectableFlags_AllowDoubleClick)) {
                if (VanGui::IsMouseDoubleClicked(VanGuiMouseButton_Left))
                    cwd_ = d.path();
            }
        }
        for (auto& f : cachedFiles_) {
            std::string name = f.path().filename().string();
            bool selected = (name == fileName_);
            if (VanGui::Selectable(name.c_str(), selected,
                                  VanGuiSelectableFlags_AllowDoubleClick)) {
                fileName_ = name;
                if (VanGui::IsMouseDoubleClicked(VanGuiMouseButton_Left)) {
                    auto chosen = cwd_ / fileName_;
                    open_ = false;
                    VanGui::CloseCurrentPopup();
                    if (onAccept_) onAccept_(chosen);
                }
            }
        }
    }
    VanGui::EndChild();

    // Folder-pick mode: accept the current directory directly.
    if (mode_ == Mode::PickFolder) {
        if (VanGui::Button("Select this folder")) {
            fs::path chosen = cwd_;
            open_ = false;
            VanGui::CloseCurrentPopup();
            if (onAccept_) onAccept_(chosen);
        }
        VanGui::SameLine();
        if (VanGui::Button("Cancel", VanVec2(56, 0))) {
            open_ = false;
            VanGui::CloseCurrentPopup();
        }
        if (!error_.empty())
            VanGui::TextColored(VanVec4(1, 0.4f, 0.4f, 1), "%s", error_.c_str());
        VanGui::EndPopup();
        return;
    }

    char buf[512];
    std::snprintf(buf, sizeof(buf), "%s", fileName_.c_str());
    VanGui::SetNextItemWidth(-130);
    if (VanGui::InputText("##filename", buf, sizeof(buf)))
        fileName_ = buf;
    VanGui::SameLine();

    const char* acceptLabel = (mode_ == Mode::Open) ? "Open" : "Save";
    bool accept = VanGui::Button(acceptLabel, VanVec2(56, 0));
    VanGui::SameLine();
    if (VanGui::Button("Cancel", VanVec2(56, 0))) {
        open_ = false;
        VanGui::CloseCurrentPopup();
    }

    if (!error_.empty())
        VanGui::TextColored(VanVec4(1, 0.4f, 0.4f, 1), "%s", error_.c_str());

    if (accept && !fileName_.empty()) {
        fs::path chosen = cwd_ / fileName_;
        if (mode_ == Mode::Open && !fs::exists(chosen)) {
            error_ = "File does not exist";
        } else {
            open_ = false;
            VanGui::CloseCurrentPopup();
            if (onAccept_) onAccept_(chosen);
        }
    }

    VanGui::EndPopup();
}

#endif // _WIN32

} // namespace nfsmw
