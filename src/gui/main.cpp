// better-selector: a screen-share picker for xdg-desktop-portal-hyprland that remembers.
// Set it as custom_picker_binary in ~/.config/hypr/xdph.conf.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <glib-unix.h>
#include <gtk/gtk.h>

#include "client.hpp"
#include "daemon.hpp"
#include "model.hpp"
#include "outputs.hpp"
#include "picker.hpp"
#include "toplevels.hpp"
#include "window.hpp"

namespace {

using nlohmann::json;

void usage()
{
    std::puts("Usage: better-selector [OPTION]\n"
              "Screen-share picker for xdg-desktop-portal-hyprland and xdg-desktop-portal-wlr that remembers\n"
              "what each app shares. Without an option it is the picker of xdph: it prints\n"
              "\"[SELECTION]<flags>/<target>\" to stdout, or nothing when cancelled.\n\n"
              "  -w, --wlr             be the chooser of xdg-desktop-portal-wlr (chooser_type=simple):\n"
              "                        prints \"Monitor: <output>\" or \"Window: <identifier>\"\n"
              "  -d, --daemon          run the background part (watches portal requests, keeps the bindings)\n"
              "  -s, --status          show what the daemon knows: sessions and bindings\n"
              "  -b, --bindings        list the remembered sources\n"
              "  -f, --forget ID       forget a remembered source\n"
              "  -l, --list            print the screens, windows and workspaces the picker would offer\n"
              "      --screenshot FILE render the picker with sample data to a PNG file\n"
              "      --allow-token     accepted for xdph (allow_token_by_default); restoring is on by default\n"
              "  -v, --version         show the version\n"
              "  -h, --help            show this help\n\n"
              "Files: $XDG_CONFIG_HOME/better-selector/config.ini, $XDG_STATE_HOME/better-selector/state.json");
}

int list(bool wlr)
{
    for (const auto &o : bs::list_outputs())
        std::printf("screen  %-10s %dx%d  %s\n", o.name.c_str(), o.width, o.height, o.description.c_str());
    if (wlr) {
        for (const auto &w : bs::list_toplevels())
            std::printf("window  %-34s %s  %s\n", w.identifier.c_str(), w.app_class.c_str(), w.title.c_str());
        return 0;
    }
    for (const auto &w : bs::window_list_from_env())
        std::printf("window  %-10llu %s  %s\n", static_cast<unsigned long long>(w.handle), w.app_class.c_str(),
                    w.title.c_str());
    for (const auto &w : bs::workspace_list_from_env()) {
        std::string on;
        for (const auto &output : w.outputs)
            on += (on.empty() ? "" : ",") + output;
        std::printf("workspace  %-7llu %s  %s\n", static_cast<unsigned long long>(w.id), w.name.c_str(), on.c_str());
    }
    return 0;
}

int run_daemon()
{
    bs::Daemon daemon;
    g_autoptr(GError) error = nullptr;
    if (!daemon.start(&error)) {
        std::fprintf(stderr, "better-selector: %s\n", error ? error->message : "could not start the daemon");
        return 1;
    }
    GMainLoop *loop = g_main_loop_new(nullptr, FALSE);
    const auto quit = +[](gpointer data) -> gboolean {
        g_main_loop_quit(static_cast<GMainLoop *>(data));
        return G_SOURCE_REMOVE;
    };
    g_unix_signal_add(SIGTERM, quit, loop);
    g_unix_signal_add(SIGINT, quit, loop);
    g_main_loop_run(loop);
    g_main_loop_unref(loop);
    return 0;
}

void print_bindings(const json &bindings)
{
    if (bindings.empty()) {
        std::puts("No remembered sources.");
        return;
    }
    std::printf("%-9s %-14s %-8s %-11s %s\n", "ID", "APP", "STATE", "LAST USED", "TARGET");
    for (const auto &b : bindings) {
        char date[16] = "-";
        const std::time_t t = b.value("last_used", std::int64_t{0});
        if (t)
            std::strftime(date, sizeof(date), "%Y-%m-%d", std::localtime(&t));
        std::printf("%-9s %-14s %-8s %-11s %s\n", b.value("id", "").c_str(), b.value("app", "").c_str(),
                    b.value("state", "idle").c_str(), date, b.value("target", "").c_str());
    }
}

int status(bool only_bindings)
{
    bs::Client client;
    if (client.connect(false) && client.send({{"op", "status"}})) {
        if (const auto reply = client.receive()) {
            if (only_bindings) {
                print_bindings(reply->value("bindings", json::array()));
                return 0;
            }
            std::printf("Daemon: running, Hyprland %s, %d request(s) in flight\n",
                        reply->value("hyprland", false) ? "connected" : "not found", reply->value("in_flight", 0));
            for (const auto &s : reply->value("sessions", json::array()))
                std::printf("session  %-14s pid %-7d %s%s\n", s.value("app", "?").c_str(), s.value("pid", 0),
                            s.value("started", false) ? "sharing" : "open",
                            s.value("binding", "").empty() ? "" : ("  binding " + s.value("binding", "")).c_str());
            print_bindings(reply->value("bindings", json::array()));
            return 0;
        }
    }
    // No daemon: the file still tells what is remembered.
    if (!only_bindings)
        std::puts("Daemon: not running");
    json bindings = json::array();
    for (const auto &b : bs::Database(bs::state_path()).bindings)
        bindings.push_back(
            {{"id", b.id}, {"app", b.app}, {"target", bs::describe(b.rule)}, {"last_used", b.last_used}});
    print_bindings(bindings);
    return only_bindings ? 0 : 1;
}

// Through the daemon when it runs (it holds the bindings in memory), otherwise in the file.
bool forget_binding(const std::string &id)
{
    bs::Client client;
    if (client.connect(false) && client.send({{"op", "forget"}, {"id", id}})) {
        const auto reply = client.receive();
        return reply && reply->value("ok", false);
    }
    bs::Database db(bs::state_path());
    return db.remove(id) && db.save();
}

// Everything that is remembered, for the picker's "Remembered" tab.
std::vector<bs::RememberedSource> remembered_sources()
{
    json bindings = json::array();
    bs::Client client;
    bool from_daemon = false;
    if (client.connect(false) && client.send({{"op", "status"}})) {
        if (const auto reply = client.receive()) {
            bindings = reply->value("bindings", json::array());
            from_daemon = true;
        }
    }
    if (!from_daemon)
        for (const auto &b : bs::Database(bs::state_path()).bindings)
            bindings.push_back(
                {{"id", b.id}, {"app", b.app}, {"target", bs::describe(b.rule)}, {"last_used", b.last_used}});
    std::vector<bs::RememberedSource> out;
    for (const auto &b : bindings) {
        bs::RememberedSource src;
        src.id = b.value("id", "");
        src.app = b.value("app", "");
        src.target = b.value("target", "");
        src.state = b.value("state", "");
        src.last_used = b.value("last_used", std::int64_t{0});
        if (!src.id.empty())
            out.push_back(std::move(src));
    }
    // Most recently used first.
    std::stable_sort(out.begin(), out.end(),
                     [](const bs::RememberedSource &a, const bs::RememberedSource &b) { return a.last_used > b.last_used; });
    return out;
}

int forget(const char *id)
{
    const bool removed = forget_binding(id);
    if (!removed) {
        std::fprintf(stderr, "better-selector: no remembered source with the ID '%s'\n", id);
        return 1;
    }
    return 0;
}

json to_json(const bs::Selection &s)
{
    switch (s.kind) {
    case bs::Selection::Kind::Window:
        return {{"kind", "window"}, {"handle", s.window}};
    case bs::Selection::Kind::Screen:
        return {{"kind", "screen"}, {"output", s.output}};
    case bs::Selection::Kind::Region:
        return {{"kind", "region"}, {"output", s.region.output}, {"x", s.region.x}, {"y", s.region.y},
                {"w", s.region.w},  {"h", s.region.h}};
    case bs::Selection::Kind::Workspace:
        return {{"kind", "workspace"}, {"id", s.workspace}};
    }
    return {};
}

std::optional<bs::Selection> from_json(const json &j)
{
    bs::Selection s;
    const std::string kind = j.value("kind", "");
    if (kind == "window") {
        s.kind = bs::Selection::Kind::Window;
        s.window = j.value("handle", std::uint64_t{0});
    } else if (kind == "screen") {
        s.kind = bs::Selection::Kind::Screen;
        s.output = j.value("output", "");
    } else if (kind == "workspace") {
        s.kind = bs::Selection::Kind::Workspace;
        s.workspace = j.value("id", std::uint64_t{0});
    } else if (kind == "region") {
        s.kind = bs::Selection::Kind::Region;
        s.region = {j.value("output", ""), j.value("x", 0), j.value("y", 0), j.value("w", 0), j.value("h", 0)};
    } else {
        return std::nullopt;
    }
    return s;
}

int print_line(const std::string &line)
{
    std::puts(line.c_str());
    std::fflush(stdout);
    return 0;
}

// `wlr`: started by xdg-desktop-portal-wlr, which passes no window list and takes screens and windows only.
int run_picker(int *argc, char ***argv, bool wlr)
{
    const auto toplevels = wlr ? bs::list_toplevels() : bs::window_list_from_env();
    const auto outputs = bs::list_outputs();
    const auto workspaces = wlr ? std::vector<bs::Workspace>{} : bs::workspace_list_from_env();
    const auto format = [&](const bs::Selection &s) {
        return wlr ? bs::format_selection_wlr(s, toplevels) : bs::format_selection(s);
    };
    bs::PickContext context;
    context.regions = context.restore_choice = !wlr;
    context.sources = remembered_sources();
    context.forget = forget_binding;
    bs::Client client;

    if (client.connect(true)) {
        json windows = json::array(), names = json::array();
        for (const auto &w : toplevels)
            windows.push_back({{"handle", w.handle}, {"class", w.app_class}, {"title", w.title}, {"address", w.address}});
        for (const auto &o : outputs)
            names.push_back(o.name);
        json shared_workspaces = json::array();
        for (const auto &w : workspaces)
            shared_workspaces.push_back({{"id", w.id}, {"name", w.name}});
        json pick{{"op", "pick"}, {"windows", windows}, {"outputs", names}, {"workspaces", shared_workspaces}};
        if (const char *his = std::getenv("HYPRLAND_INSTANCE_SIGNATURE"))
            pick["his"] = his;
        client.send(pick);
        if (const auto reply = client.receive()) {
            const std::string action = reply->value("action", "ask");
            if (action == "select") {
                if (auto s = from_json(*reply)) {
                    s->allow_restore = true;
                    // Empty: remembered under another portal, which could share it (a region).
                    if (const auto line = format(*s); !line.empty())
                        return print_line(line);
                }
            } else if (action == "none") {
                // The remembered window is not open (or the app's question was already declined).
                return 1;
            }
            context.app = reply->value("app", "");
            context.remembered = reply->value("mode", "") == "remember";
            context.missing = reply->value("missing", "");
            if (reply->contains("suggest"))
                context.suggestion = from_json((*reply)["suggest"]);
        }
    }

    gtk_init(argc, argv);
    bs::PickerWindow win(outputs, toplevels, workspaces, context);
    auto selection = win.run();
    if (!selection) {
        client.send({{"op", "cancelled"}});
        return 1;
    }
    // A remembered source is recognized by the token the portal hands out for it.
    if (context.remembered)
        selection->allow_restore = true;
    json chosen = to_json(*selection);
    chosen["op"] = "chosen";
    client.send(chosen);
    return print_line(format(*selection));
}

int screenshot(int *argc, char ***argv, const char *file)
{
    if (!gtk_init_check(argc, argv))
        return 77;
    std::vector<bs::Output> outputs{{"DP-1", "Dell Inc. DELL U2720Q", 3840, 2160, 60000},
                                    {"HDMI-A-1", "LG Electronics 27GL850", 2560, 1440, 144000}};
    std::vector<bs::Toplevel> windows{{1, "firefox", "Mozilla Firefox", 0x1, {}},
                                      {2, "kitty", "~/projects — nvim", 0x2, {}},
                                      {3, "org.gnome.Nautilus", "Downloads", 0x3, {}},
                                      {4, "steam_app_1245620", "ELDEN RING", 0x4, {}}};
    bs::PickContext context;
    context.app = "obs";
    context.remembered = true;
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    context.sources = {{"a1b2c3d4", "obs", "window: kitty — ~/projects — nvim", "sharing", now - 600},
                       {"e5f6a7b8", "obs", "screen: DP-1", "idle", now - 86400},
                       {"c9d0e1f2", "discord", "window: steam_app_1245620 — ELDEN RING", "idle", now - 5 * 86400}};
    context.forget = [](const std::string &) { return true; };
    bs::Selection suggestion;
    suggestion.kind = bs::Selection::Kind::Window;
    suggestion.window = 2;
    context.suggestion = suggestion;
    std::vector<bs::Workspace> workspaces{{1, "1", {"DP-1"}}, {2, "2", {"HDMI-A-1"}}, {3, "games", {"DP-1"}}};
    if (std::getenv("BS_SCREENSHOT_WORKSPACES")) {
        bs::Selection ws;
        ws.kind = bs::Selection::Kind::Workspace;
        ws.workspace = 3;
        context.suggestion = ws;
    }
    static bs::PickerWindow *win = new bs::PickerWindow(outputs, windows, workspaces, context);
    gtk_widget_show(win->widget());
    if (std::getenv("BS_SCREENSHOT_REMEMBERED"))
        win->show_remembered();
    static int result = 1;
    g_timeout_add(
        400,
        +[](gpointer data) -> gboolean {
            GtkWidget *widget = win->widget();
            const int w = gtk_widget_get_allocated_width(widget), h = gtk_widget_get_allocated_height(widget);
            cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
            cairo_t *cr = cairo_create(surface);
            gtk_widget_draw(widget, cr);
            cairo_destroy(cr);
            result = cairo_surface_write_to_png(surface, static_cast<const char *>(data)) == CAIRO_STATUS_SUCCESS ? 0 : 1;
            cairo_surface_destroy(surface);
            gtk_main_quit();
            return G_SOURCE_REMOVE;
        },
        const_cast<char *>(file));
    gtk_main();
    return result;
}

} // namespace

