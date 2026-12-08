#ifndef WPalaControl_h
#define WPalaControl_h

#include "Main.h"
#include "base/WifiMan.h"
#include "base/MQTTMan.h"
#include "base/SSEServer.h"
#include "base/Application.h"

#include <Palazzetti.h>
#include <WiFiUdp.h>

class WPalaControl : public Application
{
private:
  enum HaMqttType : uint8_t
  {
    Generic = 0,
    GenericJson = 1,
    GenericCategorized = 2
  };
  enum HaProtocol : uint8_t
  {
    Disabled = 0,
    Mqtt = 1
  };
  struct MQTT
  {
    HaMqttType type;
    uint32_t port;
    char username[32 + 1];
    char password[64 + 1];
    struct
    {
      char baseTopic[64 + 1];
    } generic;
    bool hassDiscoveryEnabled;
    char hassDiscoveryPrefix[32 + 1];
  };

  struct HomeAutomation
  {
    HaProtocol protocol;
    char hostname[64 + 1];
    uint16_t uploadPeriod;
    MQTT mqtt;
  };

  HomeAutomation _ha;
  int8_t _haSendResult = -1;  // last publishTick session: -1 none yet, 0 a publish failed, 1 all published
  bool _haSendFailed = false; // a publish failed since the session started
  MQTTMan _mqttMan;
  SSEServer _sse;
  WiFiUDP _udpServer;

  Palazzetti _Pala;
  unsigned long _lastAllStatusRefreshMillis = 0;
  bool _stoveTimeSync; // check the stove clock against NTP every hour, set it when it drifts too much
  bool _fineSetPoint;  // 0.2° setpoint steps (SET STPF) on the Overview and in Home Assistant, used only when the stove supports it (FLUID == 0)

  bool _needPublish = false;
  unsigned long _lastPublishMillis = 0;
  bool _stoveConnected = false;          // last known stove connection (kept across MQTT reconnections)
  bool _publishedStoveConnected = false; // stove connection published to the connected topic (reset on MQTT disconnection)
  MqttUpdate _mqttUpdate;
  MqttHassDiscovery _mqttHassDiscovery;
  unsigned long _lastStoveTimeSyncMillis = 0;
  unsigned long _stoveTimeSyncInterval = 0; // 0: as soon as NTP is synchronized, then 1 hour (1 minute after a failure)

  void broadcastMqttStatus();
  void mqttConnectedCallback(bool firstConnection);
  void mqttDisconnectedCallback();
  void mqttMessageCallback(char *topic, uint8_t *payload, unsigned int length);
  void mqttPublishStoveConnected(Palazzetti::CommandResult cmdResult);
  bool mqttPublishData(const __FlashStringHelper *palaCategory, const JsonDocument &jsonDoc);
  bool mqttPublishHassDiscovery();
  void mqttPublishStoveHassEntities(HassDiscoveryCtx &ctx, const Palazzetti::StaticData &staticData, const Palazzetti::AllStatusData &allStatusData);

  bool executePalaCmd(const String &cmd, JsonDocument &jsonDoc, bool publish = false);
  Palazzetti::CommandResult executePalaCmdCmd(const String &cmd, JsonObject &data, JsonObject &info, const __FlashStringHelper *&palaCategory, bool &cmdProcessed);
  Palazzetti::CommandResult executePalaCmdGet(const String &cmd, JsonObject &data, JsonObject &info, const __FlashStringHelper *&palaCategory, bool &cmdProcessed, uint8_t cmdParamNumber, const uint16_t *cmdParams);
  Palazzetti::CommandResult executePalaCmdSet(const String &cmd, JsonObject &data, JsonObject &info, const __FlashStringHelper *&palaCategory, bool &cmdProcessed, uint8_t cmdParamNumber, const uint16_t *cmdParams);
  Palazzetti::CommandResult executePalaCmdExt(const String &cmd, JsonObject &data, JsonObject &info, const __FlashStringHelper *&palaCategory, bool &cmdProcessed, uint8_t cmdParamNumber, const uint16_t *cmdParams);

  void publishTick();
  bool stoveTimeSync();
  void udpRequestHandler(WiFiUDP &udpServer);

  void setConfigDefaultValues();
  bool parseConfigJSON(JsonVariant json, bool fromWebPage = false);
  void validateConfig() override;
  void fillConfigJSON(JsonVariant json, bool forSaveFile = false);
  void fillStatusJSON(JsonVariant json);
  bool appInit(bool reInit = false);
  void appInitWebServer(WebServer &server);
  void appRun();

public:
  WPalaControl();
};

#endif
