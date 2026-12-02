#include "SSEServer.h"

#if SSE_SERVER_ENABLED

void SSEServer::handleSubscription(WebServer &server)
{
    uint8_t subPos = 0;

    // Find the subscription for this client
    while (subPos < SSE_SERVER_MAX_CLIENTS &&
           (!_clients[subPos] ||
            _clients[subPos].remoteIP() != server.client().remoteIP() ||
            _clients[subPos].remotePort() != server.client().remotePort()))
        subPos++;

    // If no subscription found
    if (subPos == SSE_SERVER_MAX_CLIENTS)
    {
        subPos = 0;
        // Find a free slot
        while (subPos < SSE_SERVER_MAX_CLIENTS && _clients[subPos])
            subPos++;

        // If there is no more slot available, the newest page wins: replace the oldest subscription
        // the replaced page is told so it doesn't reconnect by itself
        if (subPos == SSE_SERVER_MAX_CLIENTS)
        {
            subPos = 0;
            for (uint8_t i = 1; i < SSE_SERVER_MAX_CLIENTS; i++)
                if (millis() - _subscribedMillis[i] > millis() - _subscribedMillis[subPos])
                    subPos = i;

            _clients[subPos].print(F("event: replaced\ndata: {}\n\n"));
#ifdef ESP8266
            _clients[subPos].flush(50); // let the event leave before closing (ESP32 sends it right away)
#endif
            _clients[subPos].stop();

#if DEVELOPPER_MODE
            LOG_SERIAL_PRINTF_P(PSTR("statusSSEHandler - client #%d replaced by a newer page\n"), subPos);
#endif
        }
        _subscribedMillis[subPos] = millis();
    }

    // create/update subscription
    _clients[subPos] = server.client();
    _clients[subPos].setTimeout(50);                 // Set the client timeout to 50ms (reduces the impact of unresponsive clients when payload is over 1072-128 bytes)
    server.setContentLength(CONTENT_LENGTH_UNKNOWN); // the payload can go on forever
    server.sendContent_P(PSTR("HTTP/1.1 200 OK\r\n"
                              "Content-Type: text/event-stream\r\n"
                              "Connection: keep-alive\r\n"
                              "Cache-Control: no-cache\r\n"
                              "\r\n"));

#if DEVELOPPER_MODE
    LOG_SERIAL_PRINTF_P(PSTR("statusSSEHandler - client #%d (%s:%d) registered\n"), subPos, server.client().remoteIP().toString().c_str(), server.client().remotePort());
#endif
}

void SSEServer::forEach(std::function<void(WiFiClient &, uint8_t)> action)
{
    for (uint8_t i = 0; i < SSE_SERVER_MAX_CLIENTS; i++)
    {
        if (_clients[i].connected())
        {                           // Check if the client is still connected
            action(_clients[i], i); // Perform the action for the connected client

#ifdef ESP8266 // ESP32 has no such mechanism for checking available write buffer and flushing it

            // if the client write buffer (measured initially at 1072 bytes) is almost full, try to flush it, then abort the unresponsive client connection if it fails
            // this way we can still group multiple messages together and properly detect unresponsive clients without being much affected by delays/timeout
            if (_clients[i].availableForWrite() < 128 && !_clients[i].flush(150))
                _clients[i].abort(); // abort disconnect the unresponsive client without waiting
#endif
        }
    }
}

#if SSE_SERVER_KEEPALIVE
void SSEServer::sendKeepAlive()
{
    forEach([](WiFiClient &client, uint8_t i)
            {
                client.print(F(":keepalive\n\n"));

#if DEVELOPPER_MODE
                LOG_SERIAL_PRINTF_P(PSTR("statusSSEKeepAlive - keep-alive sent to client #%d (%s:%d)\n"), i, client.remoteIP().toString().c_str(), client.remotePort());
#endif
            });
}
#endif

void SSEServer::init(char appIdChar, WebServer &server)
{
    String url(F("/statusEvt"));
    url += appIdChar;
    // register SSE Uri
    server.on(url, HTTP_GET, [this, &server]()
              { handleSubscription(server); });
#if SSE_SERVER_KEEPALIVE
    _lastKeepAliveMillis = millis();
#endif
}

void SSEServer::broadcast(const char *message, const char *eventType /* = "message" */)
{
    forEach([message, eventType](WiFiClient &client, uint8_t i)
            {
                client.printf_P(PSTR("event: %s\ndata: %s\n\n"), eventType, message);

#if DEVELOPPER_MODE
                LOG_SERIAL_PRINTF_P(PSTR("statusSSEBroadcast - event sent to client #%d\n"), i);
#endif
            });
}

void SSEServer::broadcast(JsonVariantConst message, const char *eventType /* = "message" */)
{
    forEach([message, eventType](WiFiClient &client, uint8_t i)
            {
                client.printf_P(PSTR("event: %s\ndata: "), eventType);
                serializeJson(message, client);
                client.print(F("\n\n"));

#if DEVELOPPER_MODE
                LOG_SERIAL_PRINTF_P(PSTR("statusSSEBroadcast - event sent to client #%d\n"), i);
#endif
            });
}

#if SSE_SERVER_KEEPALIVE
void SSEServer::loop()
{
    // send keep alive event every 60 seconds
    if (millis() - _lastKeepAliveMillis >= 60000UL)
    {
        _lastKeepAliveMillis = millis();
        sendKeepAlive();
    }
}
#endif // SSE_SERVER_KEEPALIVE

#endif // SSE_SERVER_ENABLED