// The xdg-desktop-portal-hyprland custom picker protocol.
// xdph starts the picker with XDPH_WINDOW_SHARING_LIST (and XDPH_WORKSPACE_SHARING_LIST_V3) set and reads one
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
    std::string identifier;    // ext-foreign-toplevel-list-v1 identifier, when the list comes from there
};

// Parses "<handle>[HC>]<class>[HT>]<title>[HE>]<address>[HA>]..." (older xdph omits the address).
std::vector<Toplevel> parse_window_list(std::string_view list);
std::vector<Toplevel> window_list_from_env();

// A workspace xdph can share (only compositors with workspace capture pass any).
struct Workspace {
    std::uint64_t id = 0;             // what xdph wants back as workspace-id:<id>; valid while xdph runs
    std::string name;
    std::vector<std::string> outputs; // the monitors it is on, when xdph says so
};

// Parses XDPH_WORKSPACE_SHARING_LIST_V3: "<id>[HN>]<len>:<name>[HM>]<count>:<len>:<output>...[HE>]...".
// Lengths are in bytes; names may contain anything.
std::vector<Workspace> parse_workspace_list(std::string_view list);
// Parses XDPH_WORKSPACE_SHARING_LIST_V2: "<len>:<name>:<id>;...".
std::vector<Workspace> parse_workspace_list_v2(std::string_view list);
// Empty when xdph (or the compositor) cannot share workspaces.
std::vector<Workspace> workspace_list_from_env();

struct Region {
    std::string output;
    int x = 0, y = 0, w = 0, h = 0;
};

struct Selection {
    enum class Kind { Screen, Window, Region, Workspace } kind = Kind::Screen;
    std::string output;        // Screen
    std::uint64_t window = 0;  // Window
    std::uint64_t workspace = 0; // Workspace: its id
    Region region;             // Region
    bool allow_restore = false; // flag 'r': let the app reuse this choice next time
};

std::string format_selection(const Selection &s);

// The same for xdg-desktop-portal-wlr's "simple" chooser: "Monitor: <output>" or "Window: <identifier>".
// `windows` is the list the selection's handle is from. Empty for what xdpw cannot share (a region, a
// workspace) or an unknown window.
std::string format_selection_wlr(const Selection &s, const std::vector<Toplevel> &windows);

} // namespace bs
