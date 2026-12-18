#include "MQTTMan.h"
#include "WifiMan.h"
#include "Core.h"

void MQTTMan::prepareTopic(const char *topicTemplate, char *result, size_t resultSize)
{
    if (!result || resultSize == 0)
        return;

    result[0] = '\0';
    if (!topicTemplate || resultSize == 1)
        return;

    const char *src = topicTemplate;
    char *dst = result;
    char *end = result + resultSize - 1; // reserve 1 byte: '\0'
    bool overflow = false;

    const char *sn = Core::getSerialNumber();

    const char *mac = WifiMan::getMacAddress();

    const char *model = CUSTOM_APP_MODEL;

    while (*src && dst < end)
    {
        const char *replacement = nullptr;
        size_t replacementLen = 0;

        if (src[0] == '$' && src[1] == 's' && src[2] == 'n' && src[3] == '$')
        {
            replacement = sn;
            replacementLen = strlen(sn);
            src += 4;
        }
        else if (src[0] == '$' && src[1] == 'm' && src[2] == 'a' && src[3] == 'c' && src[4] == '$')
        {
            replacement = mac;
            replacementLen = strlen(mac);
            src += 5;
        }
        else if (src[0] == '$' && src[1] == 'm' && src[2] == 'o' && src[3] == 'd' && src[4] == 'e' && src[5] == 'l' && src[6] == '$')
        {
            replacement = model;
            replacementLen = strlen(model);
            src += 7;
        }
        else
        {
            *dst++ = *src++;
            continue;
        }

        if (dst + replacementLen > end)
        {
            overflow = true;
            replacementLen = end - dst;
        }

        memcpy(dst, replacement, replacementLen);
        dst += replacementLen;
    }

    if (*src)
        overflow = true;

    if (dst > result && *(dst - 1) == '/')
        --dst;
    *dst = '\0';

    if (overflow)
        LOG_SERIAL_PRINTLN(F("/!\\MQTT prepareTopic overflow/!\\"));
}

MQTTMan &MQTTMan::setBaseTopic(const char *baseTopicTemplate)
{
    // prepare base topic with replacements
    prepareTopic(baseTopicTemplate, _baseTopic, sizeof(_baseTopic));

    return *this;
}

void MQTTMan::getConnectedTopic(char *topic, size_t topicSize) const
{
    snprintf_P(topic, topicSize, PSTR("%s/connected"), _baseTopic);
}

const char *MQTTMan::getBaseTopic() const
{
    return _baseTopic;
}

void MQTTMan::setConnState(ConnState state)
{
    _connState = state;
    _connStateMillis = millis();
}

// Single (blocking) connection attempt
// on success: Connected state + connected callback; on failure: WaitRetry state
bool MQTTMan::tryConnect()
{
    // generate clientID
    char clientID[sizeof(CUSTOM_APP_MODEL) + 9];
    snprintf_P(clientID, sizeof(clientID), PSTR(CUSTOM_APP_MODEL "%s"), Core::getSerialNumber());

    // Connect
    const char *username = (_username && _username[0] ? _username : nullptr);
    const char *password = (username ? _password : nullptr);
    char connectedTopic[sizeof(_baseTopic) + sizeof("/connected")];
    getConnectedTopic(connectedTopic, sizeof(connectedTopic));

    // short DNS and TCP connection timeouts while connecting (the application is blocked meanwhile),
    // then the default one again (also used for the writes when publishing)
    _wifiClient.setTimeout(2000);
    PubSubClient::connect(clientID, username, password, connectedTopic, 0, true, "0");
    _wifiClient.setTimeout(5000);

    if (!connected())
    {
        _lastDiscoState = state();
        LOG_SERIAL_PRINT(F("MQTT connection failed (reason: "));
        LOG_SERIAL_PRINT(getStateString());
        LOG_SERIAL_PRINT(')');
        scheduleRetry();
        return false;
    }

    LOG_SERIAL_PRINTLN(F("MQTT connected"));

    setConnState(ConnState::Connected);

    publish(connectedTopic, "1", true);

    _connectionCount++;

    // clear flag before the callback (it may call disconnect()/connect())
    bool firstConnection = _firstConnection;
    _firstConnection = false;

    // Subscribe to needed topic
    if (_connectedCallBack)
        _connectedCallBack(firstConnection);

    return connected();
}

// Schedule next attempt if WiFi is connected: after 20 sec, +20 sec after each failed retry up to 2 minutes (20, 40, 60 ... 120s)
// , otherwise as soon as WiFi is back
// (completes the log line started by the caller with the failure/disconnection reason)
void MQTTMan::scheduleRetry()
{
    if (WiFi.isConnected())
    {
        if (_connState == ConnState::WaitRetry) // a retry failed again
            _retryDelay = (_retryDelay >= 100000UL ? 120000UL : _retryDelay + 20000UL);
        else // first failure after begin(), a lost connection or WiFi back
            _retryDelay = 20000UL;

        LOG_SERIAL_PRINTF_P(PSTR(", next attempt in %lus\n"), (unsigned long)(_retryDelay / 1000));
        setConnState(ConnState::WaitRetry);
    }
    else
    {
        LOG_SERIAL_PRINTLN(F(", waiting for WiFi"));
        setConnState(ConnState::WaitWifi);
    }
}

