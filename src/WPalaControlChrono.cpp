#include "WPalaControlChrono.h"

//------------------------------------------
void WPalaControlChrono::Program::clear()
{
  memset(this, 0, sizeof(*this));
  setp = 200;
  power = fan = fan3 = fan4 = KEEP;
}

//------------------------------------------
// FNV-1a of the name and the settings
uint32_t WPalaControlChrono::Program::fingerprint() const
{
  uint32_t h = 2166136261UL;
  auto add = [&h](uint8_t b)
  { h = (h ^ b) * 16777619UL; };
  for (const char *c = name; *c; c++)
    add(*c);
  for (uint8_t b : {(uint8_t)0, (uint8_t)setp, (uint8_t)(setp >> 8), power, fan, fan3, fan4})
    add(b);
  return h;
}

//------------------------------------------
// Default: off, two programs, no slot
void WPalaControlChrono::setDefaultValues()
{
  memset(this, 0, sizeof(*this));
  offBetweenSlots = true;
  for (Program &p : progs)
    p.clear();
  strcpy_P(progs[0].name, PSTR("Comfort"));
  strcpy_P(progs[1].name, PSTR("Eco"));
  progs[1].setp = 180;
}

//------------------------------------------
// Parse the chrono ("chr" object of the configuration). Only the keys present are changed:
//   on, gap, rea : on, switch off between slots, apply again every hour
//   p : 8 programs, null (unused) or [name (1 to 16 bytes), setpoint in tenths of °C, power, room fan, fan 3, fan 4] (null: kept as it is)
//   w : 7 days (Monday first), each a string of slots "start-end:program" separated by commas, e.g. "360-480:1,1050-1350:2"
//       (start and end in minutes since midnight, 0..1440, program 1..8), "" for a day without slots
// false (nothing changed) when a value is invalid: a program without a name, slots overlapping or using an unused program...
bool WPalaControlChrono::parseJSON(JsonVariant json)
{
  if (!json.is<JsonObject>())
    return false;

  WPalaControlChrono c = *this; // changed copy, kept only when everything is valid

  // a boolean, if present
  auto flag = [](JsonVariant v, bool &dest) -> bool
  {
    if (v.isNull())
      return true;
    if (!v.is<bool>() && !v.is<int>())
      return false;
    dest = v.as<bool>();
    return true;
  };
  if (!flag(json[F("on")], c.enabled) || !flag(json[F("gap")], c.offBetweenSlots) || !flag(json[F("rea")], c.reapplyHourly))
    return false;

  // a program setting: null (kept as it is) or min..max
  auto setting = [](JsonVariant v, uint8_t min, uint8_t max, uint8_t &dest) -> bool
  {
    if (v.isNull())
    {
      dest = KEEP;
      return true;
    }
    if (!v.is<int>() || v.as<int>() < min || v.as<int>() > max)
      return false;
    dest = v.as<uint8_t>();
    return true;
  };

  JsonVariant jprogs = json[F("p")];
  if (!jprogs.isNull())
  {
    if (!jprogs.is<JsonArray>() || jprogs.size() > PROGS)
      return false;
    for (uint8_t i = 0; i < PROGS; i++)
    {
      Program &p = c.progs[i];
      JsonVariant jp = jprogs[i];
      p.clear();
      if (jp.isNull())
        continue; // unused program
      if (!jp.is<JsonArray>() || jp.size() != 6 || !jp[0].is<const char *>() || !jp[1].is<int>())
        return false;
      // name: 1 to 16 bytes (UTF-8), not cut, so a character is never split
      const char *name = jp[0].as<const char *>();
      size_t nameLen = strlen(name);
      if (!nameLen || nameLen >= sizeof(p.name))
        return false;
      memcpy(p.name, name, nameLen + 1);
      int setp = jp[1].as<int>();
      if (setp < 50 || setp > 900)
        return false;
      p.setp = setp;
      if (!setting(jp[2], 1, 5, p.power) || !setting(jp[3], 0, 7, p.fan) || !setting(jp[4], 0, 5, p.fan3) || !setting(jp[5], 0, 5, p.fan4))
        return false;
    }
  }

  JsonVariant jweek = json[F("w")];
  if (!jweek.isNull())
  {
    if (!jweek.is<JsonArray>() || jweek.size() != 7)
      return false;
    memset(c.week, 0, sizeof(c.week));
    // number of up to 4 digits at p, then the separator sep (0: end of the string, or a comma followed by another slot)
    auto number = [](const char *&p, char sep, int &v) -> bool
    {
      if (!isdigit(*p))
        return false;
      v = 0;
      for (uint8_t i = 0; i < 4 && isdigit(*p); i++)
        v = v * 10 + (*p++ - '0');
      if (sep)
      {
        if (*p != sep)
          return false;
        p++;
      }
      else if (*p == ',')
      {
        if (!*++p)
          return false;
      }
      else if (*p)
        return false;
      return true;
    };
    for (uint8_t d = 0; d < 7; d++)
    {
      if (!jweek[d].is<const char *>())
        return false;
      const char *p = jweek[d].as<const char *>();
      uint8_t n = 0;
      while (*p)
      {
        int start, end, prog;
        if (n >= DAY_SLOTS || !number(p, '-', start) || !number(p, ':', end) || !number(p, 0, prog))
          return false;
        if (end > 1440 || start >= end || prog < 1 || prog > PROGS)
          return false;
        // inserted by start time
        uint8_t k = n;
        while (k > 0 && c.week[d][k - 1].start > start)
        {
          c.week[d][k] = c.week[d][k - 1];
          k--;
        }
        c.week[d][k] = {(uint16_t)start, (uint16_t)prog, (uint16_t)end};
        n++;
      }
      // no overlap
      for (uint8_t k = 1; k < n; k++)
        if (c.week[d][k].start < c.week[d][k - 1].end)
          return false;
    }
  }

  // slots must use a defined program
  for (auto &day : c.week)
    for (Slot &s : day)
      if (s.prog != NO_PROG && !c.progs[s.prog - 1].name[0])
        return false;

  *this = c;
  return true;
}

