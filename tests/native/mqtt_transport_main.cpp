#include "wb_mqtt_transport.h"
#include <PubSubClient.h>
#include <cassert>
#include <deque>
#include <string>
#include <vector>
#include <functional>

uint32_t mqttNow = 0;

class Socket : public Client {
public:
    std::deque<uint8_t> incoming;
    std::vector<uint8_t> sent;
    bool up = true;
    bool shortWrite = false;
    int connect(IPAddress, uint16_t) override { return up = true; }
    int connect(const char*, uint16_t) override { return up = true; }
    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t* data, size_t size) override {
        if (shortWrite && size) --size;
        sent.insert(sent.end(), data, data + size);
        return size;
    }
    int available() override { return static_cast<int>(incoming.size()); }
    int read() override {
        if (incoming.empty()) return -1;
        const int byte = incoming.front();
        incoming.pop_front();
        return byte;
    }
    int read(uint8_t* data, size_t size) override {
        size_t count = 0;
        while (count < size && !incoming.empty()) data[count++] = static_cast<uint8_t>(read());
        return static_cast<int>(count);
    }
    int peek() override { return incoming.empty() ? -1 : incoming.front(); }
    void flush() override {}
    void stop() override { up = false; }
    uint8_t connected() override { return up; }
    operator bool() override { return up; }
    void feed(const std::vector<uint8_t>& packet) {
        incoming.insert(incoming.end(), packet.begin(), packet.end());
    }
};

static std::vector<uint8_t> publish(const std::string& topic, bool retain, bool qos1 = false,
                                     size_t payloadSize = 5) {
    std::vector<uint8_t> packet{static_cast<uint8_t>(0x30 | (retain ? 1 : 0) | (qos1 ? 2 : 0))};
    size_t length = 2 + topic.size() + payloadSize + (qos1 ? 2 : 0);
    do {
        const uint8_t digit = length % 128;
        length /= 128;
        packet.push_back(digit | (length ? 0x80 : 0));
    } while (length);
    packet.push_back(static_cast<uint8_t>(topic.size() >> 8));
    packet.push_back(static_cast<uint8_t>(topic.size()));
    packet.insert(packet.end(), topic.begin(), topic.end());
    if (qos1) { packet.push_back(0); packet.push_back(99); }
    packet.insert(packet.end(), payloadSize, '1');
    return packet;
}

