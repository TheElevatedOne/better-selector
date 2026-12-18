// Unit tests of the matching, the stored state and the daemon's decisions. The daemon is driven with the
// bus events it would see and with injected process and window information; nothing here touches the
// session bus, Hyprland or the user's files.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "daemon.hpp"
#include "hypr.hpp"
#include "model.hpp"
#include "picker.hpp"

using nlohmann::json;
namespace fs = std::filesystem;

static int failures = 0;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);                              \
            ++failures;                                                                                                \
        }                                                                                                              \
    } while (0)

namespace {

bs::WindowInfo window(std::uint64_t handle, std::uint64_t address, const char *cls, const char *title, const char *exe,
                      int pid, int focus = -1)
{
    bs::WindowInfo w;
    w.handle = handle;
    w.address = address;
    w.cls = w.initial_class = cls;
    w.title = w.initial_title = title;
    w.exe = exe;
    w.pid = pid;
    w.focus = focus;
    return w;
}

void test_matching()
{
    const auto kitty = window(1, 0x10, "kitty", "~/projects — nvim", "/usr/bin/kitty", 100);
    const bs::Rule rule = bs::rule_from_window(kitty);

    CHECK(bs::score(rule, window(2, 0x20, "firefox", "~/projects — nvim", "/usr/lib/firefox/firefox", 5)) == 0);
    // Another window of the same program fits, the one with the same title fits better.
    const auto other = window(3, 0x30, "kitty", "htop", "/usr/bin/kitty", 101);
    const auto same = window(4, 0x40, "kitty", "~/projects — nvim", "/usr/bin/kitty", 102);
    CHECK(bs::score(rule, other) > 0);
    CHECK(bs::score(rule, same) > bs::score(rule, other));
    // The very window it was bound to wins over a twin.
    CHECK(bs::score(rule, other, 0x30) > bs::score(rule, same, 0x30));
    // A renamed class with the same program still fits (Electron apps that change their class).
    CHECK(bs::score(rule, window(5, 0x50, "kitty-float", "x", "/usr/bin/kitty", 103)) > 0);

    std::vector<bs::WindowInfo> list{other, same};
    CHECK(bs::best_match(rule, list)->handle == 4);
    // Equal candidates: the one focused more recently.
    std::vector<bs::WindowInfo> twins{window(6, 0x60, "kitty", "a", "/usr/bin/kitty", 1, 3),
                                      window(7, 0x70, "kitty", "a", "/usr/bin/kitty", 2, 1)};
    bs::Rule plain = bs::rule_from_window(twins[0]);
    CHECK(bs::best_match(plain, twins)->handle == 7);
    // Windows xdph did not offer (handle 0) cannot be picked.
    std::vector<bs::WindowInfo> hidden{window(0, 0x80, "kitty", "a", "/usr/bin/kitty", 1)};
    CHECK(bs::best_match(plain, hidden) == nullptr);

    CHECK(bs::request_path(":1.42", "obs7") == "/org/freedesktop/portal/desktop/request/1_42/obs7");
}

void test_state_files(const fs::path &dir)
{
    const std::string path = (dir / "nested" / "state.json").string();
    {
        bs::Database db(path);
        CHECK(db.bindings.empty());
        bs::Rule rule;
        rule.kind = "region";
        rule.output = "DP-1";
        rule.x = 10, rule.y = 20, rule.w = 300, rule.h = 200;
        auto &b = db.add("obs", rule);
        b.token = "tok";
        db.last["discord"] = bs::rule_from_window(window(1, 1, "firefox", "t", "/usr/bin/firefox", 1));
        CHECK(db.save());
    }
    {
        bs::Database db(path);
        CHECK(db.bindings.size() == 1);
        CHECK(db.by_token("obs", "tok") != nullptr);
        CHECK(db.by_token("other", "tok") == nullptr);
        CHECK(db.by_token("obs", "") == nullptr);
        CHECK(db.bindings[0].rule.kind == "region" && db.bindings[0].rule.w == 300);
        CHECK(db.last["discord"].cls == "firefox");
        db.bindings[0].last_used = 1000;
        CHECK(db.prune(30, 1000 + 31 * 86400) == 1);
    }
    {
        std::ofstream(path) << "{ not json";
        bs::Database db(path);
        CHECK(db.bindings.empty());
    }

    const std::string config = (dir / "config.ini").string();
    std::ofstream(config) << "[defaults]\nreuse_seconds=5\n[app:Discord]\nmode=ask\nreuse_seconds=40\n"
                             "[app:obs]\nmode=remember\nwhen_missing=ask\n";
    bs::Config cfg(config);
    CHECK(cfg.policy_for("Discord").reuse_seconds == 40);
    CHECK(cfg.policy_for("firefox").reuse_seconds == 5);
    CHECK(cfg.policy_for("obs").mode == bs::AppPolicy::Mode::Remember);
    CHECK(!cfg.policy_for("obs").wait_when_missing);
    CHECK(bs::effective_mode(cfg.policy_for("firefox"), 2) == bs::AppPolicy::Mode::Remember);
    CHECK(bs::effective_mode(cfg.policy_for("firefox"), 0) == bs::AppPolicy::Mode::Ask);
    CHECK(bs::effective_mode(cfg.policy_for("Discord"), 2) == bs::AppPolicy::Mode::Ask);

    const auto clients = bs::hypr::parse_clients(
        R"([{"address":"0x55d0","mapped":true,"class":"kitty","title":"t","initialClass":"kitty",
             "initialTitle":"kitty","pid":42,"focusHistoryID":2},
            {"address":"0x55d1","mapped":false,"class":"ghost","title":"","pid":1}])");
    CHECK(clients.size() == 1 && clients[0].address == 0x55d0 && clients[0].pid == 42 && clients[0].focus == 2);
    CHECK(bs::hypr::parse_clients("nonsense").empty());
}

