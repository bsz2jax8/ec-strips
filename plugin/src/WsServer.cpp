#include "WsServer.h"

#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <chrono>
#include <cstring>
#include <tuple>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "bcrypt.lib")

namespace {

const char* kWsGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

std::string Sha1(const std::string& data) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    std::string out(20, '\0');
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA1_ALGORITHM, nullptr, 0) != 0) return {};
    BCRYPT_HASH_HANDLE h = nullptr;
    if (BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
        BCryptHashData(h, (PUCHAR)data.data(), (ULONG)data.size(), 0);
        BCryptFinishHash(h, (PUCHAR)&out[0], 20, 0);
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return out;
}

std::string Base64(const std::string& in) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        uint32_t n = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8) | (uint8_t)in[i + 2];
        out += t[(n >> 18) & 63]; out += t[(n >> 12) & 63]; out += t[(n >> 6) & 63]; out += t[n & 63];
    }
    if (i + 1 == in.size()) {
        uint32_t n = (uint8_t)in[i] << 16;
        out += t[(n >> 18) & 63]; out += t[(n >> 12) & 63]; out += "==";
    } else if (i + 2 == in.size()) {
        uint32_t n = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8);
        out += t[(n >> 18) & 63]; out += t[(n >> 12) & 63]; out += t[(n >> 6) & 63]; out += '=';
    }
    return out;
}

std::string HeaderValue(const std::string& req, const std::string& name) {
    // Case-insensitive search for "\r\n<name>:".
    std::string lower = req, key = "\r\n" + name + ":";
    for (auto& ch : lower) ch = (char)tolower((unsigned char)ch);
    for (auto& ch : key) ch = (char)tolower((unsigned char)ch);
    size_t p = lower.find(key);
    if (p == std::string::npos) return {};
    p += key.size();
    size_t e = req.find("\r\n", p);
    std::string v = req.substr(p, e - p);
    size_t a = v.find_first_not_of(" \t"), b = v.find_last_not_of(" \t");
    return a == std::string::npos ? std::string() : v.substr(a, b - a + 1);
}

constexpr size_t kMaxMessage = 1 << 20; // 1 MB is far more than any edit needs

} // namespace

WsServer::WsServer(uint16_t tcpPort, uint16_t udpPort, Callback cb)
    : tcpPort_(tcpPort), udpPort_(udpPort), cb_(std::move(cb)) {}

WsServer::~WsServer() { Stop(); }

bool WsServer::Start(std::string& error) {
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { error = "WSAStartup failed"; return false; }

    listen_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    BOOL yes = TRUE;
    setsockopt(listen_, SOL_SOCKET, SO_REUSEADDR, (const char*)&yes, sizeof(yes));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(tcpPort_);
    if (bind(listen_, (sockaddr*)&addr, sizeof(addr)) != 0 || ::listen(listen_, 8) != 0) {
        error = "cannot listen on TCP port " + std::to_string(tcpPort_) + " (error " +
                std::to_string(WSAGetLastError()) + ")";
        closesocket(listen_);
        listen_ = INVALID_SOCKET;
        WSACleanup();
        return false;
    }
    u_long nb = 1;
    ioctlsocket(listen_, FIONBIO, &nb);

    udp_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    setsockopt(udp_, SOL_SOCKET, SO_BROADCAST, (const char*)&yes, sizeof(yes));

    running_ = true;
    thread_ = std::thread([this] { Run(); });
    return true;
}

void WsServer::Stop() {
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) thread_.join();
    for (auto& kv : clients_) closesocket(kv.second.sock);
    clients_.clear();
    if (listen_ != INVALID_SOCKET) closesocket(listen_);
    if (udp_ != INVALID_SOCKET) closesocket(udp_);
    listen_ = udp_ = INVALID_SOCKET;
    WSACleanup();
}

void WsServer::Send(int clientId, const std::string& text) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = clients_.find(clientId);
    if (it == clients_.end() || !it->second.handshakeDone || it->second.closing) return;
    it->second.out += Frame(0x1, text);
}

void WsServer::Close(int clientId) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = clients_.find(clientId);
    if (it == clients_.end()) return;
    if (it->second.handshakeDone) it->second.out += Frame(0x8, "");
    it->second.closing = true;
}

void WsServer::SetAnnounce(const std::string& json) {
    std::lock_guard<std::mutex> lk(mu_);
    announce_ = json;
}

std::string WsServer::Frame(uint8_t opcode, const std::string& payload) {
    std::string f;
    f += (char)(0x80 | opcode);
    size_t n = payload.size();
    if (n < 126) {
        f += (char)n;
    } else if (n < 65536) {
        f += (char)126; f += (char)(n >> 8); f += (char)(n & 0xff);
    } else {
        f += (char)127;
        for (int i = 7; i >= 0; --i) f += (char)((uint64_t)n >> (8 * i));
    }
    return f + payload;
}

