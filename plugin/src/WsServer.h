// Minimal WebSocket server (RFC 6455, text frames only) plus a UDP announcer.
// Runs its own network thread. Incoming messages are handed to the owner through
// a callback that must be cheap and thread safe (the plugin queues them and
// processes them on EuroScope's main thread).
#pragma once

#include <winsock2.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class WsServer {
public:
    enum class Event { Open, Message, Close };
    using Callback = std::function<void(Event, int clientId, std::string text)>;

    WsServer(uint16_t tcpPort, uint16_t udpPort, Callback cb);
    ~WsServer();

    bool Start(std::string& error);
    void Stop();

    // Thread safe. Queues a text frame for one client.
    void Send(int clientId, const std::string& text);
    // Thread safe. Closes a client connection.
    void Close(int clientId);
    // Thread safe. Text sent in the UDP announce datagram.
    void SetAnnounce(const std::string& json);

private:
    struct Client {
        SOCKET sock = INVALID_SOCKET;
        bool handshakeDone = false;
        bool closing = false;
        std::string in;       // raw bytes received, not yet parsed
        std::string out;      // raw bytes waiting to be written
        std::string fragment; // payload of a fragmented message
    };

    void Run();
    void AcceptNew();
    bool ReadClient(Client& c);           // false = drop
    bool WriteClient(Client& c);          // false = drop
    bool TryHandshake(Client& c);
    bool ParseFrames(Client& c, std::vector<std::string>& msgs); // false = drop
    static std::string Frame(uint8_t opcode, const std::string& payload);
    void SendAnnounce();

    uint16_t tcpPort_, udpPort_;
    Callback cb_;
    SOCKET listen_ = INVALID_SOCKET;
    SOCKET udp_ = INVALID_SOCKET;
    std::thread thread_;
    std::atomic<bool> running_{false};

    std::mutex mu_; // guards clients_ out buffers / closing flags and announce_
    std::map<int, Client> clients_;
    int nextId_ = 1;
    std::string announce_;
};