// The daemon with a fake world around it.
struct World {
    bs::Daemon daemon;
    std::vector<bs::WindowInfo> open;
    std::int64_t clock = 1'000'000;
    std::vector<std::string> notices;
    std::uint32_t serial = 100;

    World()
    {
        daemon.pid_of_sender = [](const std::string &sender) { return sender == ":1.50" ? 500 : 600; };
        daemon.exe_of_pid = [](int pid) { return pid == 500 ? std::string("/usr/bin/obs") : "/opt/discord/Discord"; };
        daemon.process_alive = [](int) { return true; };
        daemon.notify = [this](const std::string &summary, const std::string &) { notices.push_back(summary); };
        daemon.now_ms = [this] { return clock; };
        daemon.hypr_clients = [this] { return open; };
    }

    // An application calls SelectSources and the portal passes it on to xdph. Returns the serial of the
    // backend call, which stays without a reply until `answered` is called.
    std::uint32_t select(const std::string &session, const std::string &sender, std::uint32_t persist,
                         const std::string &token)
    {
        bs::BusEvent app{};
        app.kind = bs::BusEvent::Kind::AppSelect;
        app.session = session;
        app.sender = sender;
        app.persist_mode = persist;
        app.token = token;
        daemon.handle_bus_event(app);
        bs::BusEvent impl{};
        impl.kind = bs::BusEvent::Kind::ImplSelect;
        impl.session = session;
        impl.sender = ":1.9";
        impl.serial = ++serial;
        daemon.handle_bus_event(impl);
        return serial;
    }

    void answered(std::uint32_t call)
    {
        bs::BusEvent reply{};
        reply.kind = bs::BusEvent::Kind::Reply;
        reply.destination = ":1.9";
        reply.serial = call;
        daemon.handle_bus_event(reply);
    }

    // Start succeeds and the portal hands out `token`.
    void started(const std::string &session, const std::string &sender, const std::string &token)
    {
        bs::BusEvent start{};
        start.kind = bs::BusEvent::Kind::AppStart;
        start.session = session;
        start.sender = sender;
        start.handle_token = "h" + std::to_string(++serial);
        daemon.handle_bus_event(start);
        bs::BusEvent response{};
        response.kind = bs::BusEvent::Kind::Response;
        response.path = bs::request_path(sender, start.handle_token);
        response.response = 0;
        response.token = token;
        daemon.handle_bus_event(response);
    }

