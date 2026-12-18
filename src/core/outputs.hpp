// Monitors as Wayland names them (wl_output v4 "name", e.g. DP-1), which is what xdph expects.
#pragma once

#include <string>
#include <vector>

namespace bs {

struct Output {
    std::string name;        // connector, e.g. DP-1
    std::string description; // e.g. "Dell Inc. DELL U2720Q ..."
    int width = 0, height = 0, refresh_mhz = 0;
};

// Opens its own Wayland connection, collects the outputs and closes it.
std::vector<Output> list_outputs();

} // namespace bs
