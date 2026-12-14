#ifndef WPalaControlChrono_h
#define WPalaControlChrono_h

#include <Arduino.h>
#include <ArduinoJson.h>

// WPalaControl chrono: weekly schedule run by WPalaControl (up to 8 programs with temperature, power and fans,
// up to 8 slots per day, times to the minute).
// Data and its JSON form only: WPalaControl saves it in its configuration ("chr"), chooses between it and the stove chrono,
// and acts on the stove.
class WPalaControlChrono
{
public:
  static const uint8_t KEEP = 0xFF;   // program setting left as it is
  static const uint8_t PROGS = 8;     // programs
  static const uint8_t DAY_SLOTS = 8; // slots per day
  static const uint8_t NO_PROG = 0;   // unused slot

  struct Program
  {
    char name[16 + 1]; // empty: unused program
    uint16_t setp;     // tenths of °C
    uint8_t power;     // 1..5 or KEEP
    uint8_t fan;       // room fan 0..7 (0 Off, 6 High, 7 Auto) or KEEP
    uint8_t fan3;      // 0..5 or KEEP
    uint8_t fan4;      // 0..5 or KEEP

    void clear(); // unused program
    uint32_t fingerprint() const; // changes with any of its settings
  };
  struct Slot // 4 bytes
  {
    uint16_t start : 11; // minutes since midnight, 0..1439
    uint16_t prog : 5;   // program 1..PROGS, NO_PROG: unused slot
    uint16_t end;        // minutes since midnight, start+1..1440
  };

  bool enabled;         // WPalaControl chrono on
  bool offBetweenSlots; // switch the stove off at the end of a slot not followed by another one
  bool reapplyHourly;   // apply the slot settings again every hour (false: manual changes kept until the next slot)
  Program progs[PROGS];
  Slot week[7][DAY_SLOTS]; // Monday first, slots by start time, unused ones last

  void setDefaultValues();
  bool parseJSON(JsonVariant json);
  void fillJSON(JsonVariant json) const;

  // slot in progress at a minute of the week (Monday 00:00 = 0): its start as a minute of the week, -1 between slots
  int16_t slotStartAt(int16_t minuteOfWeek) const;
  // program of the slot starting at that minute of the week (see slotStartAt), nullptr when there is no such slot
  const Program *programOfSlot(int16_t slotStart) const;
};

#endif
