#ifndef WPalaControl_h
#define WPalaControl_h

#include "Main.h"
#include "base/WifiMan.h"
#include "base/MQTTMan.h"
#include "base/SSEServer.h"
#include "base/Application.h"
#include "WPalaControlChrono.h"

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
  uint8_t _hassMainProbe = 0; // MAINTPROBE of the last discovery: the library may find the room probe of a hydro stove later
  int8_t _haSendResult = -1;  // last publishTick session: -1 none yet, 0 a publish failed, 1 all published
  bool _haSendFailed = false; // a publish failed since the session started
  MQTTMan _mqttMan;
  SSEServer _sse;
  WiFiUDP _udpServer;

  Palazzetti _Pala;
  unsigned long _lastAllStatusRefreshMillis = 0;
  bool _stoveTimeSync; // check the stove clock against NTP every hour, set it when it drifts too much
  bool _fineSetPoint;  // 0.2° setpoint steps (SET STPF) on the Overview and in Home Assistant, used only when the stove supports it (FLUID == 0)

  // ---------- Scheduler (WPalaControlScheduler.cpp): clock, stove switch, WPalaControl chrono, Timer ----------

  // Clock: where the local time comes from (no RTC on the module)
  enum class ClockSource : uint8_t
  {
    None,   // time unknown
    Ntp,    // network time
    Module, // module clock, NTP lost after a synchronization
    Stove   // stove clock, NTP never reached since boot
  };
  ClockSource _lastClockSource = ClockSource::None; // last one published (see clockRun)
  int32_t _stoveClockSecond = -1;          // stove clock of the last GET TIME: second of the week (Monday 00:00:00 = 0), -1 never read since boot
  unsigned long _stoveClockReadMillis = 0; // when it was read (millis)
  ClockSource clockSource();
  void clockStoveRead(const char *datetime, uint8_t wday);
  int32_t clockSecondOfWeek();
  int16_t clockMinuteOfWeek();
  void clockRun();

  // Stove switch: the stove switched on or off by the WPalaControl chrono engine or the Timer, once (the Palazzetti library
  // already retries each exchange with the stove)
  void switchStove(bool on);

  // WPalaControl chrono (weekly schedule run by WPalaControl, see WPalaControlChrono.h)
  WPalaControlChrono _chrono;
  // chrono controlling the stove (configuration "chrsrc")
  enum class ChronoSource : uint8_t
  {
    Stove,       // 0: the stove chrono
    WPalaControl // 1: the WPalaControl chrono
  };
  ChronoSource _chronoSource = ChronoSource::Stove;
  // chrono controlling the stove (chrsrc) and WPalaControl chrono settings (chr), both optional; false (nothing changed) when invalid
  bool parseChronoJSON(JsonVariant json);
  // chrono saved (WPC CJWR), false with the reason in info MSG when nothing changed
  bool chronoSave(const String &jsonText, JsonObject &info);
  // engine (see chronoRun): slot in progress, its start as a minute of the week, -1 between slots, CHRONO_NOT_RUNNING when the
  // WPalaControl chrono doesn't control the stove, is off, or is paused (time unknown, stove communication not initialized)
  static const int16_t CHRONO_NOT_RUNNING = -2;
  int16_t _chronoSlotStart = CHRONO_NOT_RUNNING;
  uint32_t _chronoSlotProg = 0; // fingerprint of the program applied for that slot (changed: applied again)
  unsigned long _chronoLastRunMillis = 0;  // last evaluation (every 10 seconds)
  bool _chronoChanged = false;              // chrono settings or chrono in use changed: engine run and state published at the next loop
  unsigned long _chronoLastApplyMillis = 0; // last time the slot settings were applied (reapplyHourly)
  // state for WPC ALLS (CHRST) and Home Assistant "Current program"
  enum class ChronoState : uint8_t
  {
    Off,    // the WPalaControl chrono doesn't control the stove, or is off
    Paused, // time unknown, stove communication not initialized
    Gap,    // between slots
    Slot    // a slot in progress
  };
  ChronoState chronoState();
  void chronoRun();
  void chronoApplyProgram(const WPalaControlChrono::Program &prog);

  // Only one chrono controls the stove: the stove chrono switched off when the WPalaControl chrono is chosen, given back when
  // it is switched on
  bool switchStoveChronoOff();
  // stove chrono on (bit 0 of 0x207e, see Palazzetti::setChronoStatus)
  Palazzetti::CommandResult readStoveChronoOn(bool &on);
  // the stove chrono switched on (SET CSST, or seen on by schedulerPublishTick: stove panel, app): it becomes the one used
  void stoveChronoTakesOver();

  // Timer: switches the stove on or off once, after a delay (WPC TMWR: Overview, Home Assistant, API), counted from when it
  // was set (no clock needed, lost on restart); independent of the chronos, which keep acting at their own times; cancelled
  // when a user switches the stove the same way (see executePalaCmdCmd)
  enum class TimerAction : uint8_t
  {
    None, // no Timer
    On,
    Off
  };
  TimerAction _timerAction = TimerAction::None;
  unsigned long _timerStartMillis = 0;
  unsigned long _timerDurationMillis = 0;
  void timerStart(TimerAction action, uint16_t minutes);
  void timerRun();
  void timerCancel();
  unsigned long timerLeftMillis();
  int16_t timerEndMinuteOfWeek();
  void timerFillJSON(JsonVariant parent, const __FlashStringHelper *key);
  // scheduler state of WPC ALLS: clock, chronos, Timer
  void schedulerFillJSON(JsonVariant json);
  // scheduler loop (appRun): clock, Timer, chrono, publish of the changes
  void schedulerRun();
  // scheduler part of each publish (publishTick): stove chrono switched on from its panel, WPC topic
  bool schedulerPublishTick(bool stoveAnswered);

  // chrono, Timer or clock source changed: WPC ALLS pushed to the web pages and the WPC topic published at the end of the loop
  // (once for several changes)
  bool _schedulerPublishNeeded = false;
  // scheduler state published on the WPC topic (clock source, chrono, Timer)
  bool mqttPublishWpc();
  // Home Assistant entities reading it: Time source (WPalaControl device), chrono and Timer (stove device)
  void mqttAddSchedulerHassEntities(HassDevice &hassDevice, bool stoveDevice, bool hasOnOff = false);

  // ---------- end of Scheduler ----------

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
  String hassStateTopic(const String &category, const String &field);
  void hassSetValueTemplate(JsonDocument &json, const String &field);
  void mqttAddHassEntities(HassDevice &hassDevice) override;
  void mqttAddStoveHassEntities(HassDevice &hassDevice, const Palazzetti::StaticData &staticData, const Palazzetti::AllStatusData &allStatusData);

  // fromUser: a command of a user (web page, MQTT, API), false for the ones WPalaControl sends itself (chrono, Timer...)
  bool executePalaCmd(const String &cmd, JsonDocument &jsonDoc, bool publish = false, bool fromUser = true);
  // parameter checks of the commands, the reason in info MSG when false
  static bool paramInRange(JsonObject &info, const uint16_t *cmdParams, uint8_t index, uint16_t maxValue);
  static bool requireParams(JsonObject &info, uint8_t cmdParamNumber, const uint16_t *cmdParams, uint8_t expected, uint16_t maxValue);
  // commands WPalaControl answers itself, nothing sent to the stove (WPC: scheduler, see WPalaControlScheduler.cpp)
  Palazzetti::CommandResult executeLocalCmd(const String &cmd, JsonObject &data, JsonObject &info, bool &cmdProcessed, uint8_t cmdParamNumber, const uint16_t *cmdParams);
  Palazzetti::CommandResult executePalaCmdCmd(const String &cmd, JsonObject &data, JsonObject &info, const __FlashStringHelper *&palaCategory, bool &cmdProcessed, bool fromUser);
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
