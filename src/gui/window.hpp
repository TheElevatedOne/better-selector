#pragma once

#include <cstdint>
#include <functional>
#include <gtk/gtk.h>
#include <optional>
#include <string>
#include <vector>

#include "outputs.hpp"
#include "picker.hpp"

namespace bs {

// A source the daemon keeps for an app (OBS: one per capture source), for the "Remembered" tab.
struct RememberedSource {
    std::string id, app, target; // target as describe(rule) gives it: "window: kitty — nvim"
    std::string state;           // "sharing" while the app uses it, otherwise "idle" or ""
    std::int64_t last_used = 0;  // unix seconds, 0 when never
};

// What the daemon knows about the request the picker is shown for.
struct PickContext {
    std::string app;           // the program that asks, "" when unknown
    bool remembered = false;   // the choice is kept for this source of the app
    std::string missing;       // the remembered target that is not there right now
    std::optional<Selection> suggestion; // what the app got the last time, preselected
    bool allow_restore = true;
    bool regions = true;       // the portal can share a part of a screen
    bool restore_choice = true; // the portal lets the picker decide about restore tokens
    std::vector<RememberedSource> sources;           // everything remembered, for every app
    std::function<bool(const std::string &id)> forget; // drops one; the tab is hidden without it
};

// The picker window: tabs for screens, windows, workspaces (when xdph offers any) and regions.
// run() blocks until the user picks something or cancels.
class PickerWindow {
public:
    PickerWindow(std::vector<Output> outputs, std::vector<Toplevel> windows, std::vector<Workspace> workspaces,
                 PickContext context);
    std::optional<Selection> run();
    GtkWidget *widget() const { return window_; }
    // Opens the "Remembered" tab (screenshots and tests).
    void show_remembered();

private:
    GtkWidget *build_screens_page();
    GtkWidget *build_windows_page();
    GtkWidget *build_workspaces_page();
    GtkWidget *build_region_page();
    GtkWidget *build_remembered_page();
    void update_remembered_tab();
    void accept();
    void cancel();
    void pick_region();

    static GtkWidget *make_row(const std::string &icon, const std::string &title, const std::string &subtitle);

    std::vector<Output> outputs_;
    std::vector<Toplevel> windows_;
    std::vector<Workspace> workspaces_;
    PickContext context_;
    GtkWidget *window_ = nullptr;
    GtkWidget *notebook_ = nullptr;
    GtkWidget *screens_list_ = nullptr;
    GtkWidget *windows_list_ = nullptr;
    GtkWidget *workspaces_list_ = nullptr;
    int workspaces_page_ = -1; // the tab's index, -1 without workspace sharing
    int remembered_page_ = -1; // the "Remembered" tab's index, -1 when it is not shown
    GtkWidget *remembered_list_ = nullptr;
    GtkWidget *share_button_ = nullptr;
    GtkWidget *restore_check_ = nullptr;
    std::optional<Selection> result_;
};

} // namespace bs
