#pragma once

#ifdef _WIN32

#include <string>

namespace multiaudio {

/// Opens Audio-Muxora inside a native Windows WebView2 desktop window.
/// Blocks until the user closes the window, then returns true.
/// Returns false (setting err) if the WebView2 runtime could not be initialized.
bool run_desktop_window(const std::string& url, std::string& err);

} // namespace multiaudio

#endif // _WIN32
