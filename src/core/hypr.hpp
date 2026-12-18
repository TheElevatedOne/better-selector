// Hyprland IPC: the window list with what xdph does not tell (pid, initial class and title, focus order).
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "model.hpp"

namespace bs::hypr {

// $XDG_RUNTIME_DIR/hypr/<signature>. `signature` overrides $HYPRLAND_INSTANCE_SIGNATURE; without either
// the newest instance directory is used. Empty when there is none.
std::string instance_dir(const std::string &signature = "");

// Sends one request ("j/clients") to .socket.sock and returns the whole reply.
std::optional<std::string> request(const std::string &dir, const std::string &command);

// All mapped windows. `handle` is 0: only xdph knows it.
std::vector<WindowInfo> clients(const std::string &dir);

// Parses the reply of "j/clients" (exposed for the tests).
std::vector<WindowInfo> parse_clients(const std::string &json_text);

// The names of the workspaces that exist right now (Hyprland drops a workspace when it is empty).
std::vector<std::string> workspaces(const std::string &dir);
// Parses the reply of "j/workspaces" (exposed for the tests).
std::vector<std::string> parse_workspaces(const std::string &json_text);
// The program a process runs, "" when it cannot be read.
std::string exe_of(int pid);

} // namespace bs::hypr
