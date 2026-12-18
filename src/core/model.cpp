#include "model.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

#include <glib.h>
#include <nlohmann/json.hpp>

namespace bs {

using nlohmann::json;

namespace {

std::set<std::string> words(const std::string &s)
{
    std::set<std::string> out;
    std::string cur;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c >= 0x80)
            cur += static_cast<char>(std::tolower(c));
        else if (!cur.empty()) {
            out.insert(cur);
            cur.clear();
        }
    }
    if (!cur.empty())
        out.insert(cur);
    return out;
}

// Share of the words of the two titles that they have in common, 0..1.
double title_similarity(const std::string &a, const std::string &b)
{
    const auto wa = words(a), wb = words(b);
    if (wa.empty() || wb.empty())
        return 0;
    std::size_t common = 0;
    for (const auto &w : wa)
        common += wb.count(w);
    return static_cast<double>(common) / static_cast<double>(std::max(wa.size(), wb.size()));
}

std::string env_dir(const char *var, const char *fallback_in_home)
{
    const char *v = std::getenv(var);
    if (v && v[0] == '/')
        return v;
    return std::string(g_get_home_dir()) + "/" + fallback_in_home;
}

json rule_to_json(const Rule &r)
{
    json j{{"kind", r.kind}};
    if (r.kind == "window") {
        j["class"] = r.cls;
        j["initial_class"] = r.initial_class;
        j["exe"] = r.exe;
        j["title"] = r.title;
        j["initial_title"] = r.initial_title;
    } else if (r.kind == "workspace") {
        j["workspace"] = r.workspace;
    } else {
        j["output"] = r.output;
        if (r.kind == "region")
            j["rect"] = {r.x, r.y, r.w, r.h};
    }
    return j;
}

Rule rule_from_json(const json &j)
{
    Rule r;
    r.kind = j.value("kind", "window");
    r.cls = j.value("class", "");
    r.initial_class = j.value("initial_class", "");
    r.exe = j.value("exe", "");
    r.title = j.value("title", "");
    r.initial_title = j.value("initial_title", "");
    r.output = j.value("output", "");
    r.workspace = j.value("workspace", "");
    if (j.contains("rect") && j["rect"].is_array() && j["rect"].size() == 4) {
        r.x = j["rect"][0].get<int>();
        r.y = j["rect"][1].get<int>();
        r.w = j["rect"][2].get<int>();
        r.h = j["rect"][3].get<int>();
    }
    return r;
}

} // namespace

int score(const Rule &rule, const WindowInfo &w, std::uint64_t last_address)
{
    if (rule.kind != "window")
        return 0;
    const bool same_class = !rule.cls.empty() && rule.cls == w.cls;
    const bool same_exe = !rule.exe.empty() && rule.exe == w.exe;
    // Without the class or the program in common it is another application.
    if (!same_class && !same_exe)
        return 0;

    int s = 0;
    if (same_class)
        s += 50;
    if (same_exe)
        s += same_class ? 20 : 40;
    if (!rule.initial_class.empty() && rule.initial_class == w.initial_class)
        s += 5;
    if (!rule.title.empty() && rule.title == w.title)
        s += 30;
    else
        s += static_cast<int>(title_similarity(rule.title, w.title) * 20);
    if (!rule.initial_title.empty() && rule.initial_title == w.initial_title)
        s += 10;
    if (last_address && last_address == w.address)
        s += 100;
    return s;
}

const WindowInfo *best_match(const Rule &rule, const std::vector<WindowInfo> &windows, std::uint64_t last_address)
{
    const WindowInfo *best = nullptr;
    int best_score = 0;
    for (const auto &w : windows) {
        if (!w.handle)
            continue;
        const int s = score(rule, w, last_address);
        if (s == 0)
            continue;
        // Equal scores: the window that had the focus more recently.
        const bool newer = best && s == best_score && w.focus >= 0 && (best->focus < 0 || w.focus < best->focus);
        if (s > best_score || newer) {
            best = &w;
            best_score = s;
        }
    }
    return best;
}

Rule rule_from_window(const WindowInfo &w)
{
    Rule r;
    r.kind = "window";
    r.cls = w.cls;
    r.initial_class = w.initial_class;
    r.exe = w.exe;
    r.title = w.title;
    r.initial_title = w.initial_title;
    return r;
}

std::string describe(const Rule &rule)
{
    if (rule.kind == "screen")
        return "screen " + rule.output;
    if (rule.kind == "workspace")
        return "workspace " + rule.workspace;
    if (rule.kind == "region") {
        std::ostringstream o;
        o << "region " << rule.output << " " << rule.w << "x" << rule.h << "+" << rule.x << "+" << rule.y;
        return o.str();
    }
    std::string s = "window " + (rule.cls.empty() ? rule.exe : rule.cls);
    if (!rule.title.empty())
        s += " — " + rule.title;
    return s;
}

Database::Database(std::string path) : path_(std::move(path))
{
    std::ifstream in(path_);
    if (!in)
        return;
    const json j = json::parse(in, nullptr, false);
    if (!j.is_object())
        return;
    try {
        for (const auto &b : j.value("bindings", json::array())) {
            Binding x;
            x.id = b.value("id", "");
            x.app = b.value("app", "");
            x.token = b.value("token", "");
            x.created = b.value("created", std::int64_t{0});
            x.last_used = b.value("last_used", std::int64_t{0});
            x.rule = rule_from_json(b.value("rule", json::object()));
            if (!x.id.empty())
                bindings.push_back(std::move(x));
        }
        const json last_choices = j.value("last", json::object());
        for (const auto &[app, rule] : last_choices.items())
            last[app] = rule_from_json(rule);
    } catch (const json::exception &) {
        // A hand-edited file with wrong types: keep what was read so far.
    }
}

