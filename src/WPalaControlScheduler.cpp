#include "WPalaControl.h"

// Scheduler of WPalaControl: what switches the stove at a given time, without a user
//
// Clock (clockSource): the time comes from NTP, then from the module clock once NTP is lost, or from the stove clock when NTP
// never answered since boot; the scheduler works with the minute of the week (Monday 00:00 = 0).
//
// Stove switch (switchStove): switching the stove on or off for the engine or the Timer, once. Switched on during Fire Stop,
// the stove waits to cool down (status 12) and then lights by itself. A user switching the stove cancels a Timer switching it
// the same way (see executePalaCmdCmd).
//
// WPalaControl chrono (chronoRun, every 10 seconds): weekly schedule of slots and programs (data: WPalaControlChrono). When
// the slot in progress or its program changes: the program is applied (setpoint, power, fans) and the stove switched on; at
// the end of a slot not followed by another one, the stove is switched off (option). Only one chrono controls the stove:
// choosing the WPalaControl chrono switches the stove chrono off, once (switchStoveChronoOff: not chosen when the stove doesn't
// answer); switching the stove chrono on gives it back (stoveChronoTakesOver, also when it was on at boot or after a restore).
//
// Timer (timerRun): switches the stove on or off once, after a delay counted by the module (set with WPC TMWR from the
// Overview, Home Assistant or the API).
//
// The state is read with WPC ALLS (schedulerFillJSON); its changes are pushed to the web pages (WPC ALLS) and published
// (mqttPublishWpc, read by the Home Assistant entities of mqttAddSchedulerHassEntities) once, at the end of the loop
// (_schedulerPublishNeeded, see schedulerRun).
//
// Commands (executeLocalCmd): WPC ALLS, TMRD, TMWR, CHWR, CJRD, CJWR.

//==========================================
// Run
//==========================================

//------------------------------------------
// Scheduler loop, called by appRun: clock source, then the Timer, then the WPalaControl chrono, then one publish of what
// changed
void WPalaControl::schedulerRun()
{
  clockRun();

  timerRun();

  // WPalaControl chrono evaluated every 10 seconds (also when it doesn't control the stove: its state is then "off"), and
  // at once when it changed
  if (_chronoChanged || millis() - _chronoLastRunMillis >= 10000)
  {
    _chronoLastRunMillis = millis();
    chronoRun();
  }

  // chrono, Timer or clock source changed during this loop: WPC ALLS pushed to the web pages and WPC published, once
  if (_schedulerPublishNeeded)
  {
    _schedulerPublishNeeded = false;
    JsonDocument json;
    executePalaCmd(F("WPC ALLS"), json);
    _sse.broadcast(json);
    mqttPublishWpc();
  }
}

//------------------------------------------
// Scheduler part of each publish (publishTick), stoveAnswered: the stove answered the GETs of the publish
// Returns false when MQTT is used and the publish of the scheduler state failed
bool WPalaControl::schedulerPublishTick(bool stoveAnswered)
{
  // stove chrono switched on (stove panel, or on at boot or after a restore) while the WPalaControl chrono controls the stove
  if (stoveAnswered && _chronoSource == ChronoSource::WPalaControl)
  {
    bool on;
    if (readStoveChronoOn(on) == Palazzetti::CommandResult::OK && on)
      stoveChronoTakesOver();
  }

  return mqttPublishWpc();
}

//==========================================
// Clock
//==========================================

//------------------------------------------
// Where the time comes from: network time (NTP), then the module clock once NTP is lost (it keeps running, see
// TimeManager::getNtpState), the stove clock when NTP never answered since boot (from the last GET TIME, see executePalaCmd)
WPalaControl::ClockSource WPalaControl::clockSource()
{
  switch (TimeManager::getNtpState())
  {
  case TimeManager::NtpState::Synced:
    return ClockSource::Ntp;
  case TimeManager::NtpState::Lost:
    return ClockSource::Module;
  default:
    return _stoveClockSecond >= 0 ? ClockSource::Stove : ClockSource::None;
  }
}

//------------------------------------------
// Stove clock read (GET TIME: "YYYY-MM-DD HH:MM:SS", weekday 1 Monday..7), kept for when NTP never answered since boot;
// ignored when it isn't a valid time (stove clock never set)
void WPalaControl::clockStoveRead(const char *datetime, uint8_t wday)
{
  if (strlen(datetime) != 19 || atoi(datetime) < 2020 || wday < 1 || wday > 7)
    return;
  _stoveClockSecond = (wday - 1) * 86400L + atoi(datetime + 11) * 3600L + atoi(datetime + 14) * 60 + atoi(datetime + 17);
  _stoveClockReadMillis = millis();
}

