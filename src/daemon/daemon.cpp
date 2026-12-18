#include "daemon.hpp"

#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <cstring>

#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>

#include "hypr.hpp"

namespace bs {

using nlohmann::json;

namespace {

constexpr const char *kBackendName = "org.freedesktop.impl.portal.desktop.hyprland";
// How long after the picker asked the bus monitor may still deliver the request it belongs to.
constexpr guint kSettleMs = 30;
// A request without a restore token within this time after "window is open again" belongs to that binding.
constexpr std::int64_t kReloadWindowMs = 120'000;

std::string basename_of(const std::string &path)
{
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string lookup_string(GVariant *dict, const char *key)
{
    const char *value = nullptr;
    if (dict && g_variant_lookup(dict, key, "&s", &value) && value)
        return value;
    return {};
}

std::uint32_t lookup_u32(GVariant *dict, const char *key)
{
    guint32 value = 0;
    if (dict)
        g_variant_lookup(dict, key, "u", &value);
    return value;
}

// The picker answer for `rule` among what can be shared right now; null when its target is not there.
json resolve(const Rule &rule, const PickState &state, const std::vector<std::string> &outputs,
             std::uint64_t last_address, std::uint64_t *address)
{
    const auto &windows = state.windows;
    if (rule.kind == "workspace") {
        for (const auto &ws : state.workspaces)
            if (ws.name == rule.workspace)
                return {{"kind", "workspace"}, {"id", ws.id}};
        return nullptr;
    }
    if (rule.kind == "window") {
        const WindowInfo *w = best_match(rule, windows, last_address);
        if (!w)
            return nullptr;
        if (address)
            *address = w->address;
        return {{"kind", "window"}, {"handle", w->handle}};
    }
    if (std::find(outputs.begin(), outputs.end(), rule.output) == outputs.end())
        return nullptr;
    if (rule.kind == "screen")
        return {{"kind", "screen"}, {"output", rule.output}};
    return {{"kind", "region"}, {"output", rule.output}, {"x", rule.x}, {"y", rule.y}, {"w", rule.w}, {"h", rule.h}};
}

struct Invocation {
    Daemon *self;
    BusEvent event;
};

} // namespace

struct Daemon::Conn {
    Daemon *self = nullptr;
    GSocketConnection *connection = nullptr;
    GDataInputStream *in = nullptr;
    PickState state;

    ~Conn()
    {
        g_clear_object(&in);
        g_clear_object(&connection);
    }
};

Daemon::Daemon() : config(config_path()), db(state_path())
{
    pid_of_sender = [this](const std::string &sender) {
        if (!bus_)
            return 0;
        g_autoptr(GVariant) ret =
            g_dbus_connection_call_sync(bus_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                        "GetConnectionUnixProcessID", g_variant_new("(s)", sender.c_str()),
                                        G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE, 500, nullptr, nullptr);
        guint32 pid = 0;
        if (ret)
            g_variant_get(ret, "(u)", &pid);
        return static_cast<int>(pid);
    };
    exe_of_pid = [](int pid) { return hypr::exe_of(pid); };
    process_alive = [](int pid) { return pid > 0 && (kill(pid, 0) == 0 || errno == EPERM); };
    notify = [this](const std::string &summary, const std::string &body) {
        if (!bus_)
            return;
        GVariantBuilder actions, hints;
        g_variant_builder_init(&actions, G_VARIANT_TYPE("as"));
        g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
        g_dbus_connection_call(bus_, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                               "org.freedesktop.Notifications", "Notify",
                               g_variant_new("(susssasa{sv}i)", "better-selector", 0u, "video-display", summary.c_str(),
                                             body.c_str(), &actions, &hints, 10000),
                               nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
    };
    now_ms = [] { return static_cast<std::int64_t>(g_get_monotonic_time() / 1000); };
    hypr_clients = [this] {
        if (hypr_dir_.empty())
            hypr_dir_ = hypr::instance_dir();
        return hypr::clients(hypr_dir_);
    };
    hypr_workspaces = [this] {
        if (hypr_dir_.empty())
            hypr_dir_ = hypr::instance_dir();
        return hypr::workspaces(hypr_dir_);
    };
}

Daemon::~Daemon()
{
    if (waiting_check_)
        g_source_remove(waiting_check_);
    if (hypr_retry_)
        g_source_remove(hypr_retry_);
    if (service_) {
        g_socket_service_stop(service_);
        g_object_unref(service_);
        g_unlink(socket_path().c_str());
    }
    g_clear_object(&hypr_in_);
    g_clear_object(&hypr_events_);
    g_clear_object(&monitor_);
    g_clear_object(&bus_);
}

bool Daemon::start(GError **error)
{
    const std::string path = socket_path();
    {
        // A socket that still answers belongs to a running daemon.
        g_autoptr(GSocketClient) client = g_socket_client_new();
        g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(path.c_str());
        g_autoptr(GSocketConnection) probe =
            g_socket_client_connect(client, G_SOCKET_CONNECTABLE(addr), nullptr, nullptr);
        if (probe) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_EXISTS, "another better-selector daemon is running");
            return false;
        }
    }
    g_unlink(path.c_str());
    service_ = g_socket_service_new();
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(path.c_str());
    if (!g_socket_listener_add_address(G_SOCKET_LISTENER(service_), addr, G_SOCKET_TYPE_STREAM,
                                       G_SOCKET_PROTOCOL_DEFAULT, nullptr, nullptr, error))
        return false;
    g_chmod(path.c_str(), 0600);
    g_signal_connect(service_, "incoming", G_CALLBACK(on_incoming), this);

    bus_ = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, error);
    if (!bus_)
        return false;

    // A second connection that only listens: a monitor cannot call methods anymore.
    g_autofree char *address = g_dbus_address_get_for_bus_sync(G_BUS_TYPE_SESSION, nullptr, error);
    if (!address)
        return false;
    monitor_ = g_dbus_connection_new_for_address_sync(
        address,
        static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                          G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
        nullptr, nullptr, error);
    if (!monitor_)
        return false;
    g_dbus_connection_set_exit_on_close(monitor_, FALSE);
    g_dbus_connection_add_filter(monitor_, bus_filter, this, nullptr);

    const std::string from_backend = std::string("sender='") + kBackendName + "'";
    const std::string returns = "type='method_return'," + from_backend;
    const std::string errors = "type='error'," + from_backend;
    GVariantBuilder rules;
    g_variant_builder_init(&rules, G_VARIANT_TYPE("as"));
    for (const char *rule : {"type='method_call',interface='org.freedesktop.portal.ScreenCast'",
                             "type='method_call',interface='org.freedesktop.impl.portal.ScreenCast',member='SelectSources'",
                             "type='signal',interface='org.freedesktop.portal.Request',member='Response'",
                             "type='method_call',interface='org.freedesktop.portal.Session',member='Close'",
                             "type='signal',interface='org.freedesktop.portal.Session',member='Closed'",
                             returns.c_str(), errors.c_str()})
        g_variant_builder_add(&rules, "s", rule);
    g_autoptr(GVariant) ret = g_dbus_connection_call_sync(
        monitor_, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus.Monitoring", "BecomeMonitor",
        g_variant_new("(asu)", &rules, 0u), nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, error);
    if (!ret)
        return false;

    connect_hyprland();
    if (db.prune(config.prune_days, g_get_real_time() / G_USEC_PER_SEC) > 0)
        db.save();
    g_socket_service_start(service_);
    return true;
}

// ---------------------------------------------------------------------------------------------------
// Bus monitor

