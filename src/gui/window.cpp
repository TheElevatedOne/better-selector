#include "window.hpp"

#include <ctime>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>

namespace bs {

namespace {

// The workspaces tab (when there is one) and the region tab follow these two.
enum Page { PageScreens, PageWindows };

const char *kCss = R"(
* { border-radius: 0; }
.bs-header { font-weight: bold; }
)";

GtkWidget *scrolled(GtkWidget *child)
{
    GtkWidget *sw = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(sw), child);
    return sw;
}

GtkWidget *left_label(const std::string &text, const char *css_class)
{
    GtkWidget *label = gtk_label_new(text.c_str());
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    if (css_class)
        gtk_style_context_add_class(gtk_widget_get_style_context(label), css_class);
    return label;
}

// The icon an application most likely installed for its window class.
std::string icon_for_class(const std::string &cls)
{
    GtkIconTheme *theme = gtk_icon_theme_get_default();
    std::string lower = cls;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
    for (const std::string &name : {cls, lower})
        if (!name.empty() && gtk_icon_theme_has_icon(theme, name.c_str()))
            return name;
    return "application-x-executable";
}

void select_row(GtkWidget *list, int index)
{
    if (GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), index))
        gtk_list_box_select_row(GTK_LIST_BOX(list), row);
}

} // namespace

PickerWindow::PickerWindow(std::vector<Output> outputs, std::vector<Toplevel> windows,
                           std::vector<Workspace> workspaces, PickContext context)
    : outputs_(std::move(outputs)), windows_(std::move(windows)), workspaces_(std::move(workspaces)),
      context_(std::move(context))
{
    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, kCss, -1, nullptr);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    window_ = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window_), "Share");
    gtk_window_set_decorated(GTK_WINDOW(window_), FALSE);
    gtk_window_set_default_size(GTK_WINDOW(window_), 600, 460);
    g_signal_connect_swapped(window_, "delete-event", G_CALLBACK(+[](PickerWindow *self) {
                                 self->cancel();
                                 return gboolean(TRUE);
                             }), this);
    g_signal_connect(window_, "key-press-event", G_CALLBACK(+[](GtkWidget *, GdkEventKey *ev, PickerWindow *self) {
                         if (ev->keyval == GDK_KEY_Escape) {
                             self->cancel();
                             return gboolean(TRUE);
                         }
                         return gboolean(FALSE);
                     }), this);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_set_border_width(GTK_CONTAINER(vbox), 8);
    gtk_container_add(GTK_CONTAINER(window_), vbox);

    const std::string header =
        context_.app.empty() ? "Choose what to share" : "Choose what to share with " + context_.app;
    gtk_box_pack_start(GTK_BOX(vbox), left_label(header, "bs-header"), FALSE, FALSE, 0);
    std::string note;
    if (!context_.missing.empty())
        note = "Not open right now: " + context_.missing + ".";
    else if (context_.remembered)
        note = "Remembered for this source: next time it is picked without asking.";
    if (!note.empty())
        gtk_box_pack_start(GTK_BOX(vbox), left_label(note, "dim-label"), FALSE, FALSE, 0);

    notebook_ = gtk_notebook_new();
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_screens_page(), gtk_label_new("Screens"));
    gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_windows_page(), gtk_label_new("Windows"));
    // Only where the compositor and xdph can capture a workspace.
    if (!workspaces_.empty())
        workspaces_page_ = gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_workspaces_page(),
                                                    gtk_label_new("Workspaces"));
    if (context_.regions)
        gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_region_page(), gtk_label_new("Region"));
    // What is kept for apps that ask again without a picker, and the way to make one of them ask again.
    if (context_.forget) {
        remembered_page_ = gtk_notebook_append_page(GTK_NOTEBOOK(notebook_), build_remembered_page(), gtk_label_new(""));
        update_remembered_tab();
    }
    gtk_box_pack_start(GTK_BOX(vbox), notebook_, TRUE, TRUE, 0);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    restore_check_ = gtk_check_button_new_with_label("Let the app restore this share without asking");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(restore_check_), context_.allow_restore);
    gtk_box_pack_start(GTK_BOX(bar), restore_check_, FALSE, FALSE, 0);
    gtk_widget_set_no_show_all(restore_check_, !context_.restore_choice);
    GtkWidget *share = share_button_ = gtk_button_new_with_label("Share");
    GtkWidget *cancel = gtk_button_new_with_label("Cancel");
    // Nothing on the Remembered tab can be shared.
    g_signal_connect(notebook_, "switch-page",
                     G_CALLBACK(+[](GtkNotebook *, GtkWidget *, guint page, gpointer data) {
                         auto *self = static_cast<PickerWindow *>(data);
                         gtk_widget_set_sensitive(self->share_button_, static_cast<int>(page) != self->remembered_page_);
                     }),
                     this);
    gtk_style_context_add_class(gtk_widget_get_style_context(share), "suggested-action");
    g_signal_connect_swapped(share, "clicked", G_CALLBACK(+[](PickerWindow *self) { self->accept(); }), this);
    g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(+[](PickerWindow *self) { self->cancel(); }), this);
    gtk_box_pack_end(GTK_BOX(bar), share, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(bar), cancel, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), bar, FALSE, FALSE, 0);

    // Open on what the app got the last time; without a hint on the windows.
    int page = windows_.empty() ? PageScreens : PageWindows;
    if (context_.suggestion) {
        const Selection &s = *context_.suggestion;
        if (s.kind == Selection::Kind::Window) {
            const auto it = std::find_if(windows_.begin(), windows_.end(),
                                         [&](const Toplevel &w) { return w.handle == s.window; });
            if (it != windows_.end()) {
                page = PageWindows;
                select_row(windows_list_, static_cast<int>(it - windows_.begin()));
            }
        } else if (s.kind == Selection::Kind::Screen) {
            const auto it = std::find_if(outputs_.begin(), outputs_.end(),
                                         [&](const Output &o) { return o.name == s.output; });
            if (it != outputs_.end()) {
                page = PageScreens;
                select_row(screens_list_, static_cast<int>(it - outputs_.begin()));
            }
        } else if (s.kind == Selection::Kind::Workspace && workspaces_page_ >= 0) {
            const auto it = std::find_if(workspaces_.begin(), workspaces_.end(),
                                         [&](const Workspace &w) { return w.id == s.workspace; });
            if (it != workspaces_.end()) {
                page = workspaces_page_;
                select_row(workspaces_list_, static_cast<int>(it - workspaces_.begin()));
            }
        }
    }
    gtk_widget_show_all(vbox);
    gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook_), page);
    GtkWidget *list = page == PageWindows ? windows_list_ : page == PageScreens ? screens_list_ : workspaces_list_;
    if (GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list)))
        gtk_widget_grab_focus(GTK_WIDGET(row));
}

