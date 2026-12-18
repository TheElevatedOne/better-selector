#include "hypr.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace bs::hypr {

namespace fs = std::filesystem;
using nlohmann::json;

std::string instance_dir(const std::string &signature)
{
    const char *runtime = std::getenv("XDG_RUNTIME_DIR");
    if (!runtime)
        return {};
    const fs::path base = fs::path(runtime) / "hypr";
    std::string sig = signature;
    if (sig.empty())
        if (const char *env = std::getenv("HYPRLAND_INSTANCE_SIGNATURE"))
            sig = env;
    std::error_code ec;
    if (!sig.empty() && fs::exists(base / sig / ".socket.sock", ec))
        return (base / sig).string();

    fs::path newest;
    fs::file_time_type newest_time{};
    for (const auto &entry : fs::directory_iterator(base, ec)) {
        if (!fs::exists(entry.path() / ".socket.sock", ec))
            continue;
        const auto time = fs::last_write_time(entry.path() / ".socket.sock", ec);
        if (newest.empty() || time > newest_time) {
            newest = entry.path();
            newest_time = time;
        }
    }
    return newest.string();
}

std::optional<std::string> request(const std::string &dir, const std::string &command)
{
    if (dir.empty())
        return std::nullopt;
    const std::string path = dir + "/.socket.sock";
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path))
        return std::nullopt;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);

    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return std::nullopt;
    // Hyprland answers within milliseconds; never hang the picker on it.
    const timeval timeout{1, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    std::optional<std::string> reply;
    if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0 &&
        write(fd, command.data(), command.size()) == static_cast<ssize_t>(command.size())) {
        std::string out;
        char buf[8192];
        ssize_t n;
        while ((n = read(fd, buf, sizeof(buf))) > 0)
            out.append(buf, static_cast<std::size_t>(n));
        if (n == 0)
            reply = std::move(out);
    }
    close(fd);
    return reply;
}

std::vector<WindowInfo> parse_clients(const std::string &json_text)
{
    std::vector<WindowInfo> out;
    const json j = json::parse(json_text, nullptr, false);
    if (!j.is_array())
        return out;
    for (const auto &c : j) {
        if (!c.is_object() || !c.value("mapped", true))
            continue;
        WindowInfo w;
        try {
            w.address = std::strtoull(c.value("address", "0").c_str(), nullptr, 16);
            w.cls = c.value("class", "");
            w.title = c.value("title", "");
            w.initial_class = c.value("initialClass", "");
            w.initial_title = c.value("initialTitle", "");
            w.pid = c.value("pid", 0);
            w.focus = c.value("focusHistoryID", -1);
        } catch (const json::exception &) {
            continue;
        }
        if (w.address)
            out.push_back(std::move(w));
    }
    return out;
}

std::vector<WindowInfo> clients(const std::string &dir)
{
    const auto reply = request(dir, "j/clients");
    if (!reply)
        return {};
    auto list = parse_clients(*reply);
    for (auto &w : list)
        w.exe = exe_of(w.pid);
    return list;
}

std::vector<std::string> parse_workspaces(const std::string &json_text)
{
    std::vector<std::string> out;
    const json j = json::parse(json_text, nullptr, false);
    if (!j.is_array())
        return out;
    for (const auto &w : j)
        if (w.is_object() && w.contains("name") && w["name"].is_string())
            out.push_back(w["name"].get<std::string>());
    return out;
}

std::vector<std::string> workspaces(const std::string &dir)
{
    const auto reply = request(dir, "j/workspaces");
    return reply ? parse_workspaces(*reply) : std::vector<std::string>{};
}

std::string exe_of(int pid)
{
    if (pid <= 0)
        return {};
    std::error_code ec;
    const auto target = fs::read_symlink("/proc/" + std::to_string(pid) + "/exe", ec);
    if (ec)
        return {};
    std::string exe = target.string();
    // The program was replaced on disk (an update) while it runs.
    const std::string deleted = " (deleted)";
    if (exe.size() > deleted.size() && exe.compare(exe.size() - deleted.size(), deleted.size(), deleted) == 0)
        exe.erase(exe.size() - deleted.size());
    return exe;
}

} // namespace bs::hypr
