#pragma once

#include <string>

namespace pipensx::bg {

// Ultrahand watches this folder and shows a Switch-2-style toast over
// whatever is running. Any app or sysmodule may drop a .notify file here.
void writeUltrahandNotification(const std::string& text,
                                const std::string& title = "pipensx");

} // namespace pipensx::bg