GtkWidget *PickerWindow::make_row(const std::string &icon, const std::string &title, const std::string &subtitle)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(row), 6);
    GtkWidget *image = gtk_image_new_from_icon_name(icon.c_str(), GTK_ICON_SIZE_DND);
    gtk_image_set_pixel_size(GTK_IMAGE(image), 32);
    gtk_box_pack_start(GTK_BOX(row), image, FALSE, FALSE, 0);
    GtkWidget *text = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_valign(text, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(text), left_label(title, nullptr), FALSE, FALSE, 0);
    if (!subtitle.empty())
        gtk_box_pack_start(GTK_BOX(text), left_label(subtitle, "dim-label"), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), text, TRUE, TRUE, 0);
    return row;
}

GtkWidget *PickerWindow::build_screens_page()
{
    screens_list_ = gtk_list_box_new();
    for (const auto &o : outputs_) {
        std::string sub = std::to_string(o.width) + "×" + std::to_string(o.height) + " @ " +
                          std::to_string((o.refresh_mhz + 500) / 1000) + " Hz";
        if (!o.description.empty())
            sub += "  —  " + o.description;
        gtk_list_box_insert(GTK_LIST_BOX(screens_list_), make_row("video-display", o.name, sub), -1);
    }
    if (outputs_.empty())
        gtk_list_box_set_placeholder(GTK_LIST_BOX(screens_list_), gtk_label_new("No screens"));
    select_row(screens_list_, 0);
    g_signal_connect_swapped(screens_list_, "row-activated", G_CALLBACK(+[](PickerWindow *self) { self->accept(); }),
                             this);
    return scrolled(screens_list_);
}

