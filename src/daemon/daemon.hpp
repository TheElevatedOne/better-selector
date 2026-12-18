// The resident part. It watches the session bus to learn which application asks the portal for a
// screencast (and with which restore token), remembers what each source was bound to, and answers the
// picker that xdph starts.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gio/gio.h>
#include <nlohmann/json.hpp>

#include "model.hpp"
#include "picker.hpp"

namespace bs {

// A portal screencast session of an application.
struct Session {
    std::string handle; // object path
    std::string sender; // unique bus name of the application
    std::string app;    // basename of its program
    std::string exe;
    int pid = 0;
    std::string token;  // restore token it sent with SelectSources
    std::uint32_t persist_mode = 0, types = 0;
    std::string binding;       // id of the binding this session was answered from
    std::uint64_t address = 0; // the window it shares, when known
    bool started = false;
};

// What the bus monitor saw, handed from the D-Bus thread to the main loop.
struct BusEvent {
    enum class Kind { AppSelect, AppStart, ImplSelect, Reply, Response, SessionClosed } kind;
    std::string sender, destination, path, session, token, handle_token;
    std::uint32_t persist_mode = 0, types = 0, response = 0, serial = 0;
};

class Daemon {
public:
    Daemon();
    ~Daemon();

    // Binds the socket and starts watching. False when another daemon is running or the socket fails.
    bool start(GError **error);

    // The decision for one picker run; public for the tests.
    // `msg` is the picker's "pick" message, the reply is what is sent back.
    nlohmann::json decide(const nlohmann::json &msg, struct PickState &state);
    void chosen(const nlohmann::json &msg, const struct PickState &state);
    void cancelled(const struct PickState &state);

    void handle_bus_event(const BusEvent &ev);
    void window_closed(std::uint64_t address);
    void workspace_destroyed(const std::string &name);
    // Looks for the windows and workspaces that waiting bindings want; both lists are Hyprland's current ones.
    void evaluate_waiting(const std::vector<WindowInfo> &windows, const std::vector<std::string> &workspaces = {});

    nlohmann::json status() const;

    Config config;
    Database db;
    // Injectable for the tests: the pid and program behind a bus name, and the messages shown to the user.
    std::function<int(const std::string &sender)> pid_of_sender;
    std::function<std::string(int pid)> exe_of_pid;
    std::function<bool(int pid)> process_alive;
    std::function<void(const std::string &summary, const std::string &body)> notify;
    std::function<std::int64_t()> now_ms;
    std::function<std::vector<WindowInfo>()> hypr_clients;
    std::function<std::vector<std::string>()> hypr_workspaces;

private:
    struct Conn;
    struct Inflight {
        std::string frontend; // who called the backend
        std::uint32_t serial;
        std::string session;
    };
    struct Answer {
        std::int64_t time_ms = 0;
        bool cancelled = false;
        Rule rule;
        std::uint64_t address = 0;
    };
    struct Active {
        int pid = 0;
        std::uint64_t address = 0;
        std::string session;
    };
    struct Reload {
        std::string binding;
        std::int64_t expires_ms = 0;
    };

    Session *current_session();
    std::vector<WindowInfo> enrich(const nlohmann::json &windows) const;
    void connect_hyprland();
    void schedule_waiting_check();
    static gboolean on_incoming(GSocketService *, GSocketConnection *, GObject *, gpointer self);
    static void on_line(GObject *source, GAsyncResult *res, gpointer data);
    void handle_message(const std::shared_ptr<Conn> &conn, const nlohmann::json &msg);
    static void reply(const std::shared_ptr<Conn> &conn, const nlohmann::json &j);
    static GDBusMessage *bus_filter(GDBusConnection *, GDBusMessage *msg, gboolean incoming, gpointer self);
    static void on_hypr_line(GObject *source, GAsyncResult *res, gpointer self);

    std::map<std::string, Session> sessions_;
    std::map<std::string, std::string> start_requests_; // request path -> session handle
    std::deque<Inflight> inflight_;                     // backend SelectSources calls without a reply
    std::string last_select_;                           // session of the newest SelectSources
    std::int64_t last_select_ms_ = 0;
    std::map<int, Answer> answers_;                // ask mode: the last answer per requesting pid
    std::map<std::string, Active> active_;         // binding id -> running share
    std::map<std::string, int> waiting_;           // binding id -> pid of the app that wants it
    std::map<int, Reload> reloads_;                // pid -> the binding its next token-less request is for
    std::map<std::string, std::uint64_t> last_address_; // binding id -> window address in this session

    GSocketService *service_ = nullptr;
    GDBusConnection *monitor_ = nullptr;
    GDBusConnection *bus_ = nullptr;
    GSocketConnection *hypr_events_ = nullptr;
    GDataInputStream *hypr_in_ = nullptr;
    std::string hypr_dir_;
    guint waiting_check_ = 0;
    guint hypr_retry_ = 0;
};

// What the daemon keeps between a picker's "pick" and its answer.
struct PickState {
    std::string session; // "" when the requester is unknown
    std::string app;
    int pid = 0;
    AppPolicy::Mode mode = AppPolicy::Mode::Ask;
    std::string binding; // the binding that was looked for, if any
    std::vector<WindowInfo> windows;
    std::vector<Workspace> workspaces;
};

} // namespace bs
