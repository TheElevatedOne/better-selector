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
        Toplevel t{to_u64(handle), std::string(cls), std::string(title), 0};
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
    }
    return line;
}

} // namespace bs