GtkWidget *PickerWindow::build_windows_page()
{
    windows_list_ = gtk_list_box_new();
    for (const auto &w : windows_)
        gtk_list_box_insert(GTK_LIST_BOX(windows_list_),
                            make_row(icon_for_class(w.app_class), w.title.empty() ? w.app_class : w.title, w.app_class),
                            -1);
    if (windows_.empty()) {
        GtkWidget *empty = gtk_label_new("No windows to share");
        gtk_widget_show(empty);
        gtk_list_box_set_placeholder(GTK_LIST_BOX(windows_list_), empty);
    }
    select_row(windows_list_, 0);
    g_signal_connect_swapped(windows_list_, "row-activated", G_CALLBACK(+[](PickerWindow *self) { self->accept(); }),
                             this);
    return scrolled(windows_list_);
}

GtkWidget *PickerWindow::build_workspaces_page()
{
    workspaces_list_ = gtk_list_box_new();
    for (const auto &w : workspaces_) {
        std::string on;
        for (const auto &output : w.outputs)
            on += (on.empty() ? "on " : ", ") + output;
        gtk_list_box_insert(GTK_LIST_BOX(workspaces_list_), make_row("view-grid-symbolic", "Workspace " + w.name, on),
                            -1);
    }
    select_row(workspaces_list_, 0);
    g_signal_connect_swapped(workspaces_list_, "row-activated",
                             G_CALLBACK(+[](PickerWindow *self) { self->accept(); }), this);
    return scrolled(workspaces_list_);
}

GtkWidget *PickerWindow::build_region_page()
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    g_autofree char *slurp = g_find_program_in_path("slurp");
    if (!slurp) {
        gtk_box_pack_start(GTK_BOX(box), gtk_label_new("Install slurp to share a region of a screen."), FALSE, FALSE,
                           0);
        return box;
    }
    GtkWidget *button = gtk_button_new_with_label("Select a region…");
    g_signal_connect_swapped(button, "clicked", G_CALLBACK(+[](PickerWindow *self) { self->pick_region(); }), this);
    gtk_box_pack_start(GTK_BOX(box), button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), gtk_label_new("The picker hides while you drag a rectangle."), FALSE, FALSE, 0);
    return box;
}

void PickerWindow::pick_region()
{
    gtk_widget_hide(window_);
    while (gtk_events_pending())
        gtk_main_iteration();

    // %X and %Y are relative to the output, which is what xdph expects.
    const char *argv[] = {"slurp", "-f", "%o@%X,%Y,%w,%h", nullptr};
    g_autofree char *out = nullptr;
    int status = 0;
    Selection s;
    s.kind = Selection::Kind::Region;
    char output[128] = {0};
    const bool ok = g_spawn_sync(nullptr, const_cast<char **>(argv), nullptr,
                                 static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_STDERR_TO_DEV_NULL), nullptr,
                                 nullptr, &out, nullptr, &status, nullptr) &&
                    status == 0 && out &&
                    std::sscanf(out, "%127[^@]@%d,%d,%d,%d", output, &s.region.x, &s.region.y, &s.region.w,
                                &s.region.h) == 5;
    if (!ok || s.region.w <= 0 || s.region.h <= 0) {
        gtk_widget_show(window_); // cancelled with Escape: back to the picker
        return;
    }
    s.region.output = output;
    s.allow_restore = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(restore_check_));
    result_ = s;
    gtk_main_quit();
}

namespace {
struct ForgetData {
    PickerWindow *window;
    std::string id;
};
} // namespace

