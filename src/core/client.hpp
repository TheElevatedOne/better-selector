// The picker's (and the command line's) side of the daemon socket: one JSON object per line.
#pragma once

#include <optional>
#include <string>

#include <gio/gio.h>
#include <nlohmann/json.hpp>

namespace bs {

class Client {
public:
    Client() = default;
    ~Client();
    Client(const Client &) = delete;
    Client &operator=(const Client &) = delete;

    // Connects to the daemon; with `spawn` it starts one when none answers.
    bool connect(bool spawn);
    bool connected() const { return connection_ != nullptr; }
    bool send(const nlohmann::json &message);
    // Waits up to `timeout_seconds` for one reply.
    std::optional<nlohmann::json> receive(unsigned timeout_seconds = 3);

private:
    bool try_connect();
    GSocketConnection *connection_ = nullptr;
    GDataInputStream *in_ = nullptr;
};

// Starts "better-selector --daemon" detached from this process (through systemd when it is there, so it
// survives a restart of the portal).
void spawn_daemon();

} // namespace bs
