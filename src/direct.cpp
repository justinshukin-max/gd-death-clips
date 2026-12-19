// Direct UDP link between players. See direct.hpp.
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
static constexpr sock_t kBad = INVALID_SOCKET;
static void closeSock(sock_t s) { closesocket(s); }
using socklen_t2 = int;
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
static constexpr sock_t kBad = -1;
static void closeSock(sock_t s) { ::close(s); }
using socklen_t2 = socklen_t;
#endif

#include "direct.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>

namespace coopnet {

namespace {
double nowSec() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
std::string addrStr(sockaddr_in const& a) {
    char ip[INET_ADDRSTRLEN] = {};
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof ip);
    return std::string(ip) + ":" + std::to_string(ntohs(a.sin_port));
}
bool parseAddr(std::string const& s, sockaddr_in& out) {
    auto c = s.rfind(':');
    if (c == std::string::npos) return false;
    std::memset(&out, 0, sizeof out);
    out.sin_family = AF_INET;
    out.sin_port = htons((uint16_t)std::atoi(s.substr(c + 1).c_str()));
    return inet_pton(AF_INET, s.substr(0, c).c_str(), &out.sin_addr) == 1;
}
bool sameAddr(sockaddr_in const& a, sockaddr_in const& b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}
#ifdef _WIN32
struct WsaInit { WsaInit() { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); } };
#endif
std::string const kTag = "JC1 ";
} // namespace

struct Direct::Impl {
    std::string myId;
    std::vector<std::pair<std::string, int>> stun;
    sock_t sock = kBad;
    uint16_t localPort = 0;
    std::thread thread;
    std::atomic<bool> running{false};
    mutable std::mutex mtx;
    std::string publicAddr, lanAddr;
    struct Peer {
        std::vector<sockaddr_in> cands;
        sockaddr_in addr{};
        bool linked = false;
        double lastRecv = 0, lastSend = 0, since = 0;
        double ping = 0, pingSentAt = 0;
        int pingSeq = 0;
    };
    std::map<std::string, Peer> peers;
    std::deque<std::pair<std::string, std::string>> inbox;
    uint8_t txid[12] = {};

    void rawSend(sockaddr_in const& to, std::string const& data) {
        ::sendto(sock, data.data(), (int)data.size(), 0, (sockaddr const*)&to, sizeof to);
    }

    std::string findLan() {
        // the address the system would use to reach the internet (no packet is sent)
        sock_t s = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (s == kBad) return "";
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &a.sin_addr);
        std::string r;
        if (::connect(s, (sockaddr*)&a, sizeof a) == 0) {
            sockaddr_in me{};
            socklen_t2 len = sizeof me;
            if (getsockname(s, (sockaddr*)&me, &len) == 0) {
                me.sin_port = htons(localPort);
                r = addrStr(me);
            }
        }
        closeSock(s);
        return r;
    }

    void sendStun() {
        std::mt19937 rng((unsigned)std::chrono::steady_clock::now().time_since_epoch().count());
        for (auto& b : txid) b = (uint8_t)rng();
        std::string req(20, '\0');
        req[0] = 0x00; req[1] = 0x01; // binding request
        req[4] = 0x21; req[5] = 0x12; req[6] = (char)0xA4; req[7] = 0x42; // magic cookie
        std::memcpy(&req[8], txid, 12);
        for (auto const& [host, port] : stun) {
            addrinfo hints{}, *res = nullptr;
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_DGRAM;
            if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) continue;
            rawSend(*(sockaddr_in*)res->ai_addr, req);
            freeaddrinfo(res);
        }
    }

    bool handleStun(char const* b, int n) {
        if (n < 20 || b[0] != 0x01 || b[1] != 0x01) return false; // binding success
        if (std::memcmp(b + 8, txid, 12) != 0) return true;
        int off = 20;
        while (off + 4 <= n) {
            int type = ((uint8_t)b[off] << 8) | (uint8_t)b[off + 1];
            int len = ((uint8_t)b[off + 2] << 8) | (uint8_t)b[off + 3];
            if (off + 4 + len > n) break;
            if ((type == 0x0020 || type == 0x0001) && len >= 8 && b[off + 5] == 0x01) {
                uint16_t port = ((uint8_t)b[off + 6] << 8) | (uint8_t)b[off + 7];
                uint32_t ip;
                std::memcpy(&ip, b + off + 8, 4);
                if (type == 0x0020) { port ^= 0x2112; ip ^= htonl(0x2112A442); }
                sockaddr_in a{};
                a.sin_family = AF_INET;
                a.sin_port = htons(port);
                a.sin_addr.s_addr = ip;
                std::lock_guard lk(mtx);
                publicAddr = addrStr(a);
                return true;
            }
            off += 4 + ((len + 3) & ~3);
        }
        return true;
    }

    void handlePacket(sockaddr_in const& from, std::string data) {
        if (data.rfind(kTag, 0) != 0) return;
        data.erase(0, kTag.size());
        auto sp = data.find(' ');
        if (sp == std::string::npos) return;
        std::string id = data.substr(0, sp), body = data.substr(sp + 1);
        if (id == myId) return;
        std::lock_guard lk(mtx);
        auto it = peers.find(id);
        if (it == peers.end()) return; // only players we were told about
        auto& p = it->second;
        double now = nowSec();
        if (!p.linked || !sameAddr(p.addr, from)) { p.addr = from; p.linked = true; p.since = now; }
        p.lastRecv = now;
        if (body == "~punch") { rawSend(from, kTag + myId + " ~ack"); return; }
        if (body == "~ack" || body == "~keep") return;
        if (body.rfind("~ping ", 0) == 0) { rawSend(from, kTag + myId + " ~pong " + body.substr(6)); return; }
        if (body.rfind("~pong ", 0) == 0) {
            if (std::atoi(body.substr(6).c_str()) == p.pingSeq && p.pingSentAt > 0) {
                double r = now - p.pingSentAt;
                p.ping = p.ping > 0 ? p.ping * 0.7 + r * 0.3 : r;
                p.pingSentAt = 0;
            }
            return;
        }
        if (inbox.size() < 20000) inbox.push_back({id, body});
    }

    void run() {
        double lastStun = -100;
        int stunTries = 0;
        char buf[65536];
        while (running) {
            double now = nowSec();
            if (stunTries < 6 && now - lastStun > (stunTries < 3 ? 1.0 : 5.0)) {
                bool have;
                { std::lock_guard lk(mtx); have = !publicAddr.empty(); }
                if (!have) { sendStun(); stunTries++; lastStun = now; }
            }
            {
                std::lock_guard lk(mtx);
                for (auto& [id, p] : peers) {
                    if (p.linked && now - p.lastRecv > 1.5) p.linked = false; // lost: back to the server
                    if (!p.linked) {
                        if (now - p.lastSend > 0.1) { // knock on every address we know, until one answers
                            for (auto const& c : p.cands) rawSend(c, kTag + myId + " ~punch");
                            p.lastSend = now;
                        }
                    } else if (now - p.lastSend > 0.25) {
                        p.pingSeq++;
                        p.pingSentAt = now;
                        rawSend(p.addr, kTag + myId + " ~ping " + std::to_string(p.pingSeq));
                        p.lastSend = now;
                    }
                }
            }
            fd_set rf;
            FD_ZERO(&rf);
            FD_SET(sock, &rf);
            timeval tv{0, 5000};
            if (::select((int)sock + 1, &rf, nullptr, nullptr, &tv) <= 0) continue;
            sockaddr_in from{};
            socklen_t2 fl = sizeof from;
            int n = (int)::recvfrom(sock, buf, sizeof buf, 0, (sockaddr*)&from, &fl);
            if (n <= 0) continue;
            if (handleStun(buf, n)) continue;
            handlePacket(from, std::string(buf, (size_t)n));
        }
    }
};