//------------------------------------------
// Current second of the week (Monday 00:00:00 = 0), read from the current clock, -1 when the time is unknown
int32_t WPalaControl::clockSecondOfWeek()
{
  switch (clockSource())
  {
  case ClockSource::Ntp:
  case ClockSource::Module:
  {
    time_t now = time(nullptr);
    struct tm tmInfo;
    localtime_r(&now, &tmInfo);
    return ((tmInfo.tm_wday + 6) % 7) * 86400L + tmInfo.tm_hour * 3600L + tmInfo.tm_min * 60 + tmInfo.tm_sec;
  }
  case ClockSource::Stove:
    return (_stoveClockSecond + (millis() - _stoveClockReadMillis) / 1000) % 604800L;
  default:
    return -1;
  }
}

//------------------------------------------
// Current minute of the week (Monday 00:00 = 0), -1 when the time is unknown
int16_t WPalaControl::clockMinuteOfWeek()
{
  int32_t sow = clockSecondOfWeek();
  return sow < 0 ? -1 : sow / 60;
}

//------------------------------------------
// A change of clock source is sent to the web pages and published (WPC ALLS, WPC topic): Home Assistant "Time source", and the
// chrono and Timer texts, which depend on the time being known ("Paused: no time", "On at 12:30")
void WPalaControl::clockRun()
{
  ClockSource source = clockSource();
  if (source == _lastClockSource)
    return;
  _lastClockSource = source;
  _schedulerPublishNeeded = true;
}

//==========================================
// Stove switch
//==========================================

//------------------------------------------
// Switch the stove on or off, only when it isn't already: nothing for a stove in alarm (left as it is) or without on / off.
// Switched on in Fire Stop (still cooling), the stove waits to cool down (status 12), then lights by itself (stove firmware).
void WPalaControl::switchStove(bool on)
{
  Palazzetti::StaticData staticData;
  Palazzetti::StatusData status;
  if (_Pala.getStaticData(staticData) != Palazzetti::CommandResult::OK || _Pala.getStatus(status) != Palazzetti::CommandResult::OK)
  {
    LOG_SERIAL_PRINTF_P(PSTR("Stove switch: not switched %s, stove not answering\n"), on ? "on" : "off");
    return;
  }
  if (staticData.STOVETYPE == 7 || staticData.STOVETYPE == 8)
    return; // no on / off on this stove

  // same rule as the Overview and Home Assistant: on when the status is above 1, except Fire Stop (10)
  bool isOn = status.STATUS > 1 && status.STATUS != 10;
  if (status.STATUS >= 239 || isOn == on)
    return;

  JsonDocument json;
  bool done = executePalaCmd(on ? F("CMD ON") : F("CMD OFF"), json, true, false);
  LOG_SERIAL_PRINTF_P(done ? PSTR("Stove switch: switched %s\n") : PSTR("Stove switch: not switched %s\n"), on ? "on" : "off");
}

//==========================================
// WPalaControl chrono
//==========================================

//------------------------------------------
// chrsrc: 0 the stove chrono, 1 the WPalaControl chrono; chr: see WPalaControlChrono::parseJSON (only the keys present are changed)
bool WPalaControl::parseChronoJSON(JsonVariant json)
{
  JsonVariant chrsrc = json[F("chrsrc")], chr = json[F("chr")];
  if (!chrsrc.isNull() && (!chrsrc.is<uint8_t>() || chrsrc.as<uint8_t>() > (uint8_t)ChronoSource::WPalaControl))
    return false;
  if (!chr.isNull() && !_chrono.parseJSON(chr))
    return false;
  if (!chrsrc.isNull())
    _chronoSource = (ChronoSource)chrsrc.as<uint8_t>();
  return true;
}

//------------------------------------------
// Chrono saved (WPC CJWR: Chrono page, API, MQTT): {"chrsrc":0|1,"chr":{...}}, both optional, only the keys present changed
// (see parseChronoJSON), saved without restarting the application. Nothing changed, the reason in info MSG, when the JSON or
// a value is invalid, or when the WPalaControl chrono is chosen and the stove chrono can't be switched off (stove not answering
// or refusing). "Save & apply": the engine applies the slot in progress again when it or its program changed (a change
// elsewhere in the week leaves the stove as it is)
bool WPalaControl::chronoSave(const String &jsonText, JsonObject &info)
{
  JsonDocument json;
  ChronoSource sourceBefore = _chronoSource;
  if (deserializeJson(json, jsonText) || (json[F("chrsrc")].isNull() && json[F("chr")].isNull()) || !parseChronoJSON(json.as<JsonVariant>()))
  {
    info["MSG"] = F("Invalid chrono");
    return false;
  }

  // the WPalaControl chrono chosen: the stove chrono switched off first, nothing saved when it can't be
  bool stoveChronoOff = sourceBefore == _chronoSource || _chronoSource != ChronoSource::WPalaControl || switchStoveChronoOff();
  if (!stoveChronoOff || !saveConfig())
  {
    // the running configuration back from its file
    setConfigDefaultValues();
    loadConfig();
    info["MSG"] = stoveChronoOff ? F("Chrono hasn't been saved") : F("The stove didn't switch its own chrono off (not answering or refused), nothing changed");
    return false;
  }

  _chronoChanged = true;
  return true;
}