GDBusMessage *Daemon::bus_filter(GDBusConnection *, GDBusMessage *msg, gboolean incoming, gpointer data)
{
    // Until the bus confirmed BecomeMonitor the connection is an ordinary one; from then on every message
    // is somebody else's and must never be answered.
    static bool monitoring = false;
    if (!incoming)
        return msg;
    const GDBusMessageType type = g_dbus_message_get_message_type(msg);
    if (!monitoring) {
        if (type == G_DBUS_MESSAGE_TYPE_METHOD_RETURN)
            monitoring = true;
        return msg;
    }

    auto *self = static_cast<Daemon *>(data);
    const char *iface = g_dbus_message_get_interface(msg);
    const char *member = g_dbus_message_get_member(msg);
    const char *path = g_dbus_message_get_path(msg);
    const char *sender = g_dbus_message_get_sender(msg);
    GVariant *body = g_dbus_message_get_body(msg);
    const std::string ifc = iface ? iface : "", mem = member ? member : "";

    BusEvent ev{};
    bool wanted = false;
    ev.sender = sender ? sender : "";
    ev.path = path ? path : "";
    ev.serial = g_dbus_message_get_serial(msg);

    if (type == G_DBUS_MESSAGE_TYPE_METHOD_RETURN || type == G_DBUS_MESSAGE_TYPE_ERROR) {
        const char *destination = g_dbus_message_get_destination(msg);
        ev.kind = BusEvent::Kind::Reply;
        ev.destination = destination ? destination : "";
        ev.serial = g_dbus_message_get_reply_serial(msg);
        wanted = true;
    } else if (type == G_DBUS_MESSAGE_TYPE_METHOD_CALL && ifc == "org.freedesktop.portal.ScreenCast") {
        if (mem == "SelectSources" && body && g_variant_is_of_type(body, G_VARIANT_TYPE("(oa{sv})"))) {
            const char *session = nullptr;
            g_autoptr(GVariant) options = nullptr;
            g_variant_get(body, "(&o@a{sv})", &session, &options);
            ev.kind = BusEvent::Kind::AppSelect;
            ev.session = session;
            ev.token = lookup_string(options, "restore_token");
            ev.persist_mode = lookup_u32(options, "persist_mode");
            ev.types = lookup_u32(options, "types");
            wanted = true;
        } else if (mem == "Start" && body && g_variant_is_of_type(body, G_VARIANT_TYPE("(osa{sv})"))) {
            const char *session = nullptr, *parent = nullptr;
            g_autoptr(GVariant) options = nullptr;
            g_variant_get(body, "(&o&s@a{sv})", &session, &parent, &options);
            ev.kind = BusEvent::Kind::AppStart;
            ev.session = session;
            ev.handle_token = lookup_string(options, "handle_token");
            wanted = true;
        }
    } else if (type == G_DBUS_MESSAGE_TYPE_METHOD_CALL && ifc == "org.freedesktop.impl.portal.ScreenCast") {
        if (mem == "SelectSources" && body && g_variant_is_of_type(body, G_VARIANT_TYPE("(oosa{sv})"))) {
            const char *handle = nullptr, *session = nullptr;
            g_variant_get(body, "(&o&o&s@a{sv})", &handle, &session, nullptr, nullptr);
            ev.kind = BusEvent::Kind::ImplSelect;
            ev.session = session;
            wanted = true;
        }
    } else if (type == G_DBUS_MESSAGE_TYPE_SIGNAL && ifc == "org.freedesktop.portal.Request" && mem == "Response") {
        if (body && g_variant_is_of_type(body, G_VARIANT_TYPE("(ua{sv})"))) {
            g_autoptr(GVariant) results = nullptr;
            g_variant_get(body, "(u@a{sv})", &ev.response, &results);
            ev.kind = BusEvent::Kind::Response;
            ev.token = lookup_string(results, "restore_token");
            wanted = true;
        }
    } else if (ifc == "org.freedesktop.portal.Session" && (mem == "Close" || mem == "Closed")) {
        ev.kind = BusEvent::Kind::SessionClosed;
        wanted = true;
    }

    if (wanted)
        g_main_context_invoke_full(
            nullptr, G_PRIORITY_DEFAULT,
            +[](gpointer p) -> gboolean {
                auto *inv = static_cast<Invocation *>(p);
                inv->self->handle_bus_event(inv->event);
                return G_SOURCE_REMOVE;
            },
            new Invocation{self, std::move(ev)}, +[](gpointer p) { delete static_cast<Invocation *>(p); });
    g_object_unref(msg);
    return nullptr;
}

