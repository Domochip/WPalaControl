#include "WPalaControl.h"

// Scheduler of WPalaControl: what switches the stove at a given time, without a user
//
// Clock (clockSource): the time comes from NTP, then from the module clock once NTP is lost, or from the stove clock when NTP
// never answered since boot; the scheduler works with the minute of the week (Monday 00:00 = 0).
//
// Stove switch (stoveSwitchRequest): switching the stove on or off for the engine or the Timer, retried every 30 seconds while
// the stove doesn't answer or refuses (5 minutes), or is in Fire Stop before switching on (1 hour). A user switching the stove
// drops it (userSwitchedStove), and cancels a Timer switching it the same way.
//
// WPalaControl chrono (chronoRun, every 10 seconds): weekly schedule of slots and programs (data: WPalaControlChrono). When
// the slot in progress or its program changes: the program is applied (setpoint, power, fans) and the stove switched on; at
// the end of a slot not followed by another one, the stove is switched off (option). Only one chrono switches the stove:
// choosing the WPalaControl chrono switches the stove chrono off (switchStoveChronoOff), switching the stove chrono on gives
// it back (stoveChronoTakesOver).
//
// Timer (timerRun): switches the stove on or off once, after a delay counted by the module.
//
// Changes are sent to the web pages and published (mqttPublishWpcl) once, at the end of the loop (_chronoPublishNeeded, see
// appRun).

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
// A change of clock source is sent to the web pages and published: Home Assistant "Time source", and the chrono and Timer
// texts, which depend on the time being known ("Paused: no time", "On at 12:30")
void WPalaControl::clockRun()
{
  ClockSource source = clockSource();
  if (source == _lastClockSource)
    return;
  _lastClockSource = source;

  _chronoPublishNeeded = true;
  if (_ha.protocol == HaProtocol::Mqtt && _mqttMan.connected())
    mqttPublishAllStatus(_mqttMan);
}

//==========================================
// Stove switch
//==========================================

//------------------------------------------
// Switch the stove on or off for the engine or the Timer (new request, or a retry of the one in progress): tried right away,
// kept to be tried again (see stoveSwitchRetry) when it isn't done
void WPalaControl::stoveSwitchRequest(StoveSwitch target, SwitchOwner owner)
{
  bool newRequest = _switchPending != target;
  _switchOwner = owner;
  _switchLastTryMillis = millis();
  StoveSwitchResult result = switchStove(target == StoveSwitch::On);
  if (result == StoveSwitchResult::Done)
  {
    _switchPending = StoveSwitch::None;
    return;
  }

  // new request, or Fire Stop started or ended: its own limit starts (see stoveSwitchRetry)
  bool fireStop = result == StoveSwitchResult::FireStop;
  if (newRequest || fireStop != _switchFireStop)
    _switchSinceMillis = millis();
  _switchFireStop = fireStop;
  _switchPending = target;
}

//------------------------------------------
// Switch not done yet (see stoveSwitchRequest): tried again every 30 seconds (called by chronoRun every 10 seconds), given up
// after 5 minutes (stove not answering, command refused) or 1 hour in Fire Stop
void WPalaControl::stoveSwitchRetry()
{
  if (_switchPending == StoveSwitch::None || millis() - _switchLastTryMillis < 30000UL)
    return;

  if (millis() - _switchSinceMillis >= (_switchFireStop ? 3600000UL : 300000UL))
  {
    LOG_SERIAL_PRINTLN(_switchFireStop ? F("WPalaControl chrono: stove not switched on, still in Fire Stop after 1 hour, given up")
                                       : F("WPalaControl chrono: stove not switched, given up after 5 minutes"));
    _switchPending = StoveSwitch::None;
    return;
  }

  stoveSwitchRequest(_switchPending, _switchOwner);
}