//------------------------------------------
// State of the WPalaControl chrono for the web pages and Home Assistant, from the engine's last run (see chronoRun)
WPalaControl::ChronoState WPalaControl::chronoState()
{
  if (_chronoSource != ChronoSource::WPalaControl || !_chrono.enabled)
    return ChronoState::Off;
  if (_chronoSlotStart == CHRONO_NOT_RUNNING)
    return ChronoState::Paused;
  return _chronoSlotStart < 0 ? ChronoState::Gap : ChronoState::Slot;
}

//------------------------------------------
// WPalaControl chrono engine, called by schedulerRun every 10 seconds. At each change of the slot in progress, or of its program:
//   - a slot starts: its program is applied (setpoint, power, fans), then the stove switched on
//   - a slot ends without another one following: the stove is switched off (offBetweenSlots)
// When the chrono starts running (chosen, switched on, time known again, stove answering, boot), the slot in progress is
// applied; between slots the stove is left as it is until the next change. Paused while the time is unknown or the stove
// never answered since boot: nothing is switched.
// reapplyHourly: the slot settings are applied again every hour (manual changes last until then).
// The settings and the switch are sent once (see switchStove)
void WPalaControl::chronoRun()
{
  int16_t mow = clockMinuteOfWeek();
  int16_t slotStart = CHRONO_NOT_RUNNING;
  uint32_t prog = 0;
  if (_chronoSource == ChronoSource::WPalaControl && _chrono.enabled && _Pala.isInitialized() && mow >= 0)
  {
    slotStart = _chrono.slotStartAt(mow);
    if (slotStart >= 0)
      prog = _chrono.programOfSlot(slotStart)->fingerprint();
  }

  bool slotChanged = slotStart != _chronoSlotStart || prog != _chronoSlotProg;
  bool wasRunning = _chronoSlotStart != CHRONO_NOT_RUNNING;
  _chronoSlotStart = slotStart;
  _chronoSlotProg = prog;

  // a slot starts, its program changed, or its settings are due again (reapplyHourly): program applied, stove switched on
  if (slotStart >= 0 && (slotChanged || (_chrono.reapplyHourly && millis() - _chronoLastApplyMillis >= 3600000UL)))
  {
    chronoApplyProgram(*_chrono.programOfSlot(slotStart));
    switchStove(true);
  }
  // a slot ends without another one following
  else if (slotChanged && slotStart == -1 && wasRunning && _chrono.offBetweenSlots)
    switchStove(false);

  // state sent to the web pages and published when the slot changes, or the chrono or the chrono in use changed (they change
  // the state without changing the slot, e.g. a paused chrono switched off)
  if (slotChanged || _chronoChanged)
    _schedulerPublishNeeded = true;
  _chronoChanged = false;
}

