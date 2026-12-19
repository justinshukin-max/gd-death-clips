#pragma once
// Direct connection between players (UDP), so game messages go straight from one
// computer to the other instead of through the public server. Each side finds its
// internet address with STUN, the addresses are swapped through the room, then both
// sides send to each other at once ("hole punching"). If that fails, everything
// keeps going through the server. Plain std types so it can be tested on its own.
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace coopnet {

class Direct {
public:
    Direct();
    ~Direct();
    // opens the socket and starts finding our address in the background
    bool start(std::string myId, std::vector<std::pair<std::string, int>> stunServers);
    void stop();
    // our addresses to give the other players: "ip:port,ip:port"
    std::string candidates() const;
    void setPeer(std::string const& id, std::string const& candidates);
    void removePeer(std::string const& id);
    bool linked(std::string const& id) const;
    double ping(std::string const& id) const; // seconds, direct link only (0 = unknown)
    void sendTo(std::string const& id, std::string const& payload);
    std::vector<std::pair<std::string, std::string>> drain(); // (from id, payload)

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

} // namespace coopnet
