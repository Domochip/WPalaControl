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

  // internal MQTT publishing, used by mqttPublishAllStatus and MqttUpdate
  void mqttPublishStatus(MQTTMan &mqttMan);
  static bool mqttPublishUpdate(MQTTMan &mqttMan);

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
  // Home Assistant device discovery: all entities of a device in one retained message (<hassDiscoveryPrefix>/device/<uniqueIdPrefix>/config),
  // streamed without being held in memory: the entities are listed several times (size, payload, plus migration and cleanup at the first publish
  // of the device since boot) and must be the same each time
  class HassDevice
  {
  public:
    // adds an entity (component) of type (platform) with unique id <uniqueIdPrefix>_<uniqueIdSuffix> (its component id is uniqueIdSuffix):
    // "~" (base topic) and unique_id are added to json; withDeviceAvail false: the availability of json is used, always available when it has none (e.g. connectivity sensor)
    void addEntity(JsonDocument &json, const __FlashStringHelper *type, const __FlashStringHelper *uniqueIdSuffix, bool withDeviceAvail = true);

  private:
    friend class Application;

    enum class Step : uint8_t
    {
      Migrate, // {"migrate_discovery":true} on the former single component discovery topic of each entity
      Measure, // device payload length
      Write,   // device payload
      Cleanup  // former single component discovery topics cleared
    };

    HassDevice(MQTTMan &mqttMan, const String &uniqueIdPrefix, const char *hassDiscoveryPrefix)
        : _mqttMan(mqttMan), _uniqueIdPrefix(uniqueIdPrefix), _hassDiscoveryPrefix(hassDiscoveryPrefix) {}

    // payload output (also an ArduinoJson writer): counts the length, and writes to MQTT during the Write step
    struct Output
    {
      HassDevice &device;
      size_t write(uint8_t c) { return write(&c, 1); }
      size_t write(const uint8_t *buffer, size_t size);
      void write(const __FlashStringHelper *str);
      void write(const String &str) { write((const uint8_t *)str.c_str(), str.length()); }
    } _out{*this};

    MQTTMan &_mqttMan;
    const String &_uniqueIdPrefix;
    const char *_hassDiscoveryPrefix;
    Step _step = Step::Migrate;
    size_t _length = 0;
    bool _firstEntity = true;
    bool _writeFailed = false;
  };

  virtual void fillStatusJSON(JsonVariant json) = 0;
  virtual void mqttAddHassEntities(HassDevice &hassDevice) {}; // Home Assistant entities of this application (main device)

protected:
  // MQTT status of every application (Core, WiFi then the custom application), to call from the custom application
  static void mqttPublishAllStatus(MQTTMan &mqttMan);

  // Home Assistant discovery of the main device: Core, WiFi, custom application then MQTT connection entities,
  // to call from the custom application (MQTT connection states filled by MQTTMan::fillStatusJSON in its status)
  // false when MQTT is not connected or the publish failed; uniqueIdPrefix (<model>_<mac>) receives the main device value,
  // for other devices published next (via_device)
  static bool mqttPublishHassMainDevice(MQTTMan &mqttMan, const char *hassDiscoveryPrefix, String &uniqueIdPrefix);

  // Home Assistant discovery of a device: device (device JSON), availabilityJSON (shared by the entities, nullptr: standard one,
  // online when <baseTopic>/connected > 0), addEntities adds the entities (called once per step, must add the same ones each time)
  static bool mqttPublishHassDevice(MQTTMan &mqttMan, const char *hassDiscoveryPrefix, const String &uniqueIdPrefix, const String &device,
                                    const __FlashStringHelper *availabilityJSON, const std::function<void(HassDevice &)> &addEntities);

  // Update information (<baseTopic>/update) and online update (<baseTopic>/update/install) on MQTT,
  // owned by the custom application next to its MQTTMan
  class MqttUpdate
  {
  public:
    // subscribe <baseTopic>/update/install, on MQTT connection
    void subscribe(MQTTMan &mqttMan);
    // install the requested version, false when topic is not <baseTopic>/update/install
    bool handleMessage(MQTTMan &mqttMan, const char *topic, const uint8_t *payload, unsigned int length);
    void request();             // publish as soon as possible and restart the daily period, at init and reinit
    void run(MQTTMan &mqttMan); // publish when requested and once a day, from appRun when MQTT is used

  private:
    bool _needPublish = false;
    unsigned long _lastPublishMillis = 0;
  };

  // Home Assistant discovery publishing (on MQTT connection, Home Assistant restart or application request),
  // owned by the custom application next to its MQTTMan
  class MqttHassDiscovery
  {
  public:
    // on MQTT connection: keep the discovery settings (hassDiscoveryPrefix must stay valid: application config),
    // subscribe <hassDiscoveryPrefix>/status (Home Assistant birth message) and request a publish
    void subscribe(MQTTMan &mqttMan, bool hassDiscoveryEnabled, const char *hassDiscoveryPrefix);
    // true on the Home Assistant birth message ("online" on <hassDiscoveryPrefix>/status): a publish is requested
    bool handleMessage(const char *topic, const uint8_t *payload, unsigned int length);
    void request(); // publish again (e.g. discovery data changed)
    // from appRun when MQTT is used: true when a publish is requested (and enabled),
    // then published() once the publish succeeded (the states must be published again)
    bool needPublish() const;
    void published();

  private:
    bool _enabled = false;
    const char *_prefix = nullptr;
    bool _needPublish = false;
  };

private:
  // Home Assistant entities of the MQTT connection (connect count and last disconnection reason), added to the main device by mqttPublishHassMainDevice
  static void mqttAddHassMqttEntities(HassDevice &hassDevice);
};

#endif