//------------------------------------------
// Apply the settings of a program (start of a slot, Save & apply, reapplyHourly), before the stove is switched on:
// setpoint, then power, room fan, fan 3 and fan 4. A setting left as it is (KEEP) is not sent, nor one the stove doesn't have
// (same capability tests as the Home Assistant discovery). Each command is sent through executePalaCmd, so its result is
// published like a command from the web page or MQTT. A command that fails is not retried: the settings are sent again
// at the next slot, or within the hour with reapplyHourly
void WPalaControl::chronoApplyProgram(const WPalaControlChrono::Program &prog)
{
  // counted even if the stove doesn't answer: reapplyHourly then tries again in an hour, not every 10 seconds
  _chronoLastApplyMillis = millis();

  // stove capabilities (read once from the stove, then kept by the Palazzetti library)
  Palazzetti::StaticData staticData;
  if (_Pala.getStaticData(staticData) != Palazzetti::CommandResult::OK)
    return;

  LOG_SERIAL_PRINTF_P(PSTR("WPalaControl chrono: program %s\n"), prog.name);

  char cmd[24];
  JsonDocument json; // answer of each command (not used, only published)

  // setpoint (always set, the program stores it in tenths of °C): 0.2° steps (SET STPF 20.4) when the "0.2° setpoint step"
  // option is on and the stove supports it (FLUID == 0), otherwise rounded to the nearest whole degree (SET SETP 20)
  if (_fineSetPoint && staticData.FLUID == 0)
    snprintf_P(cmd, sizeof(cmd), PSTR("SET STPF %u.%u"), prog.setp / 10, prog.setp % 10);
  else
    snprintf_P(cmd, sizeof(cmd), PSTR("SET SETP %u"), (prog.setp + 5) / 10);
  executePalaCmd(cmd, json, true);

  // heating power 1..5 (no power on STOVETYPE 8)
  if (prog.power != WPalaControlChrono::KEEP && staticData.STOVETYPE != 8)
  {
    snprintf_P(cmd, sizeof(cmd), PSTR("SET POWR %u"), prog.power);
    executePalaCmd(cmd, json, true);
  }
  // room fan 0..7 (0 Off, 6 High, 7 Auto), when the stove has one (FAN2TYPE > 1)
  if (prog.fan != WPalaControlChrono::KEEP && staticData.FAN2TYPE > 1)
  {
    snprintf_P(cmd, sizeof(cmd), PSTR("SET RFAN %u"), prog.fan);
    executePalaCmd(cmd, json, true);
  }

  // fan 3 when FAN2TYPE > 3, fan 4 when FAN2TYPE > 2 (fan order is not the expected one, same tests as the Home Assistant discovery)
  bool fan3 = prog.fan3 != WPalaControlChrono::KEEP && staticData.FAN2TYPE > 3;
  bool fan4 = prog.fan4 != WPalaControlChrono::KEEP && staticData.FAN2TYPE > 2;
  if (!fan3 && !fan4)
    return;
  // fan 3 and fan 4 0..5: their limits come from the stove
  Palazzetti::AllStatusData allStatus;
  bool fanLimits = _Pala.getAllStatus(false, allStatus) == Palazzetti::CommandResult::OK;
  if (fan3)
  {
    snprintf_P(cmd, sizeof(cmd), PSTR("SET FN3L %u"), (fanLimits && allStatus.FANLMINMAX[3] == 1 && prog.fan3) ? 1 : prog.fan3);
    executePalaCmd(cmd, json, true);
  }
  if (fan4)
  {
    snprintf_P(cmd, sizeof(cmd), PSTR("SET FN4L %u"), (fanLimits && allStatus.FANLMINMAX[5] == 1 && prog.fan4) ? 1 : prog.fan4);
    executePalaCmd(cmd, json, true);
  }
}

//==========================================
// Only one chrono controls the stove
//==========================================

//------------------------------------------
// Stove chrono on: bit 0 of 0x207e (see Palazzetti::setChronoStatus), read directly as GET CHRD reads the whole chrono
Palazzetti::CommandResult WPalaControl::readStoveChronoOn(bool &on)
{
  uint16_t chronoStatus;
  Palazzetti::CommandResult res = _Pala.readData(0x207e, true, &chronoStatus);
  on = chronoStatus & 1;
  return res;
}

//------------------------------------------
// The stove chrono switched off when the WPalaControl chrono is chosen (see chronoSave), as both would switch the stove, once:
// false when the stove doesn't answer or refuses (the choice is then not saved)
bool WPalaControl::switchStoveChronoOff()
{
  bool on;
  if (readStoveChronoOn(on) != Palazzetti::CommandResult::OK)
    return false;
  if (!on)
    return true;

  JsonDocument json;
  if (!executePalaCmd(F("SET CSST 0"), json, true))
    return false;
  LOG_SERIAL_PRINTLN(F("WPalaControl chrono chosen: stove chrono switched off"));
  return true;
}

//------------------------------------------
// The stove chrono was switched on (SET CSST, stove panel) while the WPalaControl chrono controls the stove: both would switch the
// stove, so the stove chrono becomes the one used (saved; the engine stops at the next loop and publishes it)
void WPalaControl::stoveChronoTakesOver()
{
  if (_chronoSource != ChronoSource::WPalaControl)
    return;

  _chronoSource = ChronoSource::Stove;
  _chronoChanged = true;
  saveConfig();
  LOG_SERIAL_PRINTLN(F("Stove chrono switched on: WPalaControl chrono no longer used"));
}

//==========================================
// Timer
//==========================================

//------------------------------------------
// Timer set (replaces the one running): the stove switched on or off after that many minutes
void WPalaControl::timerStart(TimerAction action, uint16_t minutes)
{
  _timerAction = action;
  _timerStartMillis = millis();
  _timerDurationMillis = minutes * 60000UL;
  LOG_SERIAL_PRINTF_P(PSTR("Timer: stove %s in %u min\n"), action == TimerAction::On ? "on" : "off", minutes);
  _schedulerPublishNeeded = true;
}