void WsServer::Run() {
    using clock = std::chrono::steady_clock;
    auto lastAnnounce = clock::now() - std::chrono::seconds(10);

    while (running_) {
        if (clock::now() - lastAnnounce > std::chrono::seconds(2)) {
            SendAnnounce();
            lastAnnounce = clock::now();
        }

        fd_set rd, wr;
        FD_ZERO(&rd); FD_ZERO(&wr);
        FD_SET(listen_, &rd);
        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto& kv : clients_) {
                FD_SET(kv.second.sock, &rd);
                if (!kv.second.out.empty()) FD_SET(kv.second.sock, &wr);
            }
        }
        // Short timeout so frames queued by Send() from another thread go out quickly.
        timeval tv{0, 20 * 1000};
        if (select(0, &rd, &wr, nullptr, &tv) == SOCKET_ERROR) {
            Sleep(20);
            continue;
        }

        if (FD_ISSET(listen_, &rd)) AcceptNew();

        std::vector<std::tuple<Event, int, std::string>> events;
        {
            std::lock_guard<std::mutex> lk(mu_);
            std::vector<int> drop;
            for (auto& kv : clients_) {
                Client& c = kv.second;
                bool ok = true;
                if (FD_ISSET(c.sock, &rd)) {
                    ok = ReadClient(c);
                    if (ok && !c.handshakeDone) {
                        ok = TryHandshake(c);
                        if (ok && c.handshakeDone) events.emplace_back(Event::Open, kv.first, "");
                    }
                    if (ok && c.handshakeDone) {
                        std::vector<std::string> msgs;
                        ok = ParseFrames(c, msgs);
                        for (auto& m : msgs) events.emplace_back(Event::Message, kv.first, std::move(m));
                    }
                }
                if (ok && !c.out.empty()) ok = WriteClient(c);
                if (!ok || (c.closing && c.out.empty())) drop.push_back(kv.first);
            }
            for (int id : drop) {
                closesocket(clients_[id].sock);
                if (clients_[id].handshakeDone) events.emplace_back(Event::Close, id, "");
                clients_.erase(id);
            }
        }
        // Callbacks run without the lock so they may call Send()/Close().
        for (auto& e : events) cb_(std::get<0>(e), std::get<1>(e), std::move(std::get<2>(e)));
    }
}

void WsServer::AcceptNew() {
    for (;;) {
        SOCKET s = accept(listen_, nullptr, nullptr);
        if (s == INVALID_SOCKET) return;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        BOOL nodelay = TRUE;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&nodelay, sizeof(nodelay));
        std::lock_guard<std::mutex> lk(mu_);
        Client c;
        c.sock = s;
        clients_[nextId_++] = std::move(c);
    }
}

bool WsServer::ReadClient(Client& c) {
    char buf[8192];
    for (;;) {
        int n = recv(c.sock, buf, sizeof(buf), 0);
        if (n > 0) {
            c.in.append(buf, n);
            if (c.in.size() > kMaxMessage * 2) return false;
            continue;
        }
        if (n == 0) return false; // peer closed
        return WSAGetLastError() == WSAEWOULDBLOCK;
    }
}

bool WsServer::WriteClient(Client& c) {
    while (!c.out.empty()) {
        int n = send(c.sock, c.out.data(), (int)c.out.size(), 0);
        if (n > 0) { c.out.erase(0, n); continue; }
        return WSAGetLastError() == WSAEWOULDBLOCK;
    }
    return true;
}

bool WsServer::TryHandshake(Client& c) {
    size_t end = c.in.find("\r\n\r\n");
    if (end == std::string::npos) return c.in.size() < 8192;
    std::string req = c.in.substr(0, end + 2);
    c.in.erase(0, end + 4);
    std::string key = HeaderValue(req, "Sec-WebSocket-Key");
    if (req.compare(0, 4, "GET ") != 0 || key.empty()) {
        c.out += "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n";
        c.closing = true;
        return true;
    }
    c.out += "HTTP/1.1 101 Switching Protocols\r\n"
             "Upgrade: websocket\r\nConnection: Upgrade\r\n"
             "Sec-WebSocket-Accept: " + Base64(Sha1(key + kWsGuid)) + "\r\n\r\n";
    c.handshakeDone = true;
    return true;
}

bool WsServer::ParseFrames(Client& c, std::vector<std::string>& msgs) {
    for (;;) {
        if (c.in.size() < 2) return true;
        const uint8_t* p = (const uint8_t*)c.in.data();
        bool fin = p[0] & 0x80;
        uint8_t op = p[0] & 0x0f;
        bool masked = p[1] & 0x80;
        uint64_t len = p[1] & 0x7f;
        size_t pos = 2;
        if (len == 126) {
            if (c.in.size() < 4) return true;
            len = (p[2] << 8) | p[3];
            pos = 4;
        } else if (len == 127) {
            if (c.in.size() < 10) return true;
            len = 0;
            for (int i = 0; i < 8; ++i) len = (len << 8) | p[2 + i];
            pos = 10;
        }
        if (!masked || len > kMaxMessage) return false; // clients must mask
        if (c.in.size() < pos + 4 + len) return true;
        const uint8_t* mask = p + pos;
        pos += 4;
        std::string payload(c.in.data() + pos, (size_t)len);
        for (size_t i = 0; i < payload.size(); ++i) payload[i] ^= mask[i % 4];
        c.in.erase(0, pos + (size_t)len);

        switch (op) {
        case 0x0: // continuation
        case 0x1: // text
        case 0x2: // binary (treated as text)
            c.fragment += payload;
            if (c.fragment.size() > kMaxMessage) return false;
            if (fin) {
                msgs.push_back(std::move(c.fragment));
                c.fragment.clear();
            }
            break;
        case 0x8: // close
            if (!c.closing) c.out += Frame(0x8, "");
            c.closing = true;
            return true;
        case 0x9: // ping
            c.out += Frame(0xA, payload);
            break;
        default: // pong and anything else: ignore
            break;
        }
    }
}

void WsServer::SendAnnounce() {
    std::string msg;
    {
        std::lock_guard<std::mutex> lk(mu_);
        msg = announce_;
    }
    if (msg.empty() || udp_ == INVALID_SOCKET) return;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(udpPort_);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    sendto(udp_, msg.data(), (int)msg.size(), 0, (sockaddr*)&to, sizeof(to));
}
