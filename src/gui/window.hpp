#pragma once

#include <gtk/gtk.h>
#include <optional>
#include <string>
#include <vector>

#include "outputs.hpp"
#include "picker.hpp"

namespace bs {

// What the daemon knows about the request the picker is shown for.
struct PickContext {
    std::string app;           // the program that asks, "" when unknown
    bool remembered = false;   // the choice is kept for this source of the app
    std::string missing;       // the remembered target that is not there right now
    std::optional<Selection> suggestion; // what the app got the last time, preselected
    bool allow_restore = true;
};

// The picker window: tabs for screens, windows and regions.
// run() blocks until the user picks something or cancels.
class PickerWindow {
public:
    PickerWindow(std::vector<Output> outputs, std::vector<Toplevel> windows, PickContext context);
    std::optional<Selection> run();
    GtkWidget *widget() const { return window_; }

private:
    GtkWidget *build_screens_page();
    GtkWidget *build_windows_page();
    GtkWidget *build_region_page();
    void accept();
    void cancel();
    void pick_region();

    static GtkWidget *make_row(const std::string &icon, const std::string &title, const std::string &subtitle);

    std::vector<Output> outputs_;
    std::vector<Toplevel> windows_;
    PickContext context_;
    GtkWidget *window_ = nullptr;
    GtkWidget *notebook_ = nullptr;
    GtkWidget *screens_list_ = nullptr;
    GtkWidget *windows_list_ = nullptr;
    GtkWidget *restore_check_ = nullptr;
    std::optional<Selection> result_;
};

} // namespace bs
