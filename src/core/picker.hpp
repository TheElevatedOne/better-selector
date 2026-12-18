// The xdg-desktop-portal-hyprland custom picker protocol.
// xdph starts the picker with XDPH_WINDOW_SHARING_LIST set and reads one
// "[SELECTION]<flags>/<target>" line from its stdout.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bs {

struct Toplevel {
    std::uint64_t handle = 0;  // what xdph wants back as window:<handle>
    std::string app_class;
    std::string title;
    std::uint64_t address = 0; // Hyprland window address (0 if xdph didn't send it)
};

// Parses "<handle>[HC>]<class>[HT>]<title>[HE>]<address>[HA>]..." (older xdph omits the address).
std::vector<Toplevel> parse_window_list(std::string_view list);
std::vector<Toplevel> window_list_from_env();

struct Region {
    std::string output;
    int x = 0, y = 0, w = 0, h = 0;
};

struct Selection {
    enum class Kind { Screen, Window, Region } kind = Kind::Screen;
    std::string output;        // Screen
    std::uint64_t window = 0;  // Window
    Region region;             // Region
    bool allow_restore = false; // flag 'r': let the app reuse this choice next time
};

std::string format_selection(const Selection &s);

} // namespace bs