//------------------------------------------
// Timer ended: the stove is switched (see switchStove)
void WPalaControl::timerRun()
{
  if (_timerAction == TimerAction::None || millis() - _timerStartMillis < _timerDurationMillis)
    return;

  TimerAction action = _timerAction;
  _timerAction = TimerAction::None;
  LOG_SERIAL_PRINTLN(action == TimerAction::On ? F("Timer: switching the stove on") : F("Timer: switching the stove off"));
  switchStove(action == TimerAction::On);
  _schedulerPublishNeeded = true;
}

//------------------------------------------
void WPalaControl::timerCancel()
{
  if (_timerAction == TimerAction::None)
    return;

  _timerAction = TimerAction::None;
  LOG_SERIAL_PRINTLN(F("Timer cancelled"));
  _schedulerPublishNeeded = true;
}

//------------------------------------------
// Time left before the running Timer ends
unsigned long WPalaControl::timerLeftMillis()
{
  unsigned long elapsed = millis() - _timerStartMillis;
  return elapsed >= _timerDurationMillis ? 0 : _timerDurationMillis - elapsed;
}

//------------------------------------------
// The Timer, as key of parent, for WPC ALLS, TMRD and TMWR ("TIMER"): {"ACTION": 0 off | 1 on,
// "LEFT": seconds, "END": minute of the week it ends, -1 time unknown}, null when no Timer runs
void WPalaControl::timerFillJSON(JsonVariant parent, const __FlashStringHelper *key)
{
  if (_timerAction == TimerAction::None)
  {
    parent[key] = nullptr;
    return;
  }
  JsonObject tmr = parent[key].to<JsonObject>();
  tmr[F("ACTION")] = _timerAction == TimerAction::On ? 1 : 0;
  tmr[F("LEFT")] = (timerLeftMillis() + 999) / 1000;
  tmr[F("END")] = timerEndMinuteOfWeek();
}

//------------------------------------------
// When the running Timer ends, as a minute of the week of the current clock (from seconds: the same minute at every call),
// -1 when the time is unknown or no Timer runs
int16_t WPalaControl::timerEndMinuteOfWeek()
{
  int32_t sow = clockSecondOfWeek();
  if (_timerAction == TimerAction::None || sow < 0)
    return -1;
  return ((sow + timerLeftMillis() / 1000) / 60) % 10080;
}

//==========================================
// Publish
//==========================================

// names of ClockSource and ChronoState, strings separated by \0 in flash (a PROGMEM array: PSTR strings can be merged at
// their \0 by the linker): codes for WPC ALLS, texts for Home Assistant
static const char CLOCK_SOURCE_CODES[] PROGMEM = "none\0ntp\0wpalacontrol\0stove";
static const char CLOCK_SOURCE_TEXTS[] PROGMEM = "Unknown\0Network time\0WPalaControl clock\0Stove clock";
static const char CHRONO_STATE_CODES[] PROGMEM = "off\0paused\0gap\0slot";

// n-th string of such a list (names of an enum without their pointer table in RAM)
static const __FlashStringHelper *flashListItem(PGM_P list, uint8_t n)
{
  while (n--)
    list += strlen_P(list) + 1;
  return FPSTR(list);
}

//------------------------------------------
// Scheduler state, answer of WPC ALLS, also pushed to the web pages when it changes (see schedulerRun):
//   CLOCKSRC: where the time comes from: "ntp", "wpalacontrol" (module clock, NTP lost), "stove" (NTP never reached), "none"
//   CLOCKMOW: current minute of the week of that clock (Monday 00:00 = 0), -1 unknown
//   CHRSRC:   chrono controlling the stove: 0 the stove chrono (its on / off: CHRSTATUS of GET ALLS), 1 the WPalaControl chrono
//   CHRON:    WPalaControl chrono on (1) or off (0)
//   CHRST:    WPalaControl chrono state: "off" (off or not in use), "paused", "gap" (between slots), "slot"
//   CHRPROG:  program of the slot in progress, null outside a slot
//   TIMER:    the Timer (see timerFillJSON)
// Local values only, nothing read from the stove
void WPalaControl::schedulerFillJSON(JsonVariant json)
{
  json[F("CLOCKSRC")] = flashListItem(CLOCK_SOURCE_CODES, (uint8_t)clockSource());
  json[F("CLOCKMOW")] = clockMinuteOfWeek();
  json[F("CHRSRC")] = (uint8_t)_chronoSource;
  json[F("CHRON")] = _chrono.enabled ? 1 : 0;
  ChronoState state = chronoState();
  json[F("CHRST")] = flashListItem(CHRONO_STATE_CODES, (uint8_t)state);
  const WPalaControlChrono::Program *prog = state == ChronoState::Slot ? _chrono.programOfSlot(_chronoSlotStart) : nullptr;
  if (prog)
    json[F("CHRPROG")] = prog->name;
  else
    json[F("CHRPROG")] = nullptr;
  timerFillJSON(json, F("TIMER"));
}

