// Minimal MQTT 3.1.1 client, QoS 0. See mqtt.hpp.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
static constexpr sock_t kBadSock = INVALID_SOCKET;
static void closeSock(sock_t s) { closesocket(s); }
#else
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
static constexpr sock_t kBadSock = -1;
static void closeSock(sock_t s) { ::close(s); }
#endif

#include "mqtt.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <set>
#include <thread>

namespace coopnet {

namespace {

void putLen(std::string& out, size_t len) {
    do {
        uint8_t b = len % 128;
        len /= 128;
        if (len) b |= 0x80;
        out.push_back((char)b);
    } while (len);
}
void putStr(std::string& out, std::string const& s) {
    out.push_back((char)((s.size() >> 8) & 0xFF));
    out.push_back((char)(s.size() & 0xFF));
    out += s;
}
std::string packet(uint8_t header, std::string const& body) {
    std::string p;
    p.push_back((char)header);
    putLen(p, body.size());
    return p + body;
}

double nowSec() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

#ifdef _WIN32
struct WsaInit {
    WsaInit() { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); }
};
#endif

} // namespace

struct Mqtt::Impl {
    std::vector<Broker> brokers;
    std::string clientId, willTopic, willPayload;
    bool willRetain = false;

    std::thread thread;
    std::atomic<bool> running{false};
    std::atomic<NetState> st{NetState::Idle};
    mutable std::mutex mtx; // guards everything below + socket sends
    sock_t sock = kBadSock;
    std::string statusText = "Offline";
    std::set<std::string> subs;
    std::deque<std::string> pending; // packets waiting for a connection
    std::deque<Msg> inbox;
    uint16_t nextId = 1;

    bool sendRaw(std::string const& data) { // mtx held
        if (sock == kBadSock) return false;
        size_t off = 0;
        while (off < data.size()) {
#ifdef _WIN32
            int n = ::send(sock, data.data() + off, (int)(data.size() - off), 0);
#else
            ssize_t n = ::send(sock, data.data() + off, data.size() - off, MSG_NOSIGNAL);
#endif
            if (n <= 0) return false;
            off += (size_t)n;
        }
        return true;
    }
    void sendOrQueue(std::string const& p) {
        std::lock_guard lk(mtx);
        if (st == NetState::Connected && sendRaw(p)) return;
        if (pending.size() < 2000) pending.push_back(p);
    }
    std::string subPacket(std::string const& f, bool sub) {
        std::string body;
        uint16_t id = nextId++;
        if (!nextId) nextId = 1;
        body.push_back((char)(id >> 8));
        body.push_back((char)(id & 0xFF));
        putStr(body, f);
        if (sub) body.push_back(0);
        return packet(sub ? 0x82 : 0xA2, body);
    }

