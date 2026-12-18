#include "client.hpp"

#include <unistd.h>

#include <gio/gunixsocketaddress.h>

#include "model.hpp"

namespace bs {

using nlohmann::json;

Client::~Client()
{
    g_clear_object(&in_);
    g_clear_object(&connection_);
}

bool Client::try_connect()
{
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_autoptr(GSocketAddress) addr = g_unix_socket_address_new(socket_path().c_str());
    connection_ = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(addr), nullptr, nullptr);
    if (!connection_)
        return false;
    in_ = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(connection_)));
    return true;
}

bool Client::connect(bool spawn)
{
    if (try_connect())
        return true;
    if (!spawn)
        return false;
    spawn_daemon();
    for (int i = 0; i < 20; ++i) {
        g_usleep(25'000);
        if (try_connect())
            return true;
    }
    return false;
}

bool Client::send(const json &message)
{
    if (!connection_)
        return false;
    const std::string text = message.dump() + "\n";
    return g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection_)), text.data(),
                                     text.size(), nullptr, nullptr, nullptr);
}

std::optional<json> Client::receive(unsigned timeout_seconds)
{
    if (!connection_)
        return std::nullopt;
    g_socket_set_timeout(g_socket_connection_get_socket(connection_), timeout_seconds);
    g_autofree char *line = g_data_input_stream_read_line(in_, nullptr, nullptr, nullptr);
    if (!line)
        return std::nullopt;
    json j = json::parse(line, nullptr, false);
    if (!j.is_object())
        return std::nullopt;
    return j;
}

void spawn_daemon()
{
    char self[4096];
    const ssize_t n = readlink("/proc/self/exe", self, sizeof(self) - 1);
    if (n <= 0)
        return;
    self[n] = '\0';

    const auto run = [](const char *const *argv) {
        int status = 0;
        return g_spawn_sync(nullptr, const_cast<char **>(argv), nullptr,
                            static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
                                                     G_SPAWN_STDERR_TO_DEV_NULL),
                            nullptr, nullptr, nullptr, nullptr, &status, nullptr) &&
               status == 0;
    };
    // A user unit is not a child of the portal, so it is not stopped with it: the installed service when
    // there is one, a transient unit otherwise.
    const char *const service[] = {"systemctl", "--user", "start", "better-selector.service", nullptr};
    if (run(service))
        return;
    const char *const transient[] = {"systemd-run", "--user", "--quiet", "--collect",
                                     "--unit=better-selector-daemon", "--setenv=HYPRLAND_INSTANCE_SIGNATURE",
                                     "--setenv=WAYLAND_DISPLAY", "--setenv=XDG_RUNTIME_DIR",
                                     "--setenv=DBUS_SESSION_BUS_ADDRESS", "--", self, "--daemon", nullptr};
    if (run(transient))
        return;
    const char *argv[] = {self, "--daemon", nullptr};
    g_spawn_async(nullptr, const_cast<char **>(argv), nullptr,
                  static_cast<GSpawnFlags>(G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL),
                  +[](gpointer) { setsid(); }, nullptr, nullptr, nullptr);
}

} // namespace bs