int main() {
    Socket socket;
    WBMqttTransport transport(socket);
    PubSubClient mqtt(transport);
    mqtt.setServer("offline-test-broker", 1883);
    mqtt.setBufferSize(1024);
    mqtt.setSocketTimeout(1);
    WBMqttCommandSession commands;
    unsigned queued = 0, delivered = 0, rejected = 0;
    mqtt.setCallback([&](char* topic, uint8_t* payload, unsigned int size) {
        String text;
        text.assign(reinterpret_cast<const char*>(payload), size);
        const auto result = commands.receive(transport, topic, text);
        if (result == WBMqttCommandSession::Admission::Queued) ++queued;
        else ++rejected;
    });
    const auto connect = [&] {
        transport.resetSession();
        socket.feed({0x20, 2, 0, 0});
        assert(mqtt.connect("test", nullptr, nullptr, "availability", 0, true, "offline", true));
        commands.reset(millis());
    };
    const auto subscribe = [&] {
        std::vector<uint16_t> ids;
        for (const char* topic : {"wallbox/test/cmd/#", "wallbox/test/config/pin", "wallbox/test/bapi"}) {
            socket.sent.clear();
            assert(mqtt.subscribe(topic));
            assert(socket.sent[0] == 0x82 && socket.sent[1] < 128);
            ids.push_back((static_cast<uint16_t>(socket.sent[2]) << 8) | socket.sent[3]);
        }
        return ids;
    };
    const auto ack = [&](uint16_t id, uint8_t code = 0) {
        socket.feed({0x90, 3, static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id), code});
        assert(mqtt.loop());
    };
    for (unsigned session = 0; session < 2; ++session) {
        connect();
        const auto ids = subscribe();
        assert(!transport.subscriptionsReady());
        // MQTT permits delivery before SUBACK. No blind "discard first" rule.
        socket.feed(publish("wallbox/test/cmd/charging", false));
        assert(mqtt.loop());
        assert(commands.update(transport, millis()) == WBMqttCommandSession::Status::Pending);
        assert(queued == session * 2 + 1 && delivered == session * 2);
        assert(!commands.available());  // First legitimate command is buffered.
        // All executable paths, including raw BAPI and recovery, use one guard.
        for (const char* topic : {"wallbox/test/cmd/charging", "wallbox/test/cmd/resume_schedule",
                                 "wallbox/test/cmd/recover_resume", "wallbox/test/config/pin",
                                 "wallbox/test/bapi"}) {
            socket.feed(publish(topic, true, true, 150));
            assert(mqtt.loop());
        }
        for (auto id : ids) ack(id);
        assert(transport.subscriptionsReady());
        assert(commands.update(transport, millis()) == WBMqttCommandSession::Status::Ready);
        assert(commands.available());
        assert(commands.take().topic == "wallbox/test/cmd/charging");
        ++delivered;
        socket.feed(publish("wallbox/test/cmd/charging", false));
        assert(mqtt.loop());
        assert(commands.available());
        commands.take();
        ++delivered;
        assert(delivered == (session + 1) * 2 && rejected == (session + 1) * 5);
        mqtt.disconnect();
    }
    connect();
    auto ids = subscribe();
    ack(ids[0], 0x80);  // Broker ACL rejection.
    assert(transport.failed() && !transport.subscriptionsReady() && !transport.acceptsCommand());
    assert(commands.update(transport, millis()) == WBMqttCommandSession::Status::Failed);
    mqtt.disconnect();
    connect();
    ids = subscribe();
    ack(ids[0] + 10);  // Wrong subscription ID.
    assert(transport.failed());
    mqtt.disconnect();
    connect();
    subscribe();  // No SUBACK: cannot open command readiness.
    assert(!transport.subscriptionsReady());
    socket.feed(publish("wallbox/test/cmd/charging", false));
    mqtt.loop();
    assert(commands.update(transport, millis() + 5000) == WBMqttCommandSession::Status::Failed);
    commands.reset(millis());  // Disconnect drops only unaccepted handshake work.
    assert(!commands.available());
    mqtt.disconnect();
    connect();
    socket.shortWrite = true;
    assert(!mqtt.subscribe("wallbox/test/cmd/#"));
    assert(transport.failed());

    mqtt.disconnect();
    socket.shortWrite = false;
    connect();
    ids = subscribe();
    socket.feed({0x90, 2, static_cast<uint8_t>(ids[0] >> 8), static_cast<uint8_t>(ids[0])});
    assert(mqtt.loop());
    assert(transport.failed());  // Malformed SUBACK cannot grant readiness.

    mqtt.disconnect();
    connect();
    ids = subscribe();
    for (size_t size = 1; size <= 7; ++size) {
        socket.feed(publish("wallbox/test/cmd/charging", false, false, size));
        assert(mqtt.loop());
    }
    assert(!commands.available());
    for (auto it = ids.rbegin(); it != ids.rend(); ++it) ack(*it);
    assert(commands.update(transport, millis()) == WBMqttCommandSession::Status::Ready);
    for (size_t size = 1; size <= 6; ++size) {
        assert(commands.available());
        assert(commands.take().payload.length() == size);  // Preserve first commands and FIFO.
    }
    assert(!commands.available());

    // Missing/malformed SUBACK, short writes, and timer wrap fail closed.
    commands.reset(UINT32_MAX - 1000);
    transport.resetSession();
    assert(commands.update(transport, 3999) == WBMqttCommandSession::Status::Failed);
    assert(commands.receive(transport, "topic", "first") == WBMqttCommandSession::Admission::Queued);
    for (int i = 0; i < 5; ++i)
        assert(commands.receive(transport, "topic", "next") == WBMqttCommandSession::Admission::Queued);
    assert(commands.receive(transport, "topic", "overflow") == WBMqttCommandSession::Admission::Full);
}