bool Database::save() const
{
    json j;
    j["bindings"] = json::array();
    for (const auto &b : bindings)
        j["bindings"].push_back({{"id", b.id},
                                 {"app", b.app},
                                 {"token", b.token},
                                 {"created", b.created},
                                 {"last_used", b.last_used},
                                 {"rule", rule_to_json(b.rule)}});
    j["last"] = json::object();
    for (const auto &[app, rule] : last)
        j["last"][app] = rule_to_json(rule);

    g_autofree char *dir = g_path_get_dirname(path_.c_str());
    g_mkdir_with_parents(dir, 0700);
    // Written through a temporary file, so a crash cannot leave half a file.
    const std::string text = j.dump(2) + "\n";
    return g_file_set_contents(path_.c_str(), text.data(), static_cast<gssize>(text.size()), nullptr);
}

Binding *Database::by_token(const std::string &app, const std::string &token)
{
    if (token.empty())
        return nullptr;
    for (auto &b : bindings)
        if (b.token == token && b.app == app)
            return &b;
    return nullptr;
}

Binding *Database::by_id(const std::string &id)
{
    for (auto &b : bindings)
        if (b.id == id)
            return &b;
    return nullptr;
}

Binding &Database::add(const std::string &app, const Rule &rule)
{
    Binding b;
    g_autofree char *uuid = g_uuid_string_random();
    b.id = std::string(uuid).substr(0, 8);
    b.app = app;
    b.rule = rule;
    b.created = b.last_used = g_get_real_time() / G_USEC_PER_SEC;
    bindings.push_back(std::move(b));
    return bindings.back();
}

bool Database::remove(const std::string &id)
{
    const auto n = std::erase_if(bindings, [&](const Binding &b) { return b.id == id; });
    return n > 0;
}

int Database::prune(int days, std::int64_t now)
{
    if (days <= 0)
        return 0;
    const std::int64_t limit = now - static_cast<std::int64_t>(days) * 86400;
    return static_cast<int>(std::erase_if(bindings, [&](const Binding &b) { return b.last_used < limit; }));
}

Config::Config(const std::string &path)
{
    g_autoptr(GKeyFile) kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, path.c_str(), G_KEY_FILE_NONE, nullptr))
        return;

    const auto read = [&](const char *group, AppPolicy p) {
        g_autofree char *mode = g_key_file_get_string(kf, group, "mode", nullptr);
        if (mode) {
            const std::string m = mode;
            if (m == "ask")
                p.mode = AppPolicy::Mode::Ask;
            else if (m == "remember")
                p.mode = AppPolicy::Mode::Remember;
            else if (m == "auto")
                p.mode = AppPolicy::Mode::Auto;
            else
                g_warning("config: unknown mode '%s' in [%s]", mode, group);
        }
        if (g_key_file_has_key(kf, group, "reuse_seconds", nullptr))
            p.reuse_seconds = std::max(0, g_key_file_get_integer(kf, group, "reuse_seconds", nullptr));
        g_autofree char *missing = g_key_file_get_string(kf, group, "when_missing", nullptr);
        if (missing) {
            const std::string m = missing;
            if (m == "wait" || m == "ask")
                p.wait_when_missing = m == "wait";
            else
                g_warning("config: unknown when_missing '%s' in [%s]", missing, group);
        }
        return p;
    };

    if (g_key_file_has_group(kf, "defaults")) {
        defaults_ = read("defaults", defaults_);
        if (g_key_file_has_key(kf, "defaults", "prune_days", nullptr))
            prune_days = g_key_file_get_integer(kf, "defaults", "prune_days", nullptr);
    }
    gsize n = 0;
    g_auto(GStrv) groups = g_key_file_get_groups(kf, &n);
    for (gsize i = 0; i < n; ++i) {
        const std::string group = groups[i];
        if (group.rfind("app:", 0) == 0)
            apps_[group.substr(4)] = read(groups[i], defaults_);
    }
}

AppPolicy Config::policy_for(const std::string &app) const
{
    const auto it = apps_.find(app);
    return it == apps_.end() ? defaults_ : it->second;
}

AppPolicy::Mode effective_mode(const AppPolicy &policy, std::uint32_t persist_mode)
{
    if (policy.mode != AppPolicy::Mode::Auto)
        return policy.mode;
    // 2 = "persist until explicitly revoked": the app keeps its sources across restarts.
    return persist_mode == 2 ? AppPolicy::Mode::Remember : AppPolicy::Mode::Ask;
}

std::string config_path()
{
    return env_dir("XDG_CONFIG_HOME", ".config") + "/better-selector/config.ini";
}

std::string state_path()
{
    return env_dir("XDG_STATE_HOME", ".local/state") + "/better-selector/state.json";
}

std::string socket_path()
{
    return std::string(g_get_user_runtime_dir()) + "/better-selector.sock";
}

std::string request_path(const std::string &sender, const std::string &handle_token)
{
    std::string s = sender;
    if (!s.empty() && s[0] == ':')
        s.erase(0, 1);
    std::replace(s.begin(), s.end(), '.', '_');
    return "/org/freedesktop/portal/desktop/request/" + s + "/" + handle_token;
}

} // namespace bs
