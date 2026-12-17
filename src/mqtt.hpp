#pragma once
// Minimal MQTT 3.1.1 client (QoS 0) on a background thread. Plain std types only,
// so it builds on its own (Windows: Winsock, elsewhere: POSIX sockets) and can be
// tested outside the game against a local broker.
#include <memory>
#include <string>
#include <vector>

namespace coopnet {

struct Msg {
    std::string topic, payload;
};

enum class NetState { Idle, Connecting, Connected, Failed };

struct Broker {
    std::string host;
    int port;
};

class Mqtt {
public:
    Mqtt();
    ~Mqtt();
    // Connects in the background and reconnects by itself if the connection drops.
    // The will message is published by the broker if this client vanishes.
    void start(std::vector<Broker> brokers, std::string clientId, std::string willTopic, std::string willPayload, bool willRetain);
    void stop();
    NetState state() const;
    std::string status() const;
    void publish(std::string const& topic, std::string const& payload, bool retain = false);
    void subscribe(std::string const& filter);
    void unsubscribe(std::string const& filter);
    std::vector<Msg> drain();

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

} // namespace coopnet