    // The picker's message with the windows that are open now.
    json pick() const
    {
        json windows = json::array();
        for (const auto &w : open)
            windows.push_back({{"handle", w.handle}, {"class", w.cls}, {"title", w.title}, {"address", w.address}});
        return {{"op", "pick"}, {"windows", windows}, {"outputs", {"DP-1"}}};
    }
};

void test_remembered_source()
{
    World w;
    const auto kitty = window(11, 0xA1, "kitty", "logs", "/usr/bin/kitty", 70);
    const auto firefox = window(12, 0xA2, "firefox", "News", "/usr/lib/firefox/firefox", 71);
    w.open = {kitty, firefox};

    // A new OBS source: asked once, remembered.
    auto call = w.select("/s/1", ":1.50", 2, "");
    bs::PickState state;
    json reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "ask" && reply["mode"] == "remember" && reply["app"] == "obs");
    w.daemon.chosen({{"op", "chosen"}, {"kind", "window"}, {"handle", 11}}, state);
    w.answered(call);
    w.started("/s/1", ":1.50", "TOKEN-1");
    CHECK(w.daemon.db.bindings.size() == 1);
    CHECK(w.daemon.db.bindings[0].token == "TOKEN-1" && w.daemon.db.bindings[0].rule.cls == "kitty");
    CHECK(w.daemon.status()["bindings"][0]["state"] == "sharing");

    // OBS restarts while kitty has a new handle and address: picked without asking, token follows.
    w.open = {window(31, 0xB1, "kitty", "logs", "/usr/bin/kitty", 80), firefox};
    call = w.select("/s/2", ":1.50", 2, "TOKEN-1");
    reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "select" && reply["kind"] == "window" && reply["handle"] == 31);
    w.answered(call);
    w.started("/s/2", ":1.50", "TOKEN-2");
    CHECK(w.daemon.db.bindings[0].token == "TOKEN-2");

    // The window is closed: the share ends and the source waits for it.
    w.daemon.window_closed(0xB1);
    CHECK(w.daemon.status()["bindings"][0]["state"] == "waiting");
    w.open = {firefox};
    w.daemon.evaluate_waiting(w.open);
    CHECK(w.notices.empty());

    // OBS asks while it is closed: no dialog, no selection, the binding stays.
    call = w.select("/s/3", ":1.50", 2, "TOKEN-2");
    reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "none");
    w.answered(call);
    CHECK(w.daemon.db.bindings.size() == 1);

    // It opens again: the user is told, and the reload (which sends no token) gets it without a dialog.
    w.open = {firefox, window(41, 0xC1, "kitty", "logs", "/usr/bin/kitty", 90)};
    w.daemon.evaluate_waiting(w.open);
    CHECK(w.notices.size() == 1);
    call = w.select("/s/4", ":1.50", 2, "");
    reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "select" && reply["handle"] == 41);
    w.answered(call);
    w.started("/s/4", ":1.50", "TOKEN-3");
    CHECK(w.daemon.db.bindings.size() == 1 && w.daemon.db.bindings[0].token == "TOKEN-3");

    // A second new source is asked again and gets its own binding.
    call = w.select("/s/5", ":1.50", 2, "");
    reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "ask");
    CHECK(reply["suggest"]["handle"] == 41); // what OBS got the last time is preselected
    w.daemon.chosen({{"op", "chosen"}, {"kind", "screen"}, {"output", "DP-1"}}, state);
    w.answered(call);
    w.started("/s/5", ":1.50", "TOKEN-S");
    CHECK(w.daemon.db.bindings.size() == 2);
    call = w.select("/s/6", ":1.50", 2, "TOKEN-S");
    reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "select" && reply["kind"] == "screen" && reply["output"] == "DP-1");
    w.answered(call);
}