//------------------------------------------
// Switch the stove on or off, only when it isn't already. Done when there is nothing more to do: switched, already in that
// state, an alarm (left as it is), or a stove without on / off. Failed: the stove not answering, the command refused.
// FireStop: a stove in Fire Stop (still cooling) to be switched on
WPalaControl::StoveSwitchResult WPalaControl::switchStove(bool on)
{
  Palazzetti::StaticData staticData;
  if (_Pala.getStaticData(staticData) != Palazzetti::CommandResult::OK)
    return StoveSwitchResult::Failed;
  if (staticData.STOVETYPE == 7 || staticData.STOVETYPE == 8)
    return StoveSwitchResult::Done; // no on / off on this stove

  Palazzetti::StatusData status;
  if (_Pala.getStatus(status) != Palazzetti::CommandResult::OK)
    return StoveSwitchResult::Failed;

  // same rule as the Overview and Home Assistant: on when the status is above 1, except Fire Stop (10)
  bool isOn = status.STATUS > 1 && status.STATUS != 10;
  if (status.STATUS >= 239 || isOn == on)
    return StoveSwitchResult::Done;
  if (on && status.STATUS == 10)
    return StoveSwitchResult::FireStop; // switched on once cooled down

  JsonDocument json;
  bool done = executePalaCmd(on ? F("CMD ON") : F("CMD OFF"), json, true, false);
  if (done)
    LOG_SERIAL_PRINTLN(on ? F("WPalaControl chrono: stove switched on") : F("WPalaControl chrono: stove switched off"));
  else
    LOG_SERIAL_PRINTLN(on ? F("WPalaControl chrono: stove not switched on, tried again in 30 seconds") : F("WPalaControl chrono: stove not switched off, tried again in 30 seconds"));
  return done ? StoveSwitchResult::Done : StoveSwitchResult::Failed;
}

