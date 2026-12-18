#include <algorithm>
#include "picker.hpp"

#include <charconv>
#include <cstdlib>

namespace bs {

namespace {

std::uint64_t to_u64(std::string_view s)
{
    std::uint64_t v = 0;
    std::from_chars(s.data(), s.data() + s.size(), v);
    return v;
}

// Cuts the text up to `sep` off the front of `s`; returns false if `sep` isn't there.
bool take(std::string_view &s, std::string_view sep, std::string_view &out)
{
    auto pos = s.find(sep);
    if (pos == std::string_view::npos)
        return false;
    out = s.substr(0, pos);
    s.remove_prefix(pos + sep.size());
    return true;
}

} // namespace

std::vector<Toplevel> parse_window_list(std::string_view list)
{
    std::vector<Toplevel> out;
    std::string_view handle, cls, title, addr;
    while (!list.empty()) {
        if (!take(list, "[HC>]", handle) || !take(list, "[HT>]", cls) || !take(list, "[HE>]", title))
            break;
        Toplevel t{to_u64(handle), std::string(cls), std::string(title), 0, {}};
        // Newer xdph appends "<address>[HA>]" before the next entry.
        auto next_hc = list.find("[HC>]");
        auto ha = list.find("[HA>]");
        if (ha != std::string_view::npos && ha < next_hc) {
            take(list, "[HA>]", addr);
            t.address = to_u64(addr);
        }
        out.push_back(std::move(t));
    }
    return out;
}

namespace {

// Cuts "<number><sep>" off the front of `s`.
bool take_number(std::string_view &s, char sep, std::uint64_t &out)
{
    const auto pos = s.find(sep);
    if (pos == std::string_view::npos || pos == 0)
        return false;
    const auto parsed = std::from_chars(s.data(), s.data() + pos, out);
    if (parsed.ec != std::errc{} || parsed.ptr != s.data() + pos)
        return false;
    s.remove_prefix(pos + 1);
    return true;
}

// Cuts "<length>:<text>" off the front of `s`.
bool take_sized(std::string_view &s, std::string &out)
{
    std::uint64_t length = 0;
    if (!take_number(s, ':', length) || length > s.size())
        return false;
    out.assign(s.substr(0, length));
    s.remove_prefix(length);
    return true;
}

bool take_literal(std::string_view &s, std::string_view literal)
{
    if (!s.starts_with(literal))
        return false;
    s.remove_prefix(literal.size());
    return true;
}

} // namespace

std::vector<Workspace> parse_workspace_list(std::string_view list)
{
    std::vector<Workspace> out;
    while (!list.empty()) {
        Workspace ws;
        std::string_view id;
        std::uint64_t count = 0;
        if (!take(list, "[HN>]", id) || !take_sized(list, ws.name) || !take_literal(list, "[HM>]") ||
            !take_number(list, ':', count))
            break;
        ws.id = to_u64(id);
        bool ok = ws.id != 0;
        for (std::uint64_t i = 0; ok && i < count; ++i) {
            std::string output;
            ok = take_sized(list, output);
            if (ok)
                ws.outputs.push_back(std::move(output));
        }
        if (!ok || !take_literal(list, "[HE>]"))
            break;
        out.push_back(std::move(ws));
    }
    return out;
}

std::vector<Workspace> parse_workspace_list_v2(std::string_view list)
{
    std::vector<Workspace> out;
    while (!list.empty()) {
        Workspace ws;
        if (!take_sized(list, ws.name) || !take_literal(list, ":") || !take_number(list, ';', ws.id) || ws.id == 0)
            break;
        out.push_back(std::move(ws));
    }
    return out;
}

std::vector<Workspace> workspace_list_from_env()
{
    if (const char *v3 = std::getenv("XDPH_WORKSPACE_SHARING_LIST_V3"); v3 && *v3)
        return parse_workspace_list(v3);
    if (const char *v2 = std::getenv("XDPH_WORKSPACE_SHARING_LIST_V2"); v2 && *v2)
        return parse_workspace_list_v2(v2);
    return {};
}

std::vector<Toplevel> window_list_from_env()
{
    const char *env = std::getenv("XDPH_WINDOW_SHARING_LIST");
    return env ? parse_window_list(env) : std::vector<Toplevel>{};
}

std::string format_selection(const Selection &s)
{
    std::string line = "[SELECTION]";
    if (s.allow_restore)
        line += 'r';
    line += '/';
    switch (s.kind) {
    case Selection::Kind::Screen:
        line += "screen:" + s.output;
        break;
    case Selection::Kind::Window:
        line += "window:" + std::to_string(s.window);
        break;
    case Selection::Kind::Region:
        // xdph parses x, y, w, h as unsigned and rejects a zero width or height.
        line += "region:" + s.region.output + '@' + std::to_string(std::max(0, s.region.x)) + ',' +
                std::to_string(std::max(0, s.region.y)) + ',' + std::to_string(std::max(1, s.region.w)) + ',' +
                std::to_string(std::max(1, s.region.h));
        break;
    case Selection::Kind::Workspace:
        line += "workspace-id:" + std::to_string(s.workspace);
        break;
    }
    return line;
}

std::string format_selection_wlr(const Selection &s, const std::vector<Toplevel> &windows)
{
    if (s.kind == Selection::Kind::Screen && !s.output.empty())
        return "Monitor: " + s.output;
    if (s.kind == Selection::Kind::Window)
        for (const auto &w : windows)
            if (w.handle == s.window && !w.identifier.empty())
                return "Window: " + w.identifier;
    return {};
}

} // namespace bs