//------------------------------------------
// Chrono as JSON (same format as parseJSON)
void WPalaControlChrono::fillJSON(JsonVariant json) const
{
  json[F("on")] = enabled;
  json[F("gap")] = offBetweenSlots;
  json[F("rea")] = reapplyHourly;

  auto setting = [](JsonArray a, uint8_t v)
  {
    if (v == KEEP)
      a.add(nullptr);
    else
      a.add(v);
  };

  JsonArray jprogs = json[F("p")].to<JsonArray>();
  for (const Program &p : progs)
  {
    if (!p.name[0])
    {
      jprogs.add(nullptr);
      continue;
    }
    JsonArray jp = jprogs.add<JsonArray>();
    jp.add(p.name);
    jp.add(p.setp);
    setting(jp, p.power);
    setting(jp, p.fan);
    setting(jp, p.fan3);
    setting(jp, p.fan4);
  }

  JsonArray jweek = json[F("w")].to<JsonArray>();
  for (auto &day : week)
  {
    char buf[DAY_SLOTS * sizeof("1435-1440:8,")]; // "start-end:program" separated by commas
    size_t len = 0;
    buf[0] = 0;
    for (const Slot &s : day)
      if (s.prog != NO_PROG)
      {
        if (len)
          buf[len++] = ',';
        len += snprintf_P(buf + len, sizeof(buf) - len, PSTR("%u-%u:%u"), s.start, s.end, s.prog);
      }
    jweek.add(buf);
  }
}

//------------------------------------------
int16_t WPalaControlChrono::slotStartAt(int16_t minuteOfWeek) const
{
  if (minuteOfWeek < 0 || minuteOfWeek >= 7 * 1440)
    return -1;
  uint8_t d = minuteOfWeek / 1440;
  uint16_t m = minuteOfWeek % 1440;
  for (const Slot &s : week[d])
    if (s.prog != NO_PROG && s.start <= m && m < s.end)
      return d * 1440 + s.start;
  return -1;
}

//------------------------------------------
const WPalaControlChrono::Program *WPalaControlChrono::programOfSlot(int16_t slotStart) const
{
  if (slotStart < 0 || slotStart >= 7 * 1440)
    return nullptr;
  for (const Slot &s : week[slotStart / 1440])
    if (s.prog != NO_PROG && s.start == slotStart % 1440)
      return &progs[s.prog - 1];
  return nullptr;
}
