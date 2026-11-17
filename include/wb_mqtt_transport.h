#pragma once

#include <Client.h>
#include <deque>
#include <utility>

// PubSubClient keeps packet flags and SUBACKs private. Observe the same bytes,
// without consuming extra data or changing the library's callback contract.
class WBMqttTransport : public Client {
public:
    explicit WBMqttTransport(Client& socket) : _socket(socket) {}
    void resetSession() {
        _rx = Packet{};
        _tx = Packet{};
        _failed = false;
        _retained = false;
        _subscriptions = 0;
        for (auto& id : _pending) id = 0;
    }
    bool failed() const { return _failed; }
    bool retained() const { return _retained; }
    bool acceptsCommand() const { return !_failed && !_retained; }
    bool subscriptionsReady() const {
        return !_failed && _subscriptions == 3 &&
            _pending[0] == 0 && _pending[1] == 0 && _pending[2] == 0;
    }
    int connect(IPAddress ip, uint16_t port) override { return _socket.connect(ip, port); }
    int connect(const char* host, uint16_t port) override { return _socket.connect(host, port); }
    size_t write(uint8_t byte) override { return write(&byte, 1); }
    size_t write(const uint8_t* data, size_t size) override {
        const size_t written = _socket.write(data, size);
        for (size_t i = 0; i < written; ++i) observe(_tx, data[i], false);
        if (written != size) _failed = true;
        return written;
    }
    int available() override { return _socket.available(); }
    int read() override {
        const int byte = _socket.read();
        if (byte >= 0) observe(_rx, static_cast<uint8_t>(byte), true);
        return byte;
    }
    int read(uint8_t* data, size_t size) override {
        const int count = _socket.read(data, size);
        for (int i = 0; i < count; ++i) observe(_rx, data[i], true);
        return count;
    }
    int peek() override { return _socket.peek(); }
    void flush() override { _socket.flush(); }
    void stop() override { _socket.stop(); }
    uint8_t connected() override { return _socket.connected(); }
    operator bool() override { return static_cast<bool>(_socket); }

private:
    struct Packet {
        uint8_t header = 0;
        uint8_t lengthBytes = 0;
        uint8_t prefix[3] = {};
        uint32_t length = 0;
        uint32_t offset = 0;
        bool body = false;
    };

    void observe(Packet& packet, uint8_t byte, bool incoming) {
        if (packet.header == 0) {
            packet.header = byte;
            if ((byte & 0xf0) == 0) _failed = true;
            return;
        }
        if (!packet.body) {
            if (++packet.lengthBytes > 4) {
                _failed = true;
                return;
            }
            packet.length |= static_cast<uint32_t>(byte & 0x7f) <<
                (7 * (packet.lengthBytes - 1));
            if (byte & 0x80) return;
            packet.body = true;
        } else {
            if (packet.offset < sizeof(packet.prefix)) packet.prefix[packet.offset] = byte;
            ++packet.offset;
        }
        if (packet.body && packet.offset == packet.length) {
            const uint8_t type = packet.header & 0xf0;
            const uint16_t id = (static_cast<uint16_t>(packet.prefix[0]) << 8) | packet.prefix[1];
            if (incoming && type == 0x30) _retained = (packet.header & 1) != 0;
            if (!incoming && type == 0x80) {
                if (_subscriptions >= 3 || id == 0) _failed = true;
                else _pending[_subscriptions++] = id;
            }
            if (incoming && type == 0x90) {
                bool matched = false;
                for (auto& pending : _pending) {
                    if (pending && pending == id) {
                        matched = true;
                        pending = 0;
                        // All subscriptions request QoS 0 and contain one filter.
                        if (packet.header != 0x90 || packet.length != 3 ||
                            packet.prefix[2] != 0) _failed = true;
                        break;
                    }
                }
                if (!matched) _failed = true;
            }
            packet = Packet{};
        }
    }
    Client& _socket;
    Packet _rx, _tx;
    uint16_t _pending[3] = {};
    uint8_t _subscriptions = 0;
    bool _failed = false;
    bool _retained = false;
};

// Hold live first commands until every subscription is acknowledged. This is
// bounded handshake buffering, not a time-based "discard the first command".
class WBMqttCommandSession {
public:
    struct Command { String topic, payload; };
    enum class Admission { Queued, Rejected, Full };
    enum class Status { Pending, Ready, Failed };
    void reset(uint32_t now) {
        _ready = false;
        _since = now;
        _commands.clear();
    }
    Status update(const WBMqttTransport& transport, uint32_t now) {
        if (transport.failed() || (!_ready && now - _since >= 5000)) return Status::Failed;
        if (transport.subscriptionsReady()) _ready = true;
        return _ready ? Status::Ready : Status::Pending;
    }
    Admission receive(const WBMqttTransport& transport, const String& topic, const String& payload) {
        if (!transport.acceptsCommand()) return Admission::Rejected;
        if (_commands.size() >= 6) return Admission::Full;
        _commands.push_back({topic, payload});
        return Admission::Queued;
    }
    bool ready() const { return _ready; }
    bool available() const { return _ready && !_commands.empty(); }
    Command take() {
        Command command = std::move(_commands.front());
        _commands.pop_front();
        return command;
    }
private:
    bool _ready = false;
    uint32_t _since = 0;
    std::deque<Command> _commands;
};