//------------------------------------------
// A Timer switching the stove the same way is cancelled (done), one switching it the other way is kept; a switch of the chrono
// or the Timer still being tried again is dropped (it would undo this one)
void WPalaControl::userSwitchedStove(StoveSwitch target)
{
  if (_timerAction == target)
    timerCancel();
  _switchPending = StoveSwitch::None;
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
void WPalaControl::chronoConfigApplied()
{
  _stoveChronoOffPending = _chronoSource == ChronoSource::WPalaControl;
  _stoveChronoOffLastTryMillis = millis() - 30000UL; // tried at once
  _chronoLastRunMillis = millis() - 10000UL;          // evaluated at the next loop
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
// WPalaControl chrono engine, called by appRun every 10 seconds. At each change of the slot in progress, or of its program:
//   - a slot starts: its program is applied (setpoint, power, fans), then the stove switched on
//   - a slot ends without another one following: the stove is switched off (offBetweenSlots)
// When the chrono starts running (chosen, switched on, time known again, boot), the slot in progress is applied; between slots
// the stove is left as it is until the next change. Paused while the time is unknown: nothing is switched.
// reapplyHourly: the slot settings are applied again every hour (manual changes last until then).
// The settings are sent once; switching the stove on or off is tried again until done (see stoveSwitchRetry)
void WPalaControl::chronoRun()
{
  int16_t mow = clockMinuteOfWeek();
  int16_t slotStart = CHRONO_NOT_RUNNING;
  uint32_t prog = 0;
  if (_chronoSource == ChronoSource::WPalaControl && _chrono.enabled && _Pala.isInitialized() && !_stoveChronoOffPending && mow >= 0)
  {
    slotStart = _chrono.slotStartAt(mow);
    if (slotStart >= 0)
      prog = _chrono.programOfSlot(slotStart)->fingerprint();
  }

  bool slotChanged = slotStart != _chronoSlotStart || prog != _chronoSlotProg;
  if (slotChanged)
  {
    bool wasRunning = _chronoSlotStart != CHRONO_NOT_RUNNING;
    _chronoSlotStart = slotStart;
    _chronoSlotProg = prog;
    // a switch of the engine still being retried is dropped: the new slot decides (one of the Timer is kept, unless the
    // new slot switches the stove itself)
    if (_switchOwner == SwitchOwner::Engine)
      _switchPending = StoveSwitch::None;
    if (slotStart >= 0)
    {
      chronoApplyProgram(*_chrono.programOfSlot(slotStart));
      stoveSwitchRequest(StoveSwitch::On, SwitchOwner::Engine);
    }
    else if (slotStart == -1 && wasRunning && _chrono.offBetweenSlots)
      stoveSwitchRequest(StoveSwitch::Off, SwitchOwner::Engine);
  }
  else if (slotStart >= 0 && _chrono.reapplyHourly && millis() - _chronoLastApplyMillis >= 3600000UL)
  {
    chronoApplyProgram(*_chrono.programOfSlot(slotStart));
    // switched on again, unless a switch of the Timer is still being tried again (only a new slot replaces it)
    if (_switchPending == StoveSwitch::None || _switchOwner == SwitchOwner::Engine)
      stoveSwitchRequest(StoveSwitch::On, SwitchOwner::Engine);
  }

  // a switch not done yet tried again (nothing when it was just asked)
  stoveSwitchRetry();

  // status sent to the web pages and published when the slot, the state or the chrono in use changes
  ChronoState state = chronoState();
  if (slotChanged || state != _chronoLastState || _chronoSource != _chronoLastSource)
  {
    _chronoLastState = state;
    _chronoLastSource = _chronoSource;
    _chronoPublishNeeded = true;
  }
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
// Only one chrono switches the stove
//==========================================

//------------------------------------------
Palazzetti::CommandResult WPalaControl::readStoveChronoOn(bool &on)
{
  uint16_t chronoStatus;
  Palazzetti::CommandResult res = _Pala.readData(0x207e, true, &chronoStatus);
  on = chronoStatus & 1;
  return res;
}

//------------------------------------------
// When the WPalaControl chrono runs the stove (chosen on the Chrono page, configuration restored, boot), the stove chrono
// is switched off, as both would switch the stove. Tried again every 30 seconds while the stove doesn't answer or refuses
// (the WPalaControl chrono stays paused until then); dropped when the stove chrono is chosen again.
void WPalaControl::switchStoveChronoOff()
{
  _stoveChronoOffLastTryMillis = millis();

  if (_chronoSource != ChronoSource::WPalaControl)
  {
    _stoveChronoOffPending = false;
    return;
  }

  bool on;
  if (readStoveChronoOn(on) != Palazzetti::CommandResult::OK)
    return;

  JsonDocument json;
  if (!on)
    _stoveChronoOffPending = false;
  else if (executePalaCmd(F("SET CSST 0"), json, true))
  {
    _stoveChronoOffPending = false;
    LOG_SERIAL_PRINTLN(F("WPalaControl chrono runs the stove: stove chrono switched off"));
  }
}

//------------------------------------------
// The stove chrono was switched on (SET CSST, stove panel) while the WPalaControl chrono runs the stove: both would switch the
// stove, so the stove chrono becomes the one used (saved; the engine stops at its next run and publishes it)
void WPalaControl::stoveChronoTakesOver()
{
  if (_chronoSource != ChronoSource::WPalaControl)
    return;

  _chronoSource = ChronoSource::Stove;
  saveConfig();
  LOG_SERIAL_PRINTLN(F("Stove chrono switched on: WPalaControl chrono no longer used"));
}

//==========================================
// Timer
//==========================================

//------------------------------------------
// Timer set (replaces the one running): the stove switched on or off after that many minutes
void WPalaControl::timerStart(StoveSwitch action, uint16_t minutes)
{
  _timerAction = action;
  _timerStartMillis = millis();
  _timerDurationMillis = minutes * 60000UL;
  LOG_SERIAL_PRINTF_P(PSTR("Timer: stove %s in %u min\n"), action == StoveSwitch::On ? "on" : "off", minutes);
  _chronoPublishNeeded = true;
}

//------------------------------------------
// Timer ended: the stove is switched through the engine (tried again until done, see stoveSwitchRequest)
void WPalaControl::timerRun()
{
  if (_timerAction == StoveSwitch::None || millis() - _timerStartMillis < _timerDurationMillis)
    return;

  StoveSwitch action = _timerAction;
  _timerAction = StoveSwitch::None;
  LOG_SERIAL_PRINTLN(action == StoveSwitch::On ? F("Timer: switching the stove on") : F("Timer: switching the stove off"));
  stoveSwitchRequest(action, SwitchOwner::Timer);
  _chronoPublishNeeded = true;
}

//------------------------------------------
void WPalaControl::timerCancel()
{
  if (_timerAction == StoveSwitch::None)
    return;

  _timerAction = StoveSwitch::None;
  LOG_SERIAL_PRINTLN(F("Timer cancelled"));
  _chronoPublishNeeded = true;
}

//------------------------------------------
// Time left before the running Timer ends
unsigned long WPalaControl::timerLeftMillis()
{
  unsigned long elapsed = millis() - _timerStartMillis;
  return elapsed >= _timerDurationMillis ? 0 : _timerDurationMillis - elapsed;
}

//------------------------------------------
// When the running Timer ends, as a minute of the week of the current clock (from seconds: the same minute at every call),
// -1 when the time is unknown or no Timer runs
int16_t WPalaControl::timerEndMinuteOfWeek()
{
  int32_t sow = clockSecondOfWeek();
  if (_timerAction == StoveSwitch::None || sow < 0)
    return -1;
  return ((sow + timerLeftMillis() / 1000) / 60) % 10080;
}

//==========================================
// Publish
//==========================================

//------------------------------------------
// Publish the chrono and Timer state (category WPCL: values of WPalaControl, not a Palazzetti category, all in each message;
// Home Assistant "Current program", "Chrono", "Timer" and "Set timer"):
//   CHRONO_PROGRAM: program of the slot in progress, "Between slots", "Paused" ("Paused: no time" while the time is unknown),
//                   "Chrono off", or "Stove chrono" when the stove chrono is used
//   CHRONO_ENABLED: the chrono in use (stove or WPalaControl) on (1) or off (0), Home Assistant "Chrono" switch; the
//                   stove chrono is read from the stove (readStove, and only while the stove answered its last command: no
//                   timeout for every Timer or chrono change while it doesn't), not published when it isn't read
//   TIMER: "On at 12:30", "Off at 06:30 tomorrow" ("On in 45 min" while the time is unknown), "No timer"
//   TIMER_SET: option of the Home Assistant "Set timer" select: "No timer", "On in 1 h"... ("Other" for another delay)
// (keys at most 14 characters: the topic buffer of mqttPublishData fits "/WPCL/CHRONO_PROGRAM")
// Returns false when MQTT is used and the publish failed
bool WPalaControl::mqttPublishWpcl(bool readStove /* = true */)
{
  if (_ha.protocol != HaProtocol::Mqtt)
    return true;
  if (!_mqttMan.connected())
    return false;

  JsonDocument json;
  JsonObject data = json["DATA"].to<JsonObject>();
  const WPalaControlChrono::Program *prog;

  bool stoveChronoOn;
  if (_chronoSource == ChronoSource::WPalaControl)
    data[F("CHRONO_ENABLED")] = _chrono.enabled ? 1 : 0;
  else if (readStove && _stoveConnected && readStoveChronoOn(stoveChronoOn) == Palazzetti::CommandResult::OK)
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

  char action[4]; // Timer action, copied from flash
  strcpy_P(action, _timerAction == StoveSwitch::On ? PSTR("On") : PSTR("Off"));

  if (_timerAction == StoveSwitch::None)
    data[F("TIMER")] = F("No timer");
  else
  {
    int16_t end = timerEndMinuteOfWeek(), now = clockMinuteOfWeek();
    char text[24];
    if (end < 0)
      snprintf_P(text, sizeof(text), PSTR("%s in %lu min"), action, (timerLeftMillis() + 59999) / 60000);
    else
      snprintf_P(text, sizeof(text), end / 1440 != now / 1440 ? PSTR("%s at %02u:%02u tomorrow") : PSTR("%s at %02u:%02u"), action, end % 1440 / 60, end % 60);
    data[F("TIMER")] = text;
  }

  // option of the "Set timer" select matching the Timer (its whole delay: 30 min, 1, 2, 4 or 8 h)
  uint16_t minutes = _timerDurationMillis / 60000;
  if (_timerAction == StoveSwitch::None)
    data[F("TIMER_SET")] = F("No timer");
  else if (minutes != 30 && minutes != 60 && minutes != 120 && minutes != 240 && minutes != 480)
    data[F("TIMER_SET")] = F("Other");
  else
  {
    char option[16];
    snprintf_P(option, sizeof(option), minutes < 60 ? PSTR("%s in %u min") : PSTR("%s in %u h"), action, minutes < 60 ? minutes : minutes / 60);
    data[F("TIMER_SET")] = option;
  }

  return mqttPublishData(F("WPCL"), json);
}