//------------------------------------------
// Publish the scheduler state (category WPC: values of WPalaControl, not a Palazzetti category, all in each message;
// Home Assistant "Time source", "Current program", "Chrono", "Timer" and "Set timer"):
//   CLOCK_SOURCE:   where the time comes from: "Network time", "WPalaControl clock", "Stove clock", "Unknown"
//   CHRONO_PROGRAM: program of the slot in progress, "Between slots", "Paused" ("Paused: no time" while the time is unknown),
//                   "Chrono off", or "Stove chrono" when the stove chrono is used
//   CHRONO_ENABLED: the chrono in use (stove or WPalaControl) on (1) or off (0), Home Assistant "Chrono" switch; the
//                   stove chrono is read from the stove, only while it answered its last command (no timeout for every
//                   Timer or chrono change while it doesn't), not published when it isn't read
//   TIMER:          what the Timer will do, Home Assistant "Timer" sensor: "On at 12:30", "Off at 06:30 tomorrow" ("On in
//                   45 min" while the time is unknown), "No timer" (the Timer as values: TIMER of the WPC commands)
//   TIMER_PRESET:   preset delay of the Timer, Home Assistant "Set timer" select: "No timer", "On in 1 h"... ("Other" for
//                   another delay)
// (keys at most 15 characters: the topic buffer of mqttPublishData is sized for "/TIME/STOVE_DATETIME")
// Returns false when MQTT is used and the publish failed
bool WPalaControl::mqttPublishWpc()
{
  if (_ha.protocol != HaProtocol::Mqtt)
    return true;
  if (!_mqttMan.connected())
    return false;

  JsonDocument json;
  JsonObject data = json["DATA"].to<JsonObject>();
  const WPalaControlChrono::Program *prog;

  data[F("CLOCK_SOURCE")] = flashListItem(CLOCK_SOURCE_TEXTS, (uint8_t)clockSource());

  bool stoveChronoOn;
  if (_chronoSource == ChronoSource::WPalaControl)
    data[F("CHRONO_ENABLED")] = _chrono.enabled ? 1 : 0;
  else if (_stoveConnected && readStoveChronoOn(stoveChronoOn) == Palazzetti::CommandResult::OK)
    data[F("CHRONO_ENABLED")] = stoveChronoOn ? 1 : 0;

  switch (chronoState())
  {
  case ChronoState::Off:
    data[F("CHRONO_PROGRAM")] = _chronoSource == ChronoSource::Stove ? F("Stove chrono") : F("Chrono off");
    break;
  case ChronoState::Paused:
    data[F("CHRONO_PROGRAM")] = clockSource() == ClockSource::None ? F("Paused: no time") : F("Paused");
    break;
  case ChronoState::Gap:
    data[F("CHRONO_PROGRAM")] = F("Between slots");
    break;
  case ChronoState::Slot: // program not found only between a change of the chrono and the next run of the engine
    prog = _chrono.programOfSlot(_chronoSlotStart);
    if (prog)
      data[F("CHRONO_PROGRAM")] = prog->name;
    break;
  }

  if (_timerAction == TimerAction::None)
  {
    data[F("TIMER")] = F("No timer");
    data[F("TIMER_PRESET")] = F("No timer");
  }
  else
  {
    char action[4]; // copied from flash
    strcpy_P(action, _timerAction == TimerAction::On ? PSTR("On") : PSTR("Off"));

    int16_t end = timerEndMinuteOfWeek(), now = clockMinuteOfWeek();
    char text[24];
    if (end < 0)
      snprintf_P(text, sizeof(text), PSTR("%s in %lu min"), action, (timerLeftMillis() + 59999) / 60000);
    else
      snprintf_P(text, sizeof(text), end / 1440 != now / 1440 ? PSTR("%s at %02u:%02u tomorrow") : PSTR("%s at %02u:%02u"), action, end % 1440 / 60, end % 60);
    data[F("TIMER")] = text;

    // option of the "Set timer" select matching the Timer (its whole delay: 30 min, 1, 2, 4 or 8 h)
    uint16_t minutes = _timerDurationMillis / 60000;
    if (minutes != 30 && minutes != 60 && minutes != 120 && minutes != 240 && minutes != 480)
      data[F("TIMER_PRESET")] = F("Other");
    else
    {
      snprintf_P(text, sizeof(text), minutes < 60 ? PSTR("%s in %u min") : PSTR("%s in %u h"), action, minutes < 60 ? minutes : minutes / 60);
      data[F("TIMER_PRESET")] = text;
    }
  }

  return mqttPublishData(F("WPC"), json);
}

