#ifndef MQTTMan_h
#define MQTTMan_h

#include "../Main.h"
#ifdef ESP8266
#include <ESP8266WiFi.h>
#else
#include <WiFi.h>
#endif

#include <PubSubClient.h>
#include <ArduinoJson.h>

class MQTTMan : private PubSubClient
{
public:
    using ConnectedCallback = std::function<void(bool firstConnection)>;
    using MessageCallback = std::function<void(char *topic, uint8_t *payload, unsigned int length)>;
    using DisconnectedCallback = std::function<void()>;

private:
    // Connection state
    enum class ConnState : uint8_t
    {
        Stopped,   // not started or disconnect() called: nothing to do
        WaitWifi,  // WiFi not connected: no attempt, connect as soon as WiFi is back
        WaitRetry, // last attempt failed (or connection lost) with WiFi connected, waiting before next attempt
        Connected  // connected to the broker
    };

    WiFiClient _wifiClient;
    // logins kept as pointers (like the hostname in PubSubClient): they must stay valid (application config)
    const char *_username = nullptr;
    const char *_password = nullptr;
    char _baseTopic[64 + 4 + 12 - 7 + sizeof(CUSTOM_APP_MODEL) + 1] = {0};
    ConnState _connState = ConnState::Stopped;
    uint32_t _connStateMillis = 0; // millis() when _connState was last changed
    uint32_t _retryDelay = 0;      // WaitRetry duration: 20s, +20s after each failed retry, up to 2 minutes
    bool _firstConnection = true;  // true until the first successful connection after connect(username, password)
    bool _enabled = false;         // MQTT used: begin() called with enabled, and no disconnect() since
    uint16_t _connectionCount = 0;
    int8_t _lastDiscoState = 0; // last MQTT disconnection state code (0 = no disconnection yet)

    ConnectedCallback _connectedCallBack = nullptr;
    DisconnectedCallback _disconnectedCallBack = nullptr;

    void setConnState(ConnState state);
    bool tryConnect();
    void scheduleRetry();
    MQTTMan &setBaseTopic(const char *baseTopicTemplate);
    void getConnectedTopic(char *topic, size_t topicSize) const; // <baseTopic>/connected (also the will topic)
    bool connect(const char *username = nullptr, const char *password = nullptr);

public:
    MQTTMan();

    static constexpr size_t baseTopicSize = 64 + 4 + 12 - 7 + sizeof(CUSTOM_APP_MODEL) + 1; // usual baseTopic length + one of each placeholder (+4 sn) (+12 mac) (+X model)
    static void prepareTopic(const char *topicTemplate, char *result, size_t resultSize);
    const char *getBaseTopic() const;

    // (re)start the connection, to call from appInit: disconnect, then when enabled, configure and connect
    // (connection retried by loop() until disconnect() or the next begin())
    // bufferSize: largest MQTT packet sent with publish() or received (topic included), 512 by default; more for an application
    // receiving long commands (kept on the heap while MQTT is used)
    void begin(bool enabled, const char *hostname, uint16_t port, const char *username, const char *password, const char *baseTopic,
               ConnectedCallback connectedCallback, MessageCallback messageCallback, DisconnectedCallback disconnectedCallback = nullptr,
               uint16_t bufferSize = 512);
    bool enabled() const; // MQTT used (begin() called with enabled, no disconnect() since): loop() to call from appRun
    using PubSubClient::connected;
    void disconnect();
    using PubSubClient::beginPublish;
    using PubSubClient::endPublish;
    using PubSubClient::write; // payload of beginPublish, written in parts
    using PubSubClient::publish;
    bool publish(const char *topic, JsonVariantConst payload, bool retained = false);
    bool publishToConnectedTopic(const char *payload);
    using PubSubClient::publish_P;
    using PubSubClient::state;
    const __FlashStringHelper *getStateString();
    uint16_t getConnectionCount() const;
    int8_t getLastDiscoState() const;
    void fillStatusJSON(JsonVariant json); // connection count and last disconnection reason (Home Assistant MQTT entities states)
    using PubSubClient::subscribe;
    bool loop();
};

#endif