void test_workspaces()
{
    // Names may hold the delimiters and newlines: the lengths decide.
    const auto v3 = bs::parse_workspace_list("7[HN>]1:1[HM>]1:4:DP-1[HE>]"
                                             "9[HN>]10:a[HE>]\nb:c[HM>]2:4:DP-18:HDMI-A-1[HE>]"
                                             "12[HN>]5:games[HM>]0:[HE>]");
    CHECK(v3.size() == 3);
    if (v3.size() == 3) {
        CHECK(v3[0].id == 7 && v3[0].name == "1" && v3[0].outputs == std::vector<std::string>{"DP-1"});
        CHECK(v3[1].id == 9 && v3[1].name == "a[HE>]\nb:c");
        CHECK(v3[1].outputs.size() == 2 && v3[1].outputs[1] == "HDMI-A-1");
        CHECK(v3[2].id == 12 && v3[2].name == "games" && v3[2].outputs.empty());
    }
    CHECK(bs::parse_workspace_list("").empty());
    CHECK(bs::parse_workspace_list("7[HN>]5:1[HM>]0:[HE>]").empty()); // a length past the end
    const auto v2 = bs::parse_workspace_list_v2("1:1:7;5:a:b;c:9;");
    CHECK(v2.size() == 2 && v2[1].name == "a:b;c" && v2[1].id == 9);
    bs::Selection s;
    s.kind = bs::Selection::Kind::Workspace;
    s.workspace = 9;
    s.allow_restore = true;
    CHECK(bs::format_selection(s) == "[SELECTION]r/workspace-id:9");

    // The wlr portal takes a screen or a window, named by its toplevel identifier.
    const std::vector<bs::Toplevel> toplevels{{1, "kitty", "logs", 0, "abc123"}, {2, "firefox", "News", 0, "def456"}};
    CHECK(bs::format_selection_wlr(s, toplevels).empty());
    s.kind = bs::Selection::Kind::Window;
    s.window = 2;
    CHECK(bs::format_selection_wlr(s, toplevels) == "Window: def456");
    s.window = 5;
    CHECK(bs::format_selection_wlr(s, toplevels).empty());
    s.kind = bs::Selection::Kind::Screen;
    s.output = "DP-1";
    CHECK(bs::format_selection_wlr(s, toplevels) == "Monitor: DP-1");
    CHECK(bs::hypr::parse_workspaces(R"([{"id":1,"name":"1"},{"id":-98,"name":"special:magic"}])") ==
          (std::vector<std::string>{"1", "special:magic"}));

    // An OBS source bound to a workspace: found by its name, whatever id xdph gives it.
    World w;
    json pick = w.pick();
    pick["workspaces"] = {{{"id", 7}, {"name", "1"}}, {{"id", 12}, {"name", "games"}}};
    auto call = w.select("/s/1", ":1.50", 2, "");
    bs::PickState state;
    json reply = w.daemon.decide(pick, state);
    CHECK(reply["action"] == "ask");
    w.daemon.chosen({{"op", "chosen"}, {"kind", "workspace"}, {"id", 12}}, state);
    w.answered(call);
    w.started("/s/1", ":1.50", "TOKEN-W");
    CHECK(w.daemon.db.bindings.size() == 1 && w.daemon.db.bindings[0].rule.kind == "workspace" &&
          w.daemon.db.bindings[0].rule.workspace == "games");

    pick["workspaces"] = {{{"id", 3}, {"name", "games"}}};
    call = w.select("/s/2", ":1.50", 2, "TOKEN-W");
    reply = w.daemon.decide(pick, state);
    CHECK(reply["action"] == "select" && reply["kind"] == "workspace" && reply["id"] == 3);
    w.answered(call);
    w.started("/s/2", ":1.50", "TOKEN-W");

    // Hyprland drops the empty workspace: the source waits and is told when it is back.
    w.daemon.workspace_destroyed("games");
    CHECK(w.daemon.status()["bindings"][0]["state"] == "waiting");
    pick["workspaces"] = json::array();
    call = w.select("/s/3", ":1.50", 2, "TOKEN-W");
    reply = w.daemon.decide(pick, state);
    CHECK(reply["action"] == "none");
    w.answered(call);
    w.daemon.evaluate_waiting({}, {"1"});
    CHECK(w.notices.empty());
    w.daemon.evaluate_waiting({}, {"1", "games"});
    CHECK(w.notices.size() == 1);

    // The database keeps the name.
    bs::Database db(bs::state_path());
    CHECK(db.bindings.size() == 1 && db.bindings[0].rule.workspace == "games");
}