//------------------------------------------
// Home Assistant entities of the scheduler, reading the WPC topic (see mqttPublishWpc): Time source for the WPalaControl
// device (stoveDevice false), Current program, Chrono, and for stoves with on / off Timer and Set timer for the stove device
void WPalaControl::mqttAddSchedulerHassEntities(HassDevice &hassDevice, bool stoveDevice, bool hasOnOff /* = false */)
{
  JsonDocument json;

  if (!stoveDevice)
  {
    // Time source sensor: where the WPalaControl time comes from
    deserializeJson(json, F("{"
                            "\"default_entity_id\":\"sensor." CUSTOM_APP_MODEL "_time_source\","
                            "\"entity_category\":\"diagnostic\","
                            "\"icon\":\"mdi:clock-check-outline\","
                            "\"name\":\"Time source\","
                            "\"object_id\":\"" CUSTOM_APP_MODEL "_time_source\""
                            "}"));
    json[F("state_topic")] = hassStateTopic(F("WPC"), F("CLOCK_SOURCE"));
    hassSetValueTemplate(json, F("CLOCK_SOURCE"));
    hassDevice.addEntity(json, F("sensor"), F("TimeSource"));
    return;
  }

  // stove device: chrono entities
  // prepare payload for the Current program sensor: program of the slot in progress, "Between slots", "Paused", "Chrono off" or
  // "Stove chrono"
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_current_program\","
                          "\"icon\":\"mdi:calendar-clock\","
                          "\"name\":\"Current program\","
                          "\"object_id\":\"stove_current_program\""
                          "}"));
  json[F("state_topic")] = hassStateTopic(F("WPC"), F("CHRONO_PROGRAM"));
  hassSetValueTemplate(json, F("CHRONO_PROGRAM"));
  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("CurrentProgram"));

  // prepare payload for the Chrono switch: chrono in use (stove or WPalaControl) on or off
  deserializeJson(json, F("{"
                          "\"command_topic\":\"~/cmd\","
                          "\"default_entity_id\":\"switch.stove_chrono\","
                          "\"icon\":\"mdi:calendar-clock\","
                          "\"name\":\"Chrono\","
                          "\"object_id\":\"stove_chrono\","
                          "\"payload_off\":\"WPC+CHWR+0\","
                          "\"payload_on\":\"WPC+CHWR+1\","
                          "\"state_off\":\"0\","
                          "\"state_on\":\"1\""
                          "}"));
  json[F("state_topic")] = hassStateTopic(F("WPC"), F("CHRONO_ENABLED"));
  hassSetValueTemplate(json, F("CHRONO_ENABLED"));
  // add to the stove device
  hassDevice.addEntity(json, F("switch"), F("CHRONO"));

  // stove device: Timer entities, for stoves with on / off
  if (!hasOnOff)
    return;

  // prepare payload for the Timer sensor: "On at 12:30", "Off at 06:30 tomorrow", "No timer"
  deserializeJson(json, F("{"
                          "\"default_entity_id\":\"sensor.stove_timer\","
                          "\"icon\":\"mdi:timer-outline\","
                          "\"name\":\"Timer\","
                          "\"object_id\":\"stove_timer\""
                          "}"));
  json[F("state_topic")] = hassStateTopic(F("WPC"), F("TIMER"));
  hassSetValueTemplate(json, F("TIMER"));
  // add to the stove device
  hassDevice.addEntity(json, F("sensor"), F("TIMER"));

  // prepare payload for the Set timer select: "No timer" cancels, "On in 1 h"... starts a Timer (minutes from the option text);
  // "Other": a Timer with another delay (set on the Overview or through the API, sends nothing)
  deserializeJson(json, F("{"
                          "\"command_template\":\"{% if value == 'No timer' %}WPC+TMWR+0+0{% elif value != 'Other' %}{% set p = value.split(' ') %}"
                          "WPC+TMWR+{{ 1 if p[0] == 'On' else 0 }}+{{ (p[2] | int) * (60 if p[3] == 'h' else 1) }}{% endif %}\","
                          "\"command_topic\":\"~/cmd\","
                          "\"default_entity_id\":\"select.stove_set_timer\","
                          "\"icon\":\"mdi:timer-edit-outline\","
                          "\"name\":\"Set timer\","
                          "\"object_id\":\"stove_set_timer\","
                          "\"options\":[\"No timer\",\"On in 30 min\",\"On in 1 h\",\"On in 2 h\",\"On in 4 h\",\"On in 8 h\","
                          "\"Off in 30 min\",\"Off in 1 h\",\"Off in 2 h\",\"Off in 4 h\",\"Off in 8 h\",\"Other\"]"
                          "}"));
  json[F("state_topic")] = hassStateTopic(F("WPC"), F("TIMER_PRESET"));
  hassSetValueTemplate(json, F("TIMER_PRESET"));
  // add to the stove device
  hassDevice.addEntity(json, F("select"), F("TIMER_SET"));
}

