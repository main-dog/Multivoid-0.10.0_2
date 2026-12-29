// ui/server_browser_filter.h -- pure server-browser row filter helper (RAW-391).

#pragma once

namespace ui::server_browser_filter {

inline bool ShouldHideRow(bool incompatible, bool locked,
                          bool hideIncompatible, bool hideLocked) {
    if (hideIncompatible && incompatible) return true;
    if (hideLocked && locked) return true;
    return false;
}

}  // namespace ui::server_browser_filter