void Daemon::handle_bus_event(const BusEvent &ev)
{
    switch (ev.kind) {
    case BusEvent::Kind::AppSelect: {
        if (sessions_.size() > 64)
            std::erase_if(sessions_, [&](const auto &entry) { return !process_alive(entry.second.pid); });
        Session &s = sessions_[ev.session];
        s.handle = ev.session;
        s.sender = ev.sender;
        s.pid = pid_of_sender(ev.sender);
        s.exe = exe_of_pid(s.pid);
        s.app = basename_of(s.exe);
        s.token = ev.token;
        s.persist_mode = ev.persist_mode;
        s.types = ev.types;
        last_select_ = ev.session;
        last_select_ms_ = now_ms();
        break;
    }
    case BusEvent::Kind::ImplSelect:
        inflight_.push_back({ev.sender, ev.serial, ev.session});
        break;
    case BusEvent::Kind::Reply:
        std::erase_if(inflight_, [&](const Inflight &i) { return i.frontend == ev.destination && i.serial == ev.serial; });
        break;
    case BusEvent::Kind::AppStart:
        if (!ev.handle_token.empty())
            start_requests_[request_path(ev.sender, ev.handle_token)] = ev.session;
        break;
    case BusEvent::Kind::Response: {
        const auto request = start_requests_.find(ev.path);
        if (request == start_requests_.end())
            break;
        const auto found = sessions_.find(request->second);
        start_requests_.erase(request);
        if (found == sessions_.end() || ev.response != 0)
            break;
        Session &s = found->second;
        s.started = true;
        // Without a binding the picker was not asked: xdph restored the share from the token on its own.
        Binding *b = s.binding.empty() ? db.by_token(s.app, s.token) : db.by_id(s.binding);
        if (!b)
            break;
        if (!ev.token.empty())
            b->token = ev.token;
        b->last_used = g_get_real_time() / G_USEC_PER_SEC;
        std::uint64_t address = s.address;
        if (!address && b->rule.kind == "window") {
            auto windows = hypr_clients();
            for (auto &w : windows)
                w.handle = 1;
            if (const WindowInfo *w = best_match(b->rule, windows, last_address_[b->id]))
                address = w->address;
        }
        active_[b->id] = {s.pid, address, s.handle};
        if (address)
            last_address_[b->id] = address;
        waiting_.erase(b->id);
        db.save();
        break;
    }
    case BusEvent::Kind::SessionClosed:
        std::erase_if(active_, [&](const auto &entry) { return entry.second.session == ev.path; });
        std::erase_if(inflight_, [&](const Inflight &i) { return i.session == ev.path; });
        sessions_.erase(ev.path);
        break;
    }
}

Session *Daemon::current_session()
{
    std::string handle;
    // xdph handles one SelectSources at a time and runs the picker inside it: the oldest call that has no
    // reply yet is the one this picker belongs to.
    if (!inflight_.empty())
        handle = inflight_.front().session;
    else if (now_ms() - last_select_ms_ < 3000)
        handle = last_select_;
    const auto it = sessions_.find(handle);
    return it == sessions_.end() ? nullptr : &it->second;
}

// ---------------------------------------------------------------------------------------------------
// Decisions

std::vector<WindowInfo> Daemon::enrich(const json &windows) const
{
    std::vector<WindowInfo> out;
    if (!windows.is_array())
        return out;
    const auto known = hypr_clients();
    for (const auto &j : windows) {
        if (!j.is_object())
            continue;
        WindowInfo w;
        w.handle = j.value("handle", std::uint64_t{0});
        w.address = j.value("address", std::uint64_t{0});
        w.cls = j.value("class", "");
        w.title = j.value("title", "");
        const auto it = std::find_if(known.begin(), known.end(),
                                     [&](const WindowInfo &k) { return w.address && k.address == w.address; });
        if (it != known.end()) {
            // Hyprland's own strings: xdph replaces some characters in the list it passes.
            const auto handle = w.handle;
            w = *it;
            w.handle = handle;
        }
        out.push_back(std::move(w));
    }
    return out;
}