GtkWidget *PickerWindow::build_remembered_page()
{
    remembered_list_ = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(remembered_list_), GTK_SELECTION_NONE);
    for (const auto &src : context_.sources) {
        std::string sub = src.app.empty() ? "unknown app" : src.app;
        if (src.last_used) {
            char date[32];
            const std::time_t t = static_cast<std::time_t>(src.last_used);
            std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M", std::localtime(&t));
            sub += std::string("  ·  last used ") + date;
        }
        if (src.state == "sharing")
            sub += "  ·  sharing now";
        else if (src.state == "waiting")
            sub += "  ·  its window is not open";
        GtkWidget *row = make_row(icon_for_class(src.app), src.target.empty() ? src.id : src.target, sub);
        GtkWidget *forget = gtk_button_new_with_label("Forget");
        gtk_widget_set_valign(forget, GTK_ALIGN_CENTER);
        gtk_widget_set_tooltip_text(forget, "The app is asked what to share the next time it wants this source");
        auto *data = new ForgetData{this, src.id};
        g_signal_connect_data(
            forget, "clicked",
            G_CALLBACK(+[](GtkButton *button, gpointer p) {
                auto *d = static_cast<ForgetData *>(p);
                PickerWindow *self = d->window;
                if (!self->context_.forget || !self->context_.forget(d->id))
                    return;
                const std::string id = d->id; // the row owns d and goes with it
                auto &all = self->context_.sources;
                all.erase(std::remove_if(all.begin(), all.end(), [&](const RememberedSource &s) { return s.id == id; }),
                          all.end());
                GtkWidget *row = gtk_widget_get_ancestor(GTK_WIDGET(button), GTK_TYPE_LIST_BOX_ROW);
                if (row)
                    gtk_widget_destroy(row);
                self->update_remembered_tab();
            }),
            data, +[](gpointer p, GClosure *) { delete static_cast<ForgetData *>(p); }, GConnectFlags(0));
        gtk_box_pack_end(GTK_BOX(row), forget, FALSE, FALSE, 0);
        gtk_list_box_insert(GTK_LIST_BOX(remembered_list_), row, -1);
    }
    GtkWidget *empty = gtk_label_new("Nothing is remembered.\nA source is kept when an app such as OBS asks for it again.");
    gtk_label_set_justify(GTK_LABEL(empty), GTK_JUSTIFY_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(empty), "dim-label");
    gtk_widget_show(empty);
    gtk_list_box_set_placeholder(GTK_LIST_BOX(remembered_list_), empty);
    return scrolled(remembered_list_);
}

void PickerWindow::show_remembered()
{
    if (remembered_page_ >= 0)
        gtk_notebook_set_current_page(GTK_NOTEBOOK(notebook_), remembered_page_);
}

void PickerWindow::update_remembered_tab()
{
    if (remembered_page_ < 0)
        return;
    GtkWidget *page = gtk_notebook_get_nth_page(GTK_NOTEBOOK(notebook_), remembered_page_);
    const std::string text = context_.sources.empty() ? "Remembered"
                                                      : "Remembered (" + std::to_string(context_.sources.size()) + ")";
    gtk_notebook_set_tab_label_text(GTK_NOTEBOOK(notebook_), page, text.c_str());
}

void PickerWindow::accept()
{
    Selection s;
    s.allow_restore = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(restore_check_));
    const int page = gtk_notebook_get_current_page(GTK_NOTEBOOK(notebook_));
    if (page == remembered_page_)
        return;
    if (page == workspaces_page_) {
        GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(workspaces_list_));
        if (!row)
            return;
        s.kind = Selection::Kind::Workspace;
        s.workspace = workspaces_[gtk_list_box_row_get_index(row)].id;
        result_ = s;
        gtk_main_quit();
        return;
    }
    switch (page) {
    case PageScreens: {
        GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(screens_list_));
        if (!row)
            return;
        s.kind = Selection::Kind::Screen;
        s.output = outputs_[gtk_list_box_row_get_index(row)].name;
        break;
    }
    case PageWindows: {
        GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(windows_list_));
        if (!row)
            return;
        s.kind = Selection::Kind::Window;
        s.window = windows_[gtk_list_box_row_get_index(row)].handle;
        break;
    }
    default:
        pick_region();
        return;
    }
    result_ = s;
    gtk_main_quit();
}

void PickerWindow::cancel()
{
    result_.reset();
    gtk_main_quit();
}

std::optional<Selection> PickerWindow::run()
{
    gtk_widget_show(window_);
    gtk_main();
    gtk_widget_destroy(window_);
    return result_;
}

} // namespace bs