//==========================================
// Commands
//==========================================

//------------------------------------------
// Commands of WPalaControl itself, nothing sent to the stove: WPC, not a Palazzetti verb, so they can't be taken for
// native commands nor collide with a future one
//   WPC ALLS                   scheduler state: clock, chrono in use, WPalaControl chrono state and program, Timer
//                              (see schedulerFillJSON); also pushed to the web pages when it changes
//   WPC TMRD                   Timer read
//   WPC TMWR <0|1> <minutes>   Timer set: the stove switched off (0) or on (1) after 1..1440 minutes; WPC TMWR 0 0 cancels it
//   WPC CHWR <0|1>             chrono in use switched off (0) or on (1): here the WPalaControl one (the stove one: sent as
//                              SET CSST, see executePalaCmd)
//   WPC CJRD                   chrono read: {"chrsrc":0|1,"chr":{...}} (see chronoSave)
//   WPC CJWR <json>            chrono saved, same JSON as WPC CJRD, only the keys present changed (see chronoSave): about
//                              1.1 KB at most (8 programs, 8 slots every day); through MQTT, '+' is read as a space (as in
//                              every command)
// The Timer commands answer the Timer: TIMER (see timerFillJSON)
Palazzetti::CommandResult WPalaControl::executeLocalCmd(const String &cmd, JsonObject &data, JsonObject &info, bool &cmdProcessed, uint8_t cmdParamNumber, const uint16_t *cmdParams)
{
  if (cmd == F("WPC ALLS"))
  {
    cmdProcessed = true;
    schedulerFillJSON(data);
    return Palazzetti::CommandResult::OK;
  }

  if (cmd == F("WPC TMRD"))
  {
    cmdProcessed = true;
    timerFillJSON(data, F("TIMER"));
    return Palazzetti::CommandResult::OK;
  }

  if (cmd.startsWith(F("WPC TMWR ")))
  {
    cmdProcessed = true;
    if (!requireParams(info, cmdParamNumber, cmdParams, 2, 1440) || !paramInRange(info, cmdParams, 0, 1))
      return Palazzetti::CommandResult::ERROR;
    // 0 minutes only to cancel (WPC TMWR 0 0)
    if (!cmdParams[1] && cmdParams[0])
    {
      info["MSG"] = F("Incorrect Parameter Value : 0");
      return Palazzetti::CommandResult::ERROR;
    }
    if (cmdParams[1])
      timerStart(cmdParams[0] ? TimerAction::On : TimerAction::Off, cmdParams[1]);
    else
      timerCancel();
    timerFillJSON(data, F("TIMER"));
    return Palazzetti::CommandResult::OK;
  }

  if (cmd == F("WPC CJRD"))
  {
    cmdProcessed = true;
    data[F("chrsrc")] = (uint8_t)_chronoSource;
    _chrono.fillJSON(data[F("chr")].to<JsonObject>());
    return Palazzetti::CommandResult::OK;
  }

  if (cmd.startsWith(F("WPC CJWR ")))
  {
    cmdProcessed = true;
    return chronoSave(cmd.substring(9), info) ? Palazzetti::CommandResult::OK : Palazzetti::CommandResult::ERROR;
  }

  if (cmd.startsWith(F("WPC CHWR ")))
  {
    // stove chrono in use: not processed here, executePalaCmd sends it to the stove as SET CSST
    if (_chronoSource != ChronoSource::WPalaControl)
      return Palazzetti::CommandResult::ERROR;

    // WPalaControl chrono switched off (0) or on (1), saved
    cmdProcessed = true;
    if (!requireParams(info, cmdParamNumber, cmdParams, 1, 1))
      return Palazzetti::CommandResult::ERROR;

    bool enabled = cmdParams[0];
    if (_chrono.enabled == enabled)
      return Palazzetti::CommandResult::OK;
    _chrono.enabled = enabled;
    if (!saveConfig())
    {
      _chrono.enabled = !enabled;
      info["MSG"] = F("Chrono hasn't been saved");
      return Palazzetti::CommandResult::ERROR;
    }

    // the engine runs at the next loop and publishes the change of state (see chronoRun)
    _chronoChanged = true;
    return Palazzetti::CommandResult::OK;
  }

  return Palazzetti::CommandResult::ERROR; // not a WPalaControl command
}