json Daemon::decide(const json &msg, PickState &state)
{
    state = {};
    if (hypr_dir_.empty() && msg.contains("his") && msg["his"].is_string())
        hypr_dir_ = hypr::instance_dir(msg["his"].get<std::string>());
    state.windows = enrich(msg.value("windows", json::array()));
    std::vector<std::string> outputs;
    for (const auto &o : msg.value("outputs", json::array()))
        if (o.is_string())
            outputs.push_back(o.get<std::string>());
    for (const auto &w : msg.value("workspaces", json::array()))
        if (w.is_object() && w.value("id", std::uint64_t{0}))
            state.workspaces.push_back({w.value("id", std::uint64_t{0}), w.value("name", ""), {}});

    const auto ask = [&](const std::string &app, AppPolicy::Mode mode, const std::string &missing) {
        json reply{{"action", "ask"}, {"app", app}, {"mode", mode == AppPolicy::Mode::Remember ? "remember" : "ask"}};
        if (!missing.empty())
            reply["missing"] = missing;
        const auto last = db.last.find(app);
        if (last != db.last.end()) {
            const json suggestion = resolve(last->second, state, outputs, 0, nullptr);
            if (!suggestion.is_null())
                reply["suggest"] = suggestion;
        }
        return reply;
    };

    Session *s = current_session();
    if (!s)
        return ask("", AppPolicy::Mode::Ask, "");
    state.session = s->handle;
    state.app = s->app;
    state.pid = s->pid;
    const AppPolicy policy = config.policy_for(s->app);
    state.mode = effective_mode(policy, s->persist_mode);
    const std::int64_t now = now_ms();

    if (state.mode == AppPolicy::Mode::Remember) {
        Binding *b = db.by_token(s->app, s->token);
        if (const auto reload = reloads_.find(s->pid); !b && reload != reloads_.end()) {
            // The app was told that the window is back and asks again, without the token it reset.
            if (s->token.empty() && reload->second.expires_ms >= now)
                b = db.by_id(reload->second.binding);
            reloads_.erase(reload);
        }
        if (!b)
            return ask(s->app, state.mode, ""); // a new source
        state.binding = b->id;
        // The source asks again: whatever it shared before is over.
        active_.erase(b->id);
        std::uint64_t address = 0;
        json selection = resolve(b->rule, state, outputs, last_address_[b->id], &address);
        if (!selection.is_null()) {
            s->binding = b->id;
            s->address = address;
            if (address)
                last_address_[b->id] = address;
            b->last_used = g_get_real_time() / G_USEC_PER_SEC;
            waiting_.erase(b->id);
            db.save();
            selection["action"] = "select";
            return selection;
        }
        if (policy.wait_when_missing) {
            waiting_[b->id] = s->pid;
            return {{"action", "none"}, {"waiting", describe(b->rule)}};
        }
        return ask(s->app, state.mode, describe(b->rule));
    }

    const auto answer = answers_.find(s->pid);
    if (answer != answers_.end() && now - answer->second.time_ms <= std::int64_t{policy.reuse_seconds} * 1000) {
        // The same app again right after an answer (Discord asks for screens and windows separately).
        if (answer->second.cancelled)
            return {{"action", "none"}};
        std::uint64_t address = 0;
        json selection = resolve(answer->second.rule, state, outputs, answer->second.address, &address);
        const bool same_window = answer->second.rule.kind != "window" || address == answer->second.address;
        if (!selection.is_null() && same_window) {
            s->address = address;
            selection["action"] = "select";
            return selection;
        }
    }
    return ask(s->app, state.mode, "");
}

void Daemon::chosen(const json &msg, const PickState &state)
{
    Rule rule;
    std::uint64_t address = 0;
    const std::string kind = msg.value("kind", "");
    if (kind == "window") {
        const auto handle = msg.value("handle", std::uint64_t{0});
        const auto it = std::find_if(state.windows.begin(), state.windows.end(),
                                     [&](const WindowInfo &w) { return w.handle == handle; });
        if (it == state.windows.end())
            return;
        rule = rule_from_window(*it);
        address = it->address;
    } else if (kind == "workspace") {
        const auto id = msg.value("id", std::uint64_t{0});
        const auto it = std::find_if(state.workspaces.begin(), state.workspaces.end(),
                                     [&](const Workspace &w) { return w.id == id; });
        if (it == state.workspaces.end())
            return;
        rule.kind = kind;
        rule.workspace = it->name;
    } else if (kind == "screen" || kind == "region") {
        rule.kind = kind;
        rule.output = msg.value("output", "");
        rule.x = msg.value("x", 0);
        rule.y = msg.value("y", 0);
        rule.w = msg.value("w", 0);
        rule.h = msg.value("h", 0);
    } else {
        return;
    }

    if (!state.app.empty())
        db.last[state.app] = rule;
    const auto found = sessions_.find(state.session);
    Session *s = found == sessions_.end() ? nullptr : &found->second;
    if (state.mode == AppPolicy::Mode::Remember && s) {
        Binding *b = state.binding.empty() ? nullptr : db.by_id(state.binding);
        if (!b)
            b = &db.add(state.app, rule);
        b->rule = rule;
        b->last_used = g_get_real_time() / G_USEC_PER_SEC;
        if (b->token.empty())
            b->token = s->token;
        s->binding = b->id;
        s->address = address;
        if (address)
            last_address_[b->id] = address;
        waiting_.erase(b->id);
    } else if (state.pid) {
        answers_[state.pid] = {now_ms(), false, rule, address};
        if (s)
            s->address = address;
    }
    db.save();
}

void Daemon::cancelled(const PickState &state)
{
    if (state.mode == AppPolicy::Mode::Ask && state.pid)
        answers_[state.pid] = {now_ms(), true, {}, 0};
}