MQTTMan::MQTTMan()
{
    setClient(_wifiClient);
    setSocketTimeout(3); // don't wait more than 3 seconds for a response from the broker
    setKeepAlive(60);
}

void MQTTMan::begin(bool enabled, const char *hostname, uint16_t port, const char *username, const char *password, const char *baseTopic,
                    ConnectedCallback connectedCallback, MessageCallback messageCallback, DisconnectedCallback disconnectedCallback,
                    uint16_t bufferSize /* = 512 */)
{
    disconnect();

    _enabled = enabled;
    if (!enabled)
        return;

    // the packets that must fully fit in the buffer: the MQTT CONNECT one (about 270 bytes worst-case: max baseTopic + max
    // username/password + will topic, so 512 by default gives a x2 safety margin), and the messages received
    setBufferSize(bufferSize < 512 ? 512 : bufferSize);
    setServer(hostname, port);
    setBaseTopic(baseTopic);
    _connectedCallBack = connectedCallback;
    _disconnectedCallBack = disconnectedCallback;
    setCallback(messageCallback);

    connect(username, password);
}

bool MQTTMan::connect(const char *username, const char *password /* = nullptr */)
{
    _username = username;
    _password = password;

    _firstConnection = true;

    // no WiFi: don't try now, loop() will connect as soon as WiFi is back
    if (!WiFi.isConnected())
    {
        setConnState(ConnState::WaitWifi);
        return false;
    }

    return tryConnect();
}

bool MQTTMan::enabled() const
{
    return _enabled;
}

void MQTTMan::disconnect()
{
    // Stop MQTT Reconnect
    _enabled = false;
    setConnState(ConnState::Stopped);

    // Disconnect
    if (connected()) // Issue #598 : disconnect() crash if client not yet set
    {
        // publish disconnected just before disconnect...
        publishToConnectedTopic("0");

        PubSubClient::disconnect();
        // call disconnected callback if set
        if (_disconnectedCallBack)
            _disconnectedCallBack();
    }
}

bool MQTTMan::publishToConnectedTopic(const char *payload)
{
    char connectedTopic[sizeof(_baseTopic) + sizeof("/connected")];
    getConnectedTopic(connectedTopic, sizeof(connectedTopic));
    return publish(connectedTopic, payload, true);
}

bool MQTTMan::publish(const char *topic, JsonVariantConst payload, bool retained /* = false */)
{
    const size_t payloadLen = measureJson(payload);
    if (!beginPublish(topic, payloadLen, retained))
        return false;

    struct MQTTWriter
    {
        MQTTMan &mqtt;

        size_t write(uint8_t c) { return mqtt.write(c); }
        size_t write(const uint8_t *buffer, size_t size) { return mqtt.write(buffer, size); }
    } writer{*this};

    const size_t written = serializeJson(payload, writer);
    if (written != payloadLen)
        return false;

    return endPublish();
}

const __FlashStringHelper *MQTTMan::getStateString()
{
    switch (state())
    {
    case MQTT_CONNECTION_TIMEOUT:
        return F("Timed Out");
    case MQTT_CONNECTION_LOST:
        return F("Lost");
    case MQTT_CONNECT_FAILED:
        return F("Failed");
    case MQTT_DISCONNECTED:
        return F("Disconnected");
    case MQTT_CONNECTED:
        return F("Connected");
    case MQTT_CONNECT_BAD_PROTOCOL:
        return F("Bad Protocol Version");
    case MQTT_CONNECT_BAD_CLIENT_ID:
        return F("Incorrect ClientID");
    case MQTT_CONNECT_UNAVAILABLE:
        return F("Server Unavailable");
    case MQTT_CONNECT_BAD_CREDENTIALS:
        return F("Bad Credentials");
    case MQTT_CONNECT_UNAUTHORIZED:
        return F("Unauthorized Connection");
    default:
        return F("Unknown");
    }
}

uint16_t MQTTMan::getConnectionCount() const
{
    return _connectionCount;
}

int8_t MQTTMan::getLastDiscoState() const
{
    return _lastDiscoState;
}

void MQTTMan::fillStatusJSON(JsonVariant json)
{
    json[F("mqttconnectcount")] = _connectionCount;
    json[F("mqttdiscoreason")] = _lastDiscoState;
}

bool MQTTMan::loop()
{
    switch (_connState)
    {
    case ConnState::Connected:
        if (connected())
            return PubSubClient::loop();

        // connection lost
        _lastDiscoState = state();
        LOG_SERIAL_PRINT(F("MQTT disconnected (reason: "));
        LOG_SERIAL_PRINT(getStateString());
        LOG_SERIAL_PRINT(')');

        scheduleRetry();

        if (_disconnectedCallBack)
            _disconnectedCallBack();
        break;

    case ConnState::WaitWifi:
        if (WiFi.isConnected())
            tryConnect();
        break;

    case ConnState::WaitRetry:
        if (!WiFi.isConnected())
            setConnState(ConnState::WaitWifi); // WiFi lost while waiting: no retry until it is back
        else if (millis() - _connStateMillis >= _retryDelay)
            tryConnect();
        break;

    default: // Stopped
        return true;
    }

    return connected();
}
