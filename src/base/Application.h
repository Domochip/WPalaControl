#ifndef Application_h
#define Application_h

#include "../Main.h"
#include "SystemState.h"
#include "TimeManager.h"
#include <LittleFS.h>
#ifdef ESP8266
#include <ESP8266WebServer.h>
using WebServer = ESP8266WebServer;
#define SERVER_KEEPALIVE_FALSE() server.keepAlive(false);
#include <ESP8266HTTPClient.h>
#else
#include <WebServer.h>
#define SERVER_KEEPALIVE_FALSE()
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Update.h>
#endif
#include <ArduinoJson.h>
#include "MQTTMan.h"

// Predefined placeholder sent to the web page instead of the real password value
const char predefPassword[] PROGMEM = "ewcXoCt4HHjZUvY0";

class Application
{
protected:
  typedef enum
  {
    CoreApp = 0,
    WifiManApp = 1,
    CustomApp = 2,
    AppCount // number of applications
  } AppId;

private:
  static Application *_applicationList[AppCount]; // static list of all applications

  static void requestReInit(AppId appId) { _applicationList[appId]->_reInit = true; }

protected:
  AppId _appId;
  bool _reInit = false;

  // already built methods
  void getConfigPath(char (&path)[32]);
  bool saveConfig();
  bool loadConfig();
  static void deleteAllConfig();
  static void fillBackupJSON(JsonVariant json);
  static bool restoreBackupJSON(JsonVariant json, String &errMsg);

  char getAppIdChar();
  const __FlashStringHelper *getAppIdName();
  const __FlashStringHelper *getMqttTopicSuffix();

  static void fillSecret(JsonVariant json, const __FlashStringHelper *key, const char *value, bool forSaveFile);
  template <size_t N>
  static void parseSecret(JsonVariant jv, char (&dest)[N], bool fromWebPage)
  {
    if (jv.is<const char *>() && (!fromWebPage || strcmp_P(jv, predefPassword)))
      strlcpy(dest, jv, N);
  }
  static void parseIPField(JsonVariant jv, uint32_t &dest);

  template <typename T>
  static typename std::enable_if<!std::is_enum<T>::value>::type
  parseField(JsonVariant jv, T &dest)
  {
    if (!jv.isNull())
      dest = jv.as<T>();
  }

  template <typename T>
  static typename std::enable_if<std::is_enum<T>::value>::type
  parseField(JsonVariant jv, T &dest)
  {
    if (!jv.isNull())
      dest = static_cast<T>(jv.as<uint8_t>());
  }

  template <size_t N>
  static void parseField(JsonVariant jv, char (&dest)[N])
  {
    if (jv.is<const char *>())
      strlcpy(dest, jv.as<const char *>(), N);
  }

  static bool getLatestUpdateInfo(char *version, char *title = nullptr, char *releaseDate = nullptr, char *summary = nullptr);
  static void fillLatestUpdateInfoJson(JsonVariant json, bool forWebPage = false);
  static bool isValidVersion(const char *version);
  static void resetUpdate();
  // uri reachable without web authentication (any method), to be called from appInitWebServer
  static void allowAnonymous(const __FlashStringHelper *uri);
  static bool updateFirmware(const char *version, String &retMsg, std::function<void(size_t, size_t)> progressCallback = nullptr);

public:
  Application(AppId appId);

  void mqttPublishStatus(MQTTMan &mqttMan);
  static bool mqttPublishUpdate(MQTTMan &mqttMan);
  void init();
  void initWebServer(WebServer &server);
  void run();

  // ----------
  // specialization required from the application
  // ----------

protected:
  virtual bool appInit(bool reInit = false) = 0;
  virtual void appInitWebServer(WebServer &server) = 0;
  virtual void appRun() = 0;
  virtual void fillConfigJSON(JsonVariant json, bool forSaveFile = false) = 0;
  virtual bool parseConfigJSON(JsonVariant json, bool fromWebPage = false) = 0;
  virtual void validateConfig() {}
  virtual void setConfigDefaultValues() = 0;

public:
  struct HassDiscoveryCtx
  {
    MQTTMan &mqttMan;
    const String &device;
    const String &uniqueIdPrefix;
    const char *hassDiscoveryPrefix;
    const __FlashStringHelper *availabilityJSON;

    void publishEntity(JsonDocument &json, const String &type, const __FlashStringHelper *uniqueIdSuffix, bool withStandardAvail = true);
  };

  virtual void fillStatusJSON(JsonVariant json) = 0;
  virtual void mqttPublishHassDiscovery(HassDiscoveryCtx &ctx) {};

protected:
  // MQTT publishing for every application (Core, WiFi then the custom application), to call from the custom application
  static void mqttPublishAllStatus(MQTTMan &mqttMan);
  static void mqttPublishAllHassDiscovery(HassDiscoveryCtx &ctx);

  // Home Assistant birth message: "online" published to <hassDiscoveryPrefix>/status when HA starts
  // (both do nothing when Home Assistant discovery is disabled)
  // subscribe <hassDiscoveryPrefix>/status, on MQTT connection
  static void mqttSubscribeHassStatus(MQTTMan &mqttMan, bool hassDiscoveryEnabled, const char *hassDiscoveryPrefix);
  // true on the birth message: discovery data then states must be published again
  static bool isHassOnlineMessage(bool hassDiscoveryEnabled, const char *hassDiscoveryPrefix, const char *topic, const uint8_t *payload, unsigned int length);

  // Home Assistant main device (Core, WiFi and custom application entities): unique id prefix (<model>_<mac>) and device JSON
  static void hassMainDevice(String &uniqueIdPrefix, String &device);
  // Home Assistant discovery of the main device: Core, WiFi then custom application entities, to call from the custom application
  // false when MQTT is not connected; uniqueIdPrefix and device receive the main device values (for other devices published next)
  static bool mqttPublishHassMainDevice(MQTTMan &mqttMan, const char *hassDiscoveryPrefix, String &uniqueIdPrefix, String &device);
  // Home Assistant entities of the MQTT connection (connect count and last disconnection reason),
  // to call from the custom application mqttPublishHassDiscovery (states filled by MQTTMan::fillStatusJSON in its status)
  static void mqttPublishHassMqttEntities(HassDiscoveryCtx &ctx);

  // Update information (<baseTopic>/update) and online update (<baseTopic>/update/install) on MQTT,
  // owned by the custom application next to its MQTTMan
  class MqttUpdate
  {
  public:
    void subscribe(MQTTMan &mqttMan); // subscribe <baseTopic>/update/install, on MQTT connection
    // install the requested version, false when topic is not <baseTopic>/update/install
    bool handleMessage(MQTTMan &mqttMan, const char *topic, const uint8_t *payload, unsigned int length);
    void request();             // publish as soon as possible and restart the daily period, at init and reinit
    void run(MQTTMan &mqttMan); // publish when requested and once a day, from appRun when MQTT is used

  private:
    bool _needPublish = false;
    unsigned long _lastPublishMillis = 0;
  };
};

#endif