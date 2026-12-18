// What better-selector remembers: which window (or screen) a source of an app was bound to, and how to
// find that window again later.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace bs {

// A window as Hyprland describes it, plus the handle xdph wants back.
struct WindowInfo {
    std::uint64_t handle = 0;  // xdph handle (lower 32 bits), 0 when the window is not shareable right now
    std::uint64_t address = 0; // Hyprland window address
    std::string cls, title, initial_class, initial_title;
    std::string exe;           // /proc/<pid>/exe of the window's process
    int pid = 0;
    int focus = -1;            // Hyprland focusHistoryID: 0 is the focused window, -1 unknown
};

// How to find a share target again.
struct Rule {
    std::string kind = "window"; // "window", "screen", "region" or "workspace"
    // window
    std::string cls, initial_class, exe, title, initial_title;
    // workspace: its name (xdph's id for it changes)
    std::string workspace;
    // screen and region
    std::string output;
    int x = 0, y = 0, w = 0, h = 0;

    bool operator==(const Rule &) const = default;
};

// One remembered source of an app that keeps its sources (OBS: one per capture source).
struct Binding {
    std::string id;
    std::string app;   // basename of the requesting program
    std::string token; // the portal restore token the app sends for this source
    Rule rule;
    std::int64_t created = 0, last_used = 0; // unix seconds
};

// 0 when `w` cannot be the window of `rule`; otherwise higher is better.
// `last_address` is the address the rule was last bound to in this Hyprland session (0 if unknown).
int score(const Rule &rule, const WindowInfo &w, std::uint64_t last_address = 0);

// The shareable window (handle != 0) that fits `rule` best, nullptr when none fits.
const WindowInfo *best_match(const Rule &rule, const std::vector<WindowInfo> &windows, std::uint64_t last_address = 0);

Rule rule_from_window(const WindowInfo &w);

// "window: <class> — <title>" etc., for lists and messages.
std::string describe(const Rule &rule);

class Database {
public:
    // A missing or broken file gives an empty database.
    explicit Database(std::string path);
    bool save() const;

    Binding *by_token(const std::string &app, const std::string &token);
    Binding *by_id(const std::string &id);
    Binding &add(const std::string &app, const Rule &rule);
    bool remove(const std::string &id);
    // Drops bindings that were not used for `days` days. Returns how many.
    int prune(int days, std::int64_t now);

    std::vector<Binding> bindings;
    // The last choice per app, used to preselect a row when the app is asked again.
    std::map<std::string, Rule> last;

private:
    std::string path_;
};

struct AppPolicy {
    enum class Mode { Auto, Ask, Remember };
    Mode mode = Mode::Auto;
    // Ask mode: requests of the same app within this many seconds after an answer get the same answer.
    int reuse_seconds = 15;
    // Remember mode: when the remembered window is not open, answer "nothing" instead of asking.
    bool wait_when_missing = true;
};

class Config {
public:
    // Reads an ini file: [defaults] and [app:<program>] groups. A missing file gives the defaults.
    explicit Config(const std::string &path);
    AppPolicy policy_for(const std::string &app) const;
    int prune_days = 180;

private:
    AppPolicy defaults_;
    std::map<std::string, AppPolicy> apps_;
};

// Auto mode: apps that ask the portal to persist their choice (OBS) are remembered, the others are asked.
AppPolicy::Mode effective_mode(const AppPolicy &policy, std::uint32_t persist_mode);

std::string config_path(); // $XDG_CONFIG_HOME/better-selector/config.ini
std::string state_path();  // $XDG_STATE_HOME/better-selector/state.json
std::string socket_path(); // $XDG_RUNTIME_DIR/better-selector.sock

// The object path of the portal request a call from `sender` (":1.42") with `handle_token` gets.
std::string request_path(const std::string &sender, const std::string &handle_token);

} // namespace bs