int main(int argc, char **argv)
{
    bool wlr = false;
    for (int i = 1; i < argc; ++i)
        wlr = wlr || !std::strcmp(argv[i], "-w") || !std::strcmp(argv[i], "--wlr");
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        const auto is = [&](const char *shrt, const char *lng) { return !std::strcmp(a, shrt) || !std::strcmp(a, lng); };
        if (is("-h", "--help")) {
            usage();
            return 0;
        }
        if (is("-v", "--version")) {
            std::puts("better-selector " BS_VERSION);
            return 0;
        }
        if (is("-w", "--wlr"))
            continue;
        if (is("-l", "--list"))
            return list(wlr);
        if (is("-d", "--daemon"))
            return run_daemon();
        if (is("-s", "--status"))
            return status(false);
        if (is("-b", "--bindings"))
            return status(true);
        if (is("-f", "--forget") || !std::strcmp(a, "--screenshot")) {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "better-selector: %s needs an argument\n", a);
                return 2;
            }
            return a[1] == 'f' || a[2] == 'f' ? forget(argv[i + 1]) : screenshot(&argc, &argv, argv[i + 1]);
        }
        if (!std::strcmp(a, "--allow-token"))
            continue;
        std::fprintf(stderr, "better-selector: unknown option '%s'\n", a);
        usage();
        return 2;
    }
    return run_picker(&argc, &argv, wlr);
}