// ---------------------------------------------------------------------------------------------------
// Windows that come and go

void Daemon::window_closed(std::uint64_t address)
{
    for (auto it = active_.begin(); it != active_.end();) {
        if (it->second.address == address) {
            if (process_alive(it->second.pid))
                waiting_[it->first] = it->second.pid;
            it = active_.erase(it);
        } else {
            ++it;
        }
    }
}

void Daemon::workspace_destroyed(const std::string &name)
{
    for (auto it = active_.begin(); it != active_.end();) {
        const Binding *b = db.by_id(it->first);
        if (b && b->rule.kind == "workspace" && b->rule.workspace == name) {
            if (process_alive(it->second.pid))
                waiting_[it->first] = it->second.pid;
            it = active_.erase(it);
        } else {
            ++it;
        }
    }
}

void Daemon::evaluate_waiting(const std::vector<WindowInfo> &current, const std::vector<std::string> &workspaces)
{
    auto windows = current;
    for (auto &w : windows)
        w.handle = 1; // every open window counts here, shareable or not
    for (auto it = waiting_.begin(); it != waiting_.end();) {
        const Binding *b = db.by_id(it->first);
        if (!b || !process_alive(it->second)) {
            it = waiting_.erase(it);
            continue;
        }
        std::string what;
        if (b->rule.kind == "workspace") {
            if (std::find(workspaces.begin(), workspaces.end(), b->rule.workspace) != workspaces.end())
                what = "workspace " + b->rule.workspace;
        } else if (const WindowInfo *w = best_match(b->rule, windows, last_address_[b->id])) {
            what = w->title.empty() ? w->cls : w->title;
        }
        if (what.empty()) {
            ++it;
            continue;
        }
        reloads_[it->second] = {b->id, now_ms() + kReloadWindowMs};
        notify(b->app + ": " + what + " is open again",
               "Reload the capture source in " + b->app + " and it is picked without asking.");
        it = waiting_.erase(it);
    }
}

void Daemon::schedule_waiting_check()
{
    if (waiting_.empty() || waiting_check_)
        return;
    // A new window gets its final class and title a moment after it is mapped.
    waiting_check_ = g_timeout_add(
        700,
        +[](gpointer data) -> gboolean {
            auto *self = static_cast<Daemon *>(data);
            self->waiting_check_ = 0;
            self->evaluate_waiting(self->hypr_clients(), self->hypr_workspaces());
            return G_SOURCE_REMOVE;
        },
        this);
}

void Daemon::connect_hyprland()
{
    const auto retry = [this](guint seconds) {
        if (!hypr_retry_)
            hypr_retry_ = g_timeout_add_seconds(
                seconds,
                +[](gpointer data) -> gboolean {
                    auto *self = static_cast<Daemon *>(data);
                    self->hypr_retry_ = 0;
                    self->connect_hyprland();
                    return G_SOURCE_REMOVE;
                },
                this);
    };
    g_clear_object(&hypr_in_);
    g_clear_object(&hypr_events_);
    hypr_dir_ = hypr::instance_dir();
    if (hypr_dir_.empty())
        return retry(30);
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new((hypr_dir_ + "/.socket2.sock").c_str());
    hypr_events_ = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(addr), nullptr, nullptr);
    if (!hypr_events_)
        return retry(30);
    hypr_in_ = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(hypr_events_)));
    g_data_input_stream_read_line_async(hypr_in_, G_PRIORITY_DEFAULT, nullptr, on_hypr_line, this);
}

void Daemon::on_hypr_line(GObject *source, GAsyncResult *res, gpointer data)
{
    auto *self = static_cast<Daemon *>(data);
    g_autofree char *line = g_data_input_stream_read_line_finish(G_DATA_INPUT_STREAM(source), res, nullptr, nullptr);
    if (G_DATA_INPUT_STREAM(source) != self->hypr_in_)
        return;
    if (!line) {
        // Hyprland went away; a new instance has another socket.
        g_clear_object(&self->hypr_in_);
        g_clear_object(&self->hypr_events_);
        self->hypr_dir_.clear();
        if (!self->hypr_retry_)
            self->hypr_retry_ = g_timeout_add_seconds(
                5,
                +[](gpointer d) -> gboolean {
                    auto *s = static_cast<Daemon *>(d);
                    s->hypr_retry_ = 0;
                    s->connect_hyprland();
                    return G_SOURCE_REMOVE;
                },
                self);
        return;
    }
    const std::string event = line;
    if (event.rfind("closewindow>>", 0) == 0)
        self->window_closed(std::strtoull(event.c_str() + 13, nullptr, 16));
    else if (event.rfind("destroyworkspace>>", 0) == 0)
        self->workspace_destroyed(event.substr(18));
    else if (event.rfind("openwindow>>", 0) == 0 || event.rfind("windowtitle", 0) == 0 ||
             event.rfind("createworkspace>>", 0) == 0 || event.rfind("renameworkspace>>", 0) == 0)
        self->schedule_waiting_check();
    g_data_input_stream_read_line_async(self->hypr_in_, G_PRIORITY_DEFAULT, nullptr, on_hypr_line, self);
}

