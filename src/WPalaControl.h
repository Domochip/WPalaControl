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
  int8_t _haSendResult = -1;  // last publishTick session: -1 none yet, 0 a publish failed, 1 all published
  bool _haSendFailed = false; // a publish failed since the session started
  MQTTMan _mqttMan;
  SSEServer _sse;
  WiFiUDP _udpServer;

  Palazzetti _Pala;
  unsigned long _lastAllStatusRefreshMillis = 0;
  bool _stoveTimeSync; // check the stove clock against NTP every hour, set it when it drifts too much
  bool _fineSetPoint;  // 0.2° setpoint steps (SET STPF) on the Overview and in Home Assistant, used only when the stove supports it (FLUID == 0)

  // WPalaControl chrono (weekly schedule run by WPalaControl, see WPalaControlChrono.h)
  WPalaControlChrono _chrono;
  // chrono running the stove (configuration "chrsrc")
  enum class ChronoSource : uint8_t
  {
    Stove,       // 0: the stove chrono
    WPalaControl // 1: the WPalaControl chrono
  };
  ChronoSource _chronoSource = ChronoSource::Stove;
  bool _stoveChronoOffPending = false; // the stove chrono must be switched off, if on, as the WPalaControl chrono runs the stove
  unsigned long _stoveChronoOffLastTryMillis = 0; // last try (tried again every 30 seconds until done)
  void switchStoveChronoOff();
  // the choice of the chrono or the WPalaControl chrono applied (boot, configuration saved or restored, Chrono page): the stove
  // chrono is switched off at once when the WPalaControl chrono runs the stove, the engine evaluated at the next loop
  void chronoConfigApplied();
  // chrono running the stove (chrsrc) and WPalaControl chrono settings (chr), both optional; false (nothing changed) when invalid
  bool parseChronoJSON(JsonVariant json);
  // stove chrono on (bit 0 of 0x207e, see Palazzetti::setChronoStatus)
  Palazzetti::CommandResult readStoveChronoOn(bool &on);
  // the stove chrono switched on (SET CSST, stove panel): it becomes the one used
  void stoveChronoTakesOver();
  // engine (see chronoRun): slot in progress, its start as a minute of the week, -1 between slots, CHRONO_NOT_RUNNING when the
  // WPalaControl chrono doesn't run the stove, is off, or is paused (time unknown, stove communication not initialized)
  static const int16_t CHRONO_NOT_RUNNING = -2;
  int16_t _chronoSlotStart = CHRONO_NOT_RUNNING;
  uint32_t _chronoSlotProg = 0; // fingerprint of the program applied for that slot (changed: applied again)
  unsigned long _chronoLastRunMillis = 0;  // last evaluation (every 10 seconds)
  unsigned long _chronoLastApplyMillis = 0; // last time the slot settings were applied (reapplyHourly)
  // state shown by the web pages (status "chrst")
  enum class ChronoState : uint8_t
  {
    Off,    // the WPalaControl chrono doesn't run the stove, or is off
    Paused, // time unknown, stove communication not initialized
    Gap,    // between slots
    Slot    // a slot in progress
  };
  ChronoState _chronoLastState = ChronoState::Off;            // last one sent to the web pages (see chronoRun)
  ChronoSource _chronoLastSource = ChronoSource::Stove;        // chrono in use when it was sent
  ChronoState chronoState();
  void chronoRun();
  void chronoApplyProgram(const WPalaControlChrono::Program &prog);
  bool mqttPublishWpcl(bool readStove = true);
  // the WPalaControl chrono switched on or off (Home Assistant), saved; false when it couldn't be saved
  bool chronoEnable(bool enabled);
  // chrono or Timer state changed: sent to the web pages and published
  void chronoStatusChanged();
  // switching the stove on or off asked by the engine or the Timer, retried every 30 seconds until done: for 5 minutes when
  // the stove doesn't answer or refuses, while the stove is in Fire Stop before switching on (1 hour at most); dropped when
  // a user switches the stove, replaced by a new one; the engine's own is also dropped at the next change of slot
  enum class ChronoSwitch : uint8_t
  {
    None,
    On,
    Off
  };
  ChronoSwitch _chronoSwitchPending = ChronoSwitch::None;
  unsigned long _chronoSwitchSinceMillis = 0;   // when it was asked, or when the reason it isn't done changed
  unsigned long _chronoSwitchLastTryMillis = 0; // last try
  bool _chronoSwitchFireStop = false;           // waiting for the end of Fire Stop (1 hour limit instead of 5 minutes)
  bool _chronoSwitchTimer = false;              // asked by the Timer (kept when the chrono state changes)
  void chronoSwitchRequest(ChronoSwitch target, bool fromTimer = false);
  void chronoSwitchRetry();
  enum class ChronoSwitchResult : uint8_t
  {
    Done,    // switched, or nothing to do
    Failed,  // stove not answering, command refused
    FireStop // Fire Stop before switching on: waits for the stove to cool
  };
  ChronoSwitchResult chronoSwitchStove(bool on);
  // the stove switched on or off by a user (Overview, Home Assistant, API), not by the chrono or the Timer
  void userSwitchedStove(ChronoSwitch target);
  // true while chronoSwitchStove sends CMD ON / OFF for the WPalaControl chrono or the Timer
  // (avoids cancelling the Timer)
  bool _chronoSwitching = false;

  // Timer: switches the stove on or off once, after a delay (Overview), counted from when it was set (no clock needed, lost on
  // restart); switched through the engine (same retries); independent of the chronos, which keep acting at their own times
  ChronoSwitch _timerAction = ChronoSwitch::None; // None: no Timer
  unsigned long _timerStartMillis = 0;
  unsigned long _timerDurationMillis = 0;
  void timerStart(ChronoSwitch action, uint16_t minutes);
  void timerRun();
  void timerCancel();
  unsigned long timerLeftMillis();
  int16_t timerEndMinuteOfWeek();

  bool _needPublish = false;
  unsigned long _lastPublishMillis = 0;
  bool _stoveConnected = false;          // last known stove connection (kept across MQTT reconnections)
  bool _publishedStoveConnected = false; // stove connection published to the connected topic (reset on MQTT disconnection)
  MqttUpdate _mqttUpdate;
  MqttHassDiscovery _mqttHassDiscovery;
  unsigned long _lastStoveTimeSyncMillis = 0;
  unsigned long _stoveTimeSyncInterval = 0; // 0: as soon as NTP is synchronized, then 1 hour (1 minute after a failure)

  // Clock: where the local time comes from (no RTC on the module)
  enum class ClockSource : uint8_t
  {
    None,   // time unknown
    Ntp,    // network time
    Module, // module clock, NTP lost after a synchronization
    Stove   // stove clock, NTP never reached since boot
  };
  ClockSource _lastClockSource = ClockSource::None; // last one sent to the web pages (see clockRun)
  int32_t _stoveClockSecond = -1;          // stove clock of the last GET TIME: second of the week (Monday 00:00:00 = 0), -1 never read since boot
  unsigned long _stoveClockReadMillis = 0; // when it was read (millis)

  void broadcastStatus();
  void broadcastMqttStatus();
  ClockSource clockSource();
  int32_t clockSecondOfWeek();
  int16_t clockMinuteOfWeek();
  void clockRun();
  void mqttConnectedCallback(bool firstConnection);
  void mqttDisconnectedCallback();
  void mqttMessageCallback(char *topic, uint8_t *payload, unsigned int length);
  void mqttPublishStoveConnected(Palazzetti::CommandResult cmdResult);
  bool mqttPublishData(const __FlashStringHelper *palaCategory, const JsonDocument &jsonDoc);
  bool mqttPublishHassDiscovery();
  void mqttAddHassEntities(HassDevice &hassDevice) override;
  void mqttAddStoveHassEntities(HassDevice &hassDevice, const Palazzetti::StaticData &staticData, const Palazzetti::AllStatusData &allStatusData);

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