Direct::Direct() : d(std::make_unique<Impl>()) {
#ifdef _WIN32
    static WsaInit wsa;
#endif
}
Direct::~Direct() { stop(); }

bool Direct::start(std::string myId, std::vector<std::pair<std::string, int>> stunServers) {
    stop();
    d->myId = std::move(myId);
    d->stun = std::move(stunServers);
    d->sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (d->sock == kBad) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = 0;
    if (::bind(d->sock, (sockaddr*)&a, sizeof a) != 0) { closeSock(d->sock); d->sock = kBad; return false; }
    socklen_t2 len = sizeof a;
    getsockname(d->sock, (sockaddr*)&a, &len);
    d->localPort = ntohs(a.sin_port);
    d->lanAddr = d->findLan();
    d->running = true;
    d->thread = std::thread([this] { d->run(); });
    return true;
}

void Direct::stop() {
    d->running = false;
    if (d->thread.joinable()) d->thread.join();
    if (d->sock != kBad) { closeSock(d->sock); d->sock = kBad; }
    std::lock_guard lk(d->mtx);
    d->peers.clear();
    d->inbox.clear();
}

std::string Direct::candidates() const {
    std::lock_guard lk(d->mtx);
    std::string s = d->publicAddr;
    if (!d->lanAddr.empty()) s += (s.empty() ? "" : ",") + d->lanAddr;
    s += std::string(s.empty() ? "" : ",") + "127.0.0.1:" + std::to_string(d->localPort); // same computer
    return s;
}

void Direct::setPeer(std::string const& id, std::string const& cands) {
    std::vector<sockaddr_in> v;
    std::stringstream ss(cands);
    std::string x;
    while (std::getline(ss, x, ',')) {
        sockaddr_in a;
        if (parseAddr(x, a)) v.push_back(a);
    }
    std::lock_guard lk(d->mtx);
    auto& p = d->peers[id];
    p.cands = v;
}

void Direct::removePeer(std::string const& id) {
    std::lock_guard lk(d->mtx);
    d->peers.erase(id);
}

bool Direct::linked(std::string const& id) const {
    std::lock_guard lk(d->mtx);
    auto it = d->peers.find(id);
    return it != d->peers.end() && it->second.linked;
}

double Direct::ping(std::string const& id) const {
    std::lock_guard lk(d->mtx);
    auto it = d->peers.find(id);
    return it != d->peers.end() && it->second.linked ? it->second.ping : 0;
}

void Direct::sendTo(std::string const& id, std::string const& payload) {
    std::lock_guard lk(d->mtx);
    auto it = d->peers.find(id);
    if (it == d->peers.end() || !it->second.linked || d->sock == kBad) return;
    d->rawSend(it->second.addr, kTag + d->myId + " " + payload);
}

std::vector<std::pair<std::string, std::string>> Direct::drain() {
    std::lock_guard lk(d->mtx);
    std::vector<std::pair<std::string, std::string>> v(d->inbox.begin(), d->inbox.end());
    d->inbox.clear();
    return v;
}

} // namespace coopnet