// ---------------------------------------------------------------------------------------------------
// The socket the picker and the command line talk to

gboolean Daemon::on_incoming(GSocketService *, GSocketConnection *connection, GObject *, gpointer data)
{
    auto conn = std::make_shared<Conn>();
    conn->self = static_cast<Daemon *>(data);
    conn->connection = G_SOCKET_CONNECTION(g_object_ref(connection));
    conn->in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection)));
    g_data_input_stream_read_line_async(conn->in, G_PRIORITY_DEFAULT, nullptr, on_line,
                                        new std::shared_ptr<Conn>(conn));
    return TRUE;
}

void Daemon::on_line(GObject *source, GAsyncResult *res, gpointer data)
{
    std::unique_ptr<std::shared_ptr<Conn>> holder(static_cast<std::shared_ptr<Conn> *>(data));
    const std::shared_ptr<Conn> conn = *holder;
    g_autofree char *line = g_data_input_stream_read_line_finish(G_DATA_INPUT_STREAM(source), res, nullptr, nullptr);
    if (!line)
        return; // closed: the last reference to the connection goes with `holder`
    const json msg = json::parse(line, nullptr, false);
    if (msg.is_object())
        conn->self->handle_message(conn, msg);
    g_data_input_stream_read_line_async(conn->in, G_PRIORITY_DEFAULT, nullptr, on_line, holder.release());
}

void Daemon::reply(const std::shared_ptr<Conn> &conn, const json &j)
{
    const std::string text = j.dump() + "\n";
    g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(conn->connection)), text.data(), text.size(),
                              nullptr, nullptr, nullptr);
}

void Daemon::handle_message(const std::shared_ptr<Conn> &conn, const json &msg)
{
    const std::string op = msg.value("op", "");
    if (op == "pick") {
        struct Pending {
            std::shared_ptr<Conn> conn;
            json msg;
        };
        // Let the bus monitor deliver what is still on its way before looking up who asks.
        g_timeout_add_full(
            G_PRIORITY_DEFAULT, kSettleMs,
            +[](gpointer data) -> gboolean {
                auto *p = static_cast<Pending *>(data);
                reply(p->conn, p->conn->self->decide(p->msg, p->conn->state));
                return G_SOURCE_REMOVE;
            },
            new Pending{conn, msg}, +[](gpointer data) { delete static_cast<Pending *>(data); });
    } else if (op == "chosen") {
        chosen(msg, conn->state);
    } else if (op == "cancelled") {
        cancelled(conn->state);
    } else if (op == "status") {
        reply(conn, status());
    } else if (op == "forget") {
        const bool removed = db.remove(msg.value("id", ""));
        if (removed)
            db.save();
        reply(conn, {{"ok", removed}});
    } else {
        reply(conn, {{"error", "unknown op"}});
    }
}

json Daemon::status() const
{
    json j;
    j["sessions"] = json::array();
    for (const auto &[handle, s] : sessions_)
        j["sessions"].push_back({{"app", s.app},
                                 {"pid", s.pid},
                                 {"persist_mode", s.persist_mode},
                                 {"has_token", !s.token.empty()},
                                 {"binding", s.binding},
                                 {"started", s.started}});
    j["bindings"] = json::array();
    for (const auto &b : db.bindings) {
        std::string state = "idle";
        if (active_.count(b.id))
            state = "sharing";
        else if (waiting_.count(b.id))
            state = "waiting";
        j["bindings"].push_back(
            {{"id", b.id}, {"app", b.app}, {"target", describe(b.rule)}, {"state", state}, {"last_used", b.last_used}});
    }
    j["in_flight"] = inflight_.size();
    j["hyprland"] = !hypr_dir_.empty();
    return j;
}

} // namespace bs
