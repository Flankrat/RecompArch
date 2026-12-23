// SPDX-License-Identifier: GPL-3.0-or-later
// The console's calendar (sceRtc...) and what it says about its power (scePower...). Written from VitaSDK's public headers (names, numbers,
// structures), its rtc and power samples, and RFC 2822 and RFC 3339.
//
// A tick is a microsecond, counted from the first day of the year 1 (as on the PSP). The Gregorian calendar holds for all years from 1 to 9999.
// Assumed: time zones are given in minutes everywhere; the 31st of a month plus one month is the next month's last day at most; RFC 3339 texts
// have hundredths of a second, as in the header's sample.
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>

#include "vita_system.h"

namespace vita
{
namespace
{
using K = VitaKernel;
using C = VitaCpu;

constexpr uint32_t kValue = 0x80251000, kPointer = 0x80251001, kParse = 0x80251080, kYear = 0x80251081;     // kYear + 1 to 6: month to microsecond
constexpr uint32_t kPowerValue = 0x802B0000, kPowerThere = 0x802B0001, kPowerNotThere = 0x802B0002;
constexpr int64_t kSecond = 1000000, kDay = 86400 * kSecond;
constexpr int64_t kUnix = 719162 * kDay;                // 1970, in ticks
constexpr int64_t kWindows = 584388 * kDay;             // 1601

struct Date { uint16_t year = 1, month = 1, day = 1, hour = 0, minute = 0, second = 0; uint32_t microsecond = 0; };     // SceDateTime

// ---- the calendar ----
bool Leap(int year) { return year % 4 == 0 && (year % 100 || year % 400 == 0); }
int DaysIn(int year, int month) { return month == 2 ? 28 + Leap(year) : 30 + ((month + (month > 7)) & 1); }
int64_t DaysBefore(int year, int month)                 // from the first day of year 1 to the first of this month
{
    const int64_t y = year - 1;
    int64_t days = 365 * y + y / 4 - y / 100 + y / 400;
    for (int m = 1; m < month; m++) days += DaysIn(year, m);
    return days;
}
constexpr int64_t kEnd = 3652059 * kDay;                // the year 10000
uint32_t Fault(const Date& d)
{
    if (d.year < 1 || d.year > 9999) return kYear;
    if (d.month < 1 || d.month > 12) return kYear + 1;
    if (d.day < 1 || d.day > DaysIn(d.year, d.month)) return kYear + 2;
    if (d.hour > 23) return kYear + 3;
    if (d.minute > 59) return kYear + 4;
    if (d.second > 59) return kYear + 5;
    return d.microsecond > 999999 ? kYear + 6 : 0;
}
int64_t Ticks(const Date& d) { return (DaysBefore(d.year, d.month) + d.day - 1) * kDay + ((d.hour * 60 + d.minute) * 60 + d.second) * kSecond + d.microsecond; }
bool Within(int64_t ticks) { return ticks >= 0 && ticks < kEnd; }
Date DateOf(int64_t ticks)                              // (Within)
{
    Date d;
    int64_t day = ticks / kDay, rest = ticks % kDay;
    int year = (int)(day / 366) + 1;
    while (DaysBefore(year + 1, 1) <= day) year++;
    day -= DaysBefore(year, 1);
    int month = 1;
    while (day >= DaysIn(year, month)) day -= DaysIn(year, month++);
    d.year = (uint16_t)year;
    d.month = (uint16_t)month;
    d.day = (uint16_t)(day + 1);
    d.microsecond = (uint32_t)(rest % kSecond);
    rest /= kSecond;
    d.hour = (uint16_t)(rest / 3600);
    d.minute = (uint16_t)(rest / 60 % 60);
    d.second = (uint16_t)(rest % 60);
    return d;
}

// ---- the program's memory ----
uint64_t Wide(const C& c, int n) { return (uint64_t)c.r[n + 1] << 32 | c.r[n]; }
template <class T> uint32_t Put(K& k, uint32_t to, T value) { return k.memory.Write(to, value) ? 0 : kPointer; }
uint32_t PutTicks(K& k, uint32_t to, int64_t ticks) { return Within(ticks) ? Put(k, to, ticks) : kValue; }
uint32_t PutDate(K& k, uint32_t to, int64_t ticks) { return Within(ticks) ? Put(k, to, DateOf(ticks)) : kValue; }
bool Get(K& k, uint32_t from, int64_t& ticks)
{
    ticks = k.memory.Read<int64_t>(from);
    return k.memory.Has(from, 8);
}
uint32_t GetDate(K& k, uint32_t from, int64_t& ticks)
{
    if (!k.memory.Has(from, sizeof(Date))) return kPointer;
    const Date d = k.memory.Read<Date>(from);
    const uint32_t fault = Fault(d);
    if (!fault) ticks = Ticks(d);
    return fault;
}
int64_t Now(K& k) { return kUnix + (int64_t)k.Sys().UnixTime(k); }
int64_t Zone(K& k) { return k.Sys().zone * 60 * kSecond; }

// ---- now ----
uint32_t Resolution(K&, C&) { return (uint32_t)kSecond; }
uint32_t CurrentTick(K& k, C& c) { return PutTicks(k, c.r[0], Now(k)); }
uint32_t CurrentClock(K& k, C& c) { return PutDate(k, c.r[0], Now(k) + (int64_t)(int)c.r[1] * 60 * kSecond); }
uint32_t CurrentLocal(K& k, C& c) { return PutDate(k, c.r[0], Now(k) + Zone(k)); }
template <int Sign> uint32_t Shift(K& k, C& c)
{
    int64_t t;
    return Get(k, c.r[0], t) ? PutTicks(k, c.r[1], t + Sign * Zone(k)) : kPointer;
}

// ---- dates ----
uint32_t IsLeap(K&, C& c) { return (int)c.r[0] < 1 ? kYear : Leap((int)c.r[0]); }
uint32_t MonthsDays(K&, C& c) { return (int)c.r[0] < 1 || c.r[0] > 9999 ? kYear : c.r[1] < 1 || c.r[1] > 12 ? kYear + 1 : (uint32_t)DaysIn((int)c.r[0], (int)c.r[1]); }
uint32_t DayOfWeek(K& k, C& c)
{
    const uint32_t days = MonthsDays(k, c);
    if (days > 31) return days;
    if (c.r[2] < 1 || c.r[2] > days) return kYear + 2;
    return (uint32_t)((DaysBefore((int)c.r[0], (int)c.r[1]) + c.r[2]) % 7);         // (the first day of year 1 was a Monday; Sunday is 0)
}
uint32_t Valid(K& k, C& c)
{
    int64_t t;
    return GetDate(k, c.r[0], t);
}
uint32_t SetTick(K& k, C& c)
{
    int64_t t;
    return Get(k, c.r[1], t) ? PutDate(k, c.r[0], t) : kPointer;
}
uint32_t GetTick(K& k, C& c)
{
    int64_t t;
    const uint32_t fault = GetDate(k, c.r[0], t);
    return fault ? fault : Put(k, c.r[1], t);
}
// Seconds since 1970, in 32 and 64 bits; before that there is nothing
uint32_t SetUnix(K& k, C& c) { return PutDate(k, c.r[0], kUnix + (int64_t)c.r[1] * kSecond); }
uint32_t SetUnixWide(K& k, C& c)
{
    const uint64_t seconds = Wide(c, 2);
    return seconds < (uint64_t)(kEnd / kSecond) ? PutDate(k, c.r[0], kUnix + (int64_t)seconds * kSecond) : kValue;
}
template <class T> uint32_t GetUnix(K& k, C& c)
{
    int64_t t;
    if (const uint32_t fault = GetDate(k, c.r[0], t)) return fault;
    const int64_t seconds = std::max<int64_t>(t - kUnix, 0) / kSecond;
    return seconds >> 32 && sizeof(T) == 4 ? kValue : Put(k, c.r[1], (T)seconds);
}
// Windows' file times: tenths of a microsecond since 1601
uint32_t SetWindows(K& k, C& c)
{
    const uint64_t t = Wide(c, 2) / 10;
    return t < (uint64_t)kEnd ? PutDate(k, c.r[0], kWindows + (int64_t)t) : kValue;
}
uint32_t GetWindows(K& k, C& c)
{
    int64_t t;
    if (const uint32_t fault = GetDate(k, c.r[0], t)) return fault;
    return t < kWindows ? kValue : Put(k, c.r[1], (t - kWindows) * 10);
}
// FAT's dates: from 1980 on, every second second
uint32_t SetDos(K& k, C& c)
{
    const uint32_t v = c.r[1];
    const Date d = {(uint16_t)(1980 + (v >> 25)), (uint16_t)(v >> 21 & 15), (uint16_t)(v >> 16 & 31), (uint16_t)(v >> 11 & 31), (uint16_t)(v >> 5 & 63), (uint16_t)((v & 31) * 2), 0};
    const uint32_t fault = Fault(d);
    return fault ? fault : Put(k, c.r[0], d);
}
uint32_t GetDos(K& k, C& c)
{
    int64_t t;
    if (const uint32_t fault = GetDate(k, c.r[0], t)) return fault;
    const Date d = DateOf(t);
    if (d.year < 1980 || d.year > 1980 + 127) return kValue;
    return Put(k, c.r[1], (uint32_t)(d.year - 1980) << 25 | (uint32_t)d.month << 21 | (uint32_t)d.day << 16 | (uint32_t)d.hour << 11 | (uint32_t)d.minute << 5 | d.second / 2u);
}

// ---- counting on ----
uint32_t Compare(K& k, C& c)
{
    int64_t a, b;
    if (!Get(k, c.r[0], a) || !Get(k, c.r[1], b)) return kPointer;
    return (uint32_t)(((uint64_t)a > (uint64_t)b) - ((uint64_t)a < (uint64_t)b));
}
uint32_t Later(K& k, C& c, int64_t count, int64_t unit)
{
    int64_t t;
    if (!Get(k, c.r[1], t)) return kPointer;
    if (!Within(t) || count > kEnd / unit || count < -(kEnd / unit)) return kValue;
    return PutTicks(k, c.r[0], t + count * unit);
}
template <int64_t Unit> uint32_t AddWide(K& k, C& c) { return Later(k, c, (int64_t)Wide(c, 2), Unit); }
template <int64_t Unit> uint32_t Add(K& k, C& c) { return Later(k, c, (int)c.r[2], Unit); }
template <int Months> uint32_t AddMonths(K& k, C& c)
{
    int64_t t;
    if (!Get(k, c.r[1], t)) return kPointer;
    if (!Within(t)) return kValue;
    Date d = DateOf(t);
    const int64_t months = (d.year - 1) * 12 + d.month - 1 + (int64_t)(int)c.r[2] * Months;
    if (months < 0 || months >= 9999 * 12) return kValue;
    d.year = (uint16_t)(months / 12 + 1);
    d.month = (uint16_t)(months % 12 + 1);
    d.day = (uint16_t)std::min<int>(d.day, DaysIn(d.year, d.month));
    return Put(k, c.r[0], Ticks(d));
}

// ---- texts ----
constexpr char kDays[] = "SunMonTueWedThuFriSat", kMonths[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
template <bool Mail> uint32_t Write(K& k, uint32_t to, uint32_t from, int zone)
{
    int64_t t;
    if (!Get(k, from, t)) return kPointer;
    if (zone <= -1440 || zone >= 1440 || !Within(t) || !Within(t + zone * 60 * kSecond)) return kValue;
    t += zone * 60 * kSecond;
    const Date d = DateOf(t);
    const int apart = zone < 0 ? -zone : zone;
    char text[48];
    if (Mail) std::snprintf(text, sizeof text, "%.3s, %02d %.3s %04d %02d:%02d:%02d %c%02d%02d", kDays + (t / kDay + 1) % 7 * 3, d.day, kMonths + (d.month - 1) * 3, d.year, d.hour, d.minute, d.second,
                            zone < 0 ? '-' : '+', apart / 60, apart % 60);
    else
    {
        const int n = std::snprintf(text, sizeof text, "%04d-%02d-%02dT%02d:%02d:%02d.%02d", d.year, d.month, d.day, d.hour, d.minute, d.second, (int)(d.microsecond / 10000));
        if (zone) std::snprintf(text + n, sizeof text - (size_t)n, "%c%02d:%02d", zone < 0 ? '-' : '+', apart / 60, apart % 60);
        else std::strcpy(text + n, "Z");
    }
    const uint32_t size = (uint32_t)std::strlen(text) + 1;
    void* at = k.memory.At(to, size);
    if (!at) return kPointer;
    std::memcpy(at, text, size);
    return 0;
}
template <bool Mail> uint32_t Format(K& k, C& c) { return Write<Mail>(k, c.r[0], c.r[1], (int)c.r[2]); }
template <bool Mail> uint32_t FormatLocal(K& k, C& c) { return Write<Mail>(k, c.r[0], c.r[1], k.Sys().zone); }

struct Reader
{
    std::string text;
    size_t at = 0;
    bool good = true;

    char Next() const { return at < text.size() ? text[at] : 0; }
    bool Take(char c) { return Next() == c && c ? at++, true : false; }
    void Need(char c) { good &= Take(c); }
    void Blanks() { while (Take(' ')) {} }
    int Number(size_t least, size_t most)
    {
        int v = 0;
        const char* from = text.data() + at;
        size_t n = 0;
        while (n < most && at + n < text.size() && from[n] >= '0' && from[n] <= '9') n++;
        good &= n >= least;
        std::from_chars(from, from + n, v);
        at += n;
        return v;
    }
    int Name(const char* names)         // which of these three-letter names. 1 is the first, 0 none
    {
        for (int i = 0; names[3 * i]; i++)
            if (text.compare(at, 3, names + 3 * i, 3) == 0) return at += 3, i + 1;
        return 0;
    }
    int Apart(bool colon)               // +hhmm or +hh:mm, in minutes
    {
        const bool less = Next() == '-';
        if (!less && Next() != '+') return good = false, 0;
        at++;
        const int hours = Number(2, 2);
        if (colon) Need(':');
        const int minutes = Number(2, 2);
        good &= hours < 24 && minutes < 60;
        return (less ? -1 : 1) * (hours * 60 + minutes);
    }
};
bool Finish(Reader& r, const Date& d, int zone, int64_t& ticks)
{
    r.Blanks();
    if (!r.good || r.Next() || Fault(d)) return false;
    ticks = Ticks(d) - zone * 60 * kSecond;
    return Within(ticks);
}
// 2002-10-02T10:00:00.05-05:00
bool ReadPlain(const std::string& text, int64_t& ticks)
{
    Reader r{text};
    Date d;
    int zone = 0;
    r.Blanks();
    d.year = (uint16_t)r.Number(4, 4); r.Need('-');
    d.month = (uint16_t)r.Number(2, 2); r.Need('-');
    d.day = (uint16_t)r.Number(2, 2);
    if (!r.Take('T') && !r.Take('t')) r.Need(' ');
    d.hour = (uint16_t)r.Number(2, 2); r.Need(':');
    d.minute = (uint16_t)r.Number(2, 2); r.Need(':');
    d.second = (uint16_t)r.Number(2, 2);
    if (r.Take('.'))
    {
        const size_t from = r.at;
        d.microsecond = (uint32_t)r.Number(1, 6);
        for (size_t n = r.at - from; n < 6; n++) d.microsecond *= 10;
        while (r.Next() >= '0' && r.Next() <= '9') r.at++;
    }
    if (!r.Take('Z') && !r.Take('z')) zone = r.Apart(true);
    return Finish(r, d, zone, ticks);
}
// Wed, 02 Oct 2002 10:00:00 -0500
bool ReadMail(const std::string& text, int64_t& ticks)
{
    Reader r{text};
    Date d;
    r.Blanks();
    if (r.Name(kDays)) r.Need(','), r.Blanks();
    d.day = (uint16_t)r.Number(1, 2); r.Need(' '); r.Blanks();
    d.month = (uint16_t)r.Name(kMonths); r.Need(' '); r.Blanks();
    d.year = (uint16_t)r.Number(4, 4); r.Need(' '); r.Blanks();
    d.hour = (uint16_t)r.Number(2, 2); r.Need(':');
    d.minute = (uint16_t)r.Number(2, 2);
    if (r.Take(':')) d.second = (uint16_t)r.Number(2, 2);
    r.Need(' '); r.Blanks();
    int zone = 0;
    if (r.text.compare(r.at, 3, "GMT") == 0) r.at += 3;
    else zone = r.Apart(false);
    return Finish(r, d, zone, ticks);
}
template <bool Mail> uint32_t Parse(K& k, C& c)
{
    if (!k.memory.Has(c.r[1], 1)) return kPointer;
    const std::string text = k.memory.Text(c.r[1], 128);
    int64_t t = 0;
    return ReadPlain(text, t) || (Mail && ReadMail(text, t)) ? PutTicks(k, c.r[0], t) : kParse;
}

// ---- power: a console on its charger, full. The player's PC has other worries ----
uint32_t Yes(K&, C&) { return 1; }
uint32_t No(K&, C&) { return 0; }
template <uint32_t Value> uint32_t Always(K&, C&) { return Value; }
template <int Which> uint32_t Speed(K& k, C&) { return (uint32_t)k.Sys().speeds[Which]; }
template <int Which> uint32_t SetSpeed(K& k, C& c)
{
    if ((int)c.r[0] <= 0 || c.r[0] > 1000) return kPowerValue;
    k.Sys().speeds[Which] = (int)c.r[0];
    return 0;
}
// Told when the console goes to sleep, wakes up or runs out of power: nothing of that happens here yet
uint32_t Register(K& k, C& c)
{
    if (!k.FindCallback((int)c.r[0])) return kPowerValue;
    return k.Sys().powerCallbacks.insert((int)c.r[0]).second ? 0 : kPowerThere;
}
uint32_t Unregister(K& k, C& c) { return k.Sys().powerCallbacks.erase((int)c.r[0]) ? 0 : kPowerNotThere; }

constexpr VitaNamed kClock[] = {
    {"sceRtcGetTickResolution", Resolution}, {"sceRtcGetCurrentTick", CurrentTick}, {"sceRtcGetCurrentNetworkTick", CurrentTick}, {"sceRtcGetCurrentClock", CurrentClock},
    {"sceRtcGetCurrentClockLocalTime", CurrentLocal}, {"sceRtcConvertUtcToLocalTime", Shift<1>}, {"sceRtcConvertLocalTimeToUtc", Shift<-1>},
    {"_sceRtcConvertUtcToLocalTime", Shift<1>}, {"_sceRtcConvertLocalTimeToUtc", Shift<-1>},
    {"sceRtcIsLeapYear", IsLeap}, {"sceRtcGetDaysInMonth", MonthsDays}, {"sceRtcGetDayOfWeek", DayOfWeek}, {"sceRtcCheckValid", Valid},
    {"sceRtcSetTick", SetTick}, {"sceRtcGetTick", GetTick}, {"sceRtcSetTime_t", SetUnix}, {"sceRtcGetTime_t", GetUnix<uint32_t>}, {"sceRtcSetTime64_t", SetUnixWide}, {"sceRtcGetTime64_t", GetUnix<uint64_t>},
    {"sceRtcSetWin32FileTime", SetWindows}, {"sceRtcGetWin32FileTime", GetWindows}, {"sceRtcSetDosTime", SetDos}, {"sceRtcGetDosTime", GetDos},
    {"sceRtcCompareTick", Compare}, {"sceRtcTickAddTicks", AddWide<1>}, {"sceRtcTickAddMicroseconds", AddWide<1>}, {"sceRtcTickAddSeconds", AddWide<kSecond>}, {"sceRtcTickAddMinutes", AddWide<60 * kSecond>},
    {"sceRtcTickAddHours", Add<3600 * kSecond>}, {"sceRtcTickAddDays", Add<kDay>}, {"sceRtcTickAddWeeks", Add<7 * kDay>}, {"sceRtcTickAddMonths", AddMonths<1>}, {"sceRtcTickAddYears", AddMonths<12>},
    {"sceRtcFormatRFC2822", Format<true>}, {"sceRtcFormatRFC2822LocalTime", FormatLocal<true>}, {"sceRtcFormatRFC3339", Format<false>}, {"sceRtcFormatRFC3339LocalTime", FormatLocal<false>},
    {"_sceRtcFormatRFC2822", Format<true>}, {"_sceRtcFormatRFC2822LocalTime", FormatLocal<true>}, {"_sceRtcFormatRFC3339", Format<false>}, {"_sceRtcFormatRFC3339LocalTime", FormatLocal<false>},
    {"sceRtcParseDateTime", Parse<true>}, {"sceRtcParseRFC3339", Parse<false>},
    {"scePowerIsPowerOnline", Yes}, {"scePowerIsLowBattery", No}, {"scePowerIsBatteryCharging", No}, {"scePowerIsSuspendRequired", No}, {"scePowerGetBatteryLifePercent", Always<100>},
    {"scePowerGetBatteryLifeTime", Always<300>}, {"scePowerGetBatterySOH", Always<100>}, {"scePowerSetConfigurationMode", No}, {"scePowerSetUsingWireless", No}, {"scePowerGetUsingWireless", No},
    {"scePowerGetArmClockFrequency", Speed<0>}, {"scePowerGetBusClockFrequency", Speed<1>}, {"scePowerGetGpuClockFrequency", Speed<2>}, {"scePowerGetGpuXbarClockFrequency", Speed<3>},
    {"scePowerSetArmClockFrequency", SetSpeed<0>}, {"scePowerSetBusClockFrequency", SetSpeed<1>}, {"scePowerSetGpuClockFrequency", SetSpeed<2>}, {"scePowerSetGpuXbarClockFrequency", SetSpeed<3>},
    {"scePowerRegisterCallback", Register}, {"scePowerUnregisterCallback", Unregister},
};
}   // namespace

std::span<const VitaNamed> VitaClock() { return kClock; }
}   // namespace vita