    sock_t dial(Broker const& b) {
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(b.host.c_str(), std::to_string(b.port).c_str(), &hints, &res) != 0 || !res) return kBadSock;
        sock_t s = kBadSock;
        for (auto p = res; p; p = p->ai_next) {
            s = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);
            if (s == kBadSock) continue;
            if (::connect(s, p->ai_addr, (int)p->ai_addrlen) == 0) break;
            closeSock(s);
            s = kBadSock;
        }
        freeaddrinfo(res);
        if (s != kBadSock) {
            int one = 1;
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char const*)&one, sizeof one); // send mouse/inputs right away
        }
        return s;
    }

    // waits up to `timeout` seconds for readable data; false on error/close
    bool readSome(std::string& buf, double timeout) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(sock, &rf);
        timeval tv{(long)timeout, (long)((timeout - (long)timeout) * 1e6)};
        int r = ::select((int)sock + 1, &rf, nullptr, nullptr, &tv);
        if (r < 0) return false;
        if (r == 0) return true;
        char tmp[8192];
        auto n = ::recv(sock, tmp, sizeof tmp, 0);
        if (n <= 0) return false;
        buf.append(tmp, (size_t)n);
        return true;
    }

    // pops one full packet from buf; returns false if incomplete
    static bool takePacket(std::string& buf, uint8_t& type, std::string& body) {
        if (buf.size() < 2) return false;
        size_t len = 0, mult = 1, i = 1;
        while (true) {
            if (i >= buf.size()) return false;
            uint8_t b = (uint8_t)buf[i++];
            len += (b & 0x7F) * mult;
            mult *= 128;
            if (!(b & 0x80)) break;
            if (i > 5) { buf.clear(); return false; }
        }
        if (buf.size() < i + len) return false;
        type = (uint8_t)buf[0];
        body = buf.substr(i, len);
        buf.erase(0, i + len);
        return true;
    }

    void handlePacket(uint8_t type, std::string const& body) {
        if ((type >> 4) == 3) { // PUBLISH
            if (body.size() < 2) return;
            size_t tl = ((uint8_t)body[0] << 8) | (uint8_t)body[1];
            if (body.size() < 2 + tl) return;
            size_t off = 2 + tl;
            int qos = (type >> 1) & 3;
            if (qos > 0) off += 2;
            if (off > body.size()) return;
            std::lock_guard lk(mtx);
            if (inbox.size() < 20000) inbox.push_back({body.substr(2, tl), body.substr(off)});
        }
    }

    void run() {
        size_t brokerIdx = 0;
        int failsOnBroker = 0;
        while (running) {
            Broker b = brokers[brokerIdx % brokers.size()];
            {
                std::lock_guard lk(mtx);
                statusText = "Connecting to " + b.host + "...";
            }
            st = NetState::Connecting;
            sock_t s = dial(b);
            bool ok = false;
            std::string buf;
            if (s != kBadSock) {
                std::lock_guard lk(mtx);
                sock = s;
                std::string body;
                putStr(body, "MQTT");
                body.push_back(4);
                uint8_t flags = 0x02; // clean session
                if (!willTopic.empty()) flags |= 0x04 | (willRetain ? 0x20 : 0);
                body.push_back((char)flags);
                body.push_back(0);
                body.push_back(30); // keep alive 30s
                putStr(body, clientId);
                if (!willTopic.empty()) { putStr(body, willTopic); putStr(body, willPayload); }
                ok = sendRaw(packet(0x10, body));
            }
            if (ok) {
                // wait for CONNACK
                ok = false;
                double until = nowSec() + 8;
                while (running && nowSec() < until) {
                    if (!readSome(buf, 0.2)) break;
                    uint8_t t; std::string body;
                    if (takePacket(buf, t, body)) {
                        ok = (t >> 4) == 2 && body.size() >= 2 && body[1] == 0;
                        break;
                    }
                }
            }
            if (ok) {
                failsOnBroker = 0;
                {
                    std::lock_guard lk(mtx);
                    for (auto const& f : subs) sendRaw(subPacket(f, true));
                    while (!pending.empty()) { sendRaw(pending.front()); pending.pop_front(); }
                    statusText = "Connected";
                }
                st = NetState::Connected;
                double lastPing = nowSec();
                while (running) {
                    if (!readSome(buf, 0.05)) break;
                    uint8_t t; std::string body;
                    while (takePacket(buf, t, body)) handlePacket(t, body);
                    if (nowSec() - lastPing > 15) {
                        std::lock_guard lk(mtx);
                        if (!sendRaw(std::string("\xC0\x00", 2))) break;
                        lastPing = nowSec();
                    }
                }
            }
            {
                std::lock_guard lk(mtx);
                if (sock != kBadSock) { closeSock(sock); sock = kBadSock; }
                if (running) statusText = "Connection lost, retrying...";
            }
            if (!running) break;
            st = NetState::Failed;
            if (++failsOnBroker >= 3 && brokers.size() > 1) { brokerIdx++; failsOnBroker = 0; }
            for (int i = 0; i < 20 && running; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        st = NetState::Idle;
    }
};

Mqtt::Mqtt() : d(std::make_unique<Impl>()) {
#ifdef _WIN32
    static WsaInit wsa;
#endif
}
Mqtt::~Mqtt() { stop(); }

void Mqtt::start(std::vector<Broker> brokers, std::string clientId, std::string willTopic, std::string willPayload, bool willRetain) {
    stop();
    d->brokers = std::move(brokers);
    d->clientId = std::move(clientId);
    d->willTopic = std::move(willTopic);
    d->willPayload = std::move(willPayload);
    d->willRetain = willRetain;
    d->running = true;
    d->thread = std::thread([this] { d->run(); });
}

void Mqtt::stop() {
    if (!d->running && !d->thread.joinable()) return;
    {
        std::lock_guard lk(d->mtx);
        if (d->st == NetState::Connected) d->sendRaw(std::string("\xE0\x00", 2)); // DISCONNECT (no will)
    }
    d->running = false;
    {
        std::lock_guard lk(d->mtx);
        if (d->sock != kBadSock) {
#ifdef _WIN32
            shutdown(d->sock, SD_BOTH);
#else
            shutdown(d->sock, SHUT_RDWR);
#endif
        }
    }
    if (d->thread.joinable()) d->thread.join();
    std::lock_guard lk(d->mtx);
    d->subs.clear();
    d->pending.clear();
    d->inbox.clear();
    d->statusText = "Offline";
    d->st = NetState::Idle;
}

NetState Mqtt::state() const { return d->st; }
std::string Mqtt::status() const {
    std::lock_guard lk(d->mtx);
    return d->statusText;
}

void Mqtt::publish(std::string const& topic, std::string const& payload, bool retain) {
    std::string body;
    putStr(body, topic);
    body += payload;
    d->sendOrQueue(packet(retain ? 0x31 : 0x30, body));
}

void Mqtt::subscribe(std::string const& filter) {
    std::string p;
    {
        std::lock_guard lk(d->mtx);
        if (!d->subs.insert(filter).second) return;
        p = d->subPacket(filter, true);
    }
    d->sendOrQueue(p);
}

void Mqtt::unsubscribe(std::string const& filter) {
    std::string p;
    {
        std::lock_guard lk(d->mtx);
        if (!d->subs.erase(filter)) return;
        p = d->subPacket(filter, false);
    }
    d->sendOrQueue(p);
}

std::vector<Msg> Mqtt::drain() {
    std::lock_guard lk(d->mtx);
    std::vector<Msg> v(d->inbox.begin(), d->inbox.end());
    d->inbox.clear();
    return v;
}

} // namespace coopnet
