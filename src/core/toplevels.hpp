// The open windows as any compositor with ext-foreign-toplevel-list-v1 names them. Used where the portal
// does not hand the picker a window list (xdg-desktop-portal-wlr).
#pragma once

#include <vector>

#include "picker.hpp"

namespace bs {

// Opens its own Wayland connection, collects the toplevels and closes it. `handle` is a number made up
// here (1, 2, ...); `identifier` is what the portal wants back. Empty without the protocol.
std::vector<Toplevel> list_toplevels();

} // namespace bs
