#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include "desktop_app_win.hpp"

#include <windows.h>
#include <dwmapi.h>
#include <shlobj.h>

#include <cstdlib>
#include <filesystem>
#include <string>

// Use webview/webview's built-in MSWebView2 loader so zero external
// WebView2Loader.dll is required beside Audio-Muxora.exe.
#define WEBVIEW_MSWEBVIEW2_BUILTIN_IMPL 1
#define WEBVIEW_MSWEBVIEW2_EXPLICIT_LINK 1
#include "webview/webview.h"

namespace multiaudio {
namespace {

constexpr int kAppIconResourceId = 101;
constexpr DWORD kDwmUseImmersiveDarkMode = 20;
constexpr DWORD kDwmCaptionColor = 35;
constexpr DWORD kDwmBorderColor = 34;

void configure_webview_user_data_folder() {
    wchar_t* local_app_data = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data)) && local_app_data) {
        std::filesystem::path data_dir = std::filesystem::path(local_app_data) / L"Audio-Muxora" / L"WebView2";
        std::error_code ec;
        std::filesystem::create_directories(data_dir, ec);
        SetEnvironmentVariableW(L"WEBVIEW2_USER_DATA_FOLDER", data_dir.c_str());
        CoTaskMemFree(local_app_data);
    }
}

void apply_window_chrome_and_icon(HWND hwnd) {
    if (!hwnd) return;

    // Match the warm-charcoal studio theme (#101113) on the native title bar (Win 10/11).
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, kDwmUseImmersiveDarkMode, &dark, sizeof(dark));

    COLORREF caption_col = RGB(0x10, 0x11, 0x13);
    DwmSetWindowAttribute(hwnd, kDwmCaptionColor, &caption_col, sizeof(caption_col));

    COLORREF border_col = RGB(0x28, 0x26, 0x23);
    DwmSetWindowAttribute(hwnd, kDwmBorderColor, &border_col, sizeof(border_col));

    // Apply embedded Audio-Muxora icon (windows/app.rc ID 101) to title bar + taskbar.
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    HICON icon_big = static_cast<HICON>(LoadImageW(
        hinst, MAKEINTRESOURCEW(kAppIconResourceId), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    HICON icon_small = static_cast<HICON>(LoadImageW(
        hinst, MAKEINTRESOURCEW(kAppIconResourceId), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
    if (icon_big) SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon_big));
    if (icon_small) SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_small));

    // Center window on the primary work area.
    RECT wr{};
    RECT work{};
    if (GetWindowRect(hwnd, &wr) && SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
        const int w = wr.right - wr.left;
        const int h = wr.bottom - wr.top;
        const int x = work.left + ((work.right - work.left) - w) / 2;
        const int y = work.top + ((work.bottom - work.top) - h) / 2;
        SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

} // namespace

bool run_desktop_window(const std::string& url, std::string& err) {
    configure_webview_user_data_folder();

    try {
        webview::webview w(false, nullptr);
        w.set_title("Audio-Muxora");
        w.set_size(1180, 820, WEBVIEW_HINT_NONE);
        w.set_size(760, 560, WEBVIEW_HINT_MIN);

        auto hwnd_res = w.window();
        if (hwnd_res.ok()) {
            apply_window_chrome_and_icon(static_cast<HWND>(hwnd_res.value()));
        }

        w.navigate(url);
        w.run();
        return true;
    } catch (const webview::exception& e) {
        err = e.what();
        return false;
    } catch (const std::exception& e) {
        err = e.what();
        return false;
    }
}

} // namespace multiaudio

#endif // _WIN32