void test_asking_app()
{
    World w;
    const auto firefox = window(21, 0xD1, "firefox", "News", "/usr/lib/firefox/firefox", 71);
    w.open = {firefox, window(22, 0xD2, "kitty", "logs", "/usr/bin/kitty", 70)};

    // Discord asks twice for one share (screens, then windows): one dialog.
    auto call = w.select("/d/1", ":1.60", 0, "");
    bs::PickState state;
    json reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "ask" && reply["mode"] == "ask" && reply["app"] == "Discord");
    w.daemon.chosen({{"op", "chosen"}, {"kind", "window"}, {"handle", 21}}, state);
    w.answered(call);
    w.clock += 400;
    call = w.select("/d/2", ":1.60", 0, "");
    reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "select" && reply["handle"] == 21);
    w.answered(call);
    CHECK(w.daemon.db.bindings.empty()); // nothing is kept for an app that is asked

    // A new share later is asked again, with the last choice preselected.
    w.clock += 60'000;
    call = w.select("/d/3", ":1.60", 0, "");
    reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "ask" && reply["suggest"]["handle"] == 21);
    // Cancelled: the second question of the same burst is declined too.
    w.daemon.cancelled(state);
    w.answered(call);
    w.clock += 300;
    call = w.select("/d/4", ":1.60", 0, "");
    reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "none");
    w.answered(call);

    // The chosen window is gone before the second question: ask instead of sharing its twin.
    w.clock += 60'000;
    call = w.select("/d/5", ":1.60", 0, "");
    reply = w.daemon.decide(w.pick(), state);
    w.daemon.chosen({{"op", "chosen"}, {"kind", "window"}, {"handle", 21}}, state);
    w.answered(call);
    w.open = {window(23, 0xD3, "firefox", "News", "/usr/lib/firefox/firefox", 71)};
    call = w.select("/d/6", ":1.60", 0, "");
    reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "ask");
    w.answered(call);
}

void test_request_order()
{
    World w;
    w.open = {window(11, 0xA1, "kitty", "logs", "/usr/bin/kitty", 70)};
    // OBS and Discord ask at the same moment; xdph answers OBS's call itself (restored from the token) and
    // runs the picker for Discord's.
    const auto obs = w.select("/s/1", ":1.50", 2, "T");
    const auto discord = w.select("/d/1", ":1.60", 0, "");
    w.answered(obs);
    bs::PickState state;
    const json reply = w.daemon.decide(w.pick(), state);
    CHECK(reply["action"] == "ask" && reply["app"] == "Discord");
    w.answered(discord);

    // Nobody known asked (the daemon started after the request): a plain dialog.
    World fresh;
    fresh.open = w.open;
    const json unknown = fresh.daemon.decide(fresh.pick(), state);
    CHECK(unknown["action"] == "ask" && unknown["app"] == "");
}

} // namespace

int main()
{
    const fs::path dir = fs::temp_directory_path() / ("bs-tests-" + std::to_string(getpid()));
    fs::create_directories(dir);
    // The daemon reads its config and state from here, never from the user's directories.
    setenv("XDG_CONFIG_HOME", (dir / "config").c_str(), 1);
    setenv("XDG_STATE_HOME", (dir / "state").c_str(), 1);

    test_matching();
    test_state_files(dir);
    for (const auto test : {test_remembered_source, test_workspaces, test_asking_app, test_request_order}) {
        fs::remove_all(dir / "state");
        test();
    }

    fs::remove_all(dir);
    if (failures) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("all tests passed");
    return 0;
}
