#ifndef TimeManager_h
#define TimeManager_h

#include <stdint.h>
#include <Arduino.h>
#include <time.h>
#include <sys/time.h>
#ifdef ESP8266
#include <sntp.h>
#else
#include <esp_sntp.h>
#endif

class TimeManager
{
public:
    TimeManager() = delete;

    // Set the NTP server (empty or nullptr: pool.ntp.org)
    // the string is used by SNTP without being copied: it must stay valid (e.g. a configuration field)
    // if time synchronization is already running, it is restarted with the new server
    static void setServer(const char *ntpServer);

    // Initialize time synchronization with the NTP server set by setServer()
    // Timezone should be set separately via setTimezone() before calling init()
    static void init();

    // Set timezone (POSIX TZ string, e.g., "UTC0", "EST5EDT,M3.2.0,M11.1.0")
    // Can be called at any time, typically during system initialization
    static void setTimezone(const char *tzString);

    // Check if NTP time has been synchronized (at least once since boot: the time keeps running when NTP is lost)
    static bool isNtpSynchronized() { return _ntpEpoch != 0; }

    // Seconds since the last NTP synchronization (UINT32_MAX if never synchronized)
    static uint32_t getNtpSyncAge() { return _ntpEpoch ? (millis() - _ntpMillis) / 1000 : UINT32_MAX; }

    // NTP state: never synchronized since boot, synchronized, or lost (synchronized before, but SNTP, which synchronizes
    // again every hour, got no answer for more than NTP_LOST_AGE: the time keeps running on the module clock)
    enum class NtpState : uint8_t
    {
        Never,
        Synced,
        Lost
    };
    static const uint32_t NTP_LOST_AGE = 5400; // seconds (1 h 30)
    static NtpState getNtpState() { return !_ntpEpoch ? NtpState::Never : getNtpSyncAge() > NTP_LOST_AGE ? NtpState::Lost : NtpState::Synced; }

    // Get current time formatted as local datetime string (buf must be at least 24 chars)
    // Format: "YYYY-MM-DD HH:MM:SS TZ"
    // Returns number of characters written (not including null terminator), or 0 if NTP not synchronized
    static int getLocalTime(char *buf, size_t bufSize);

    // Get current time formatted as UTC datetime string (buf must be at least 24 chars)
    // Format: "YYYY-MM-DD HH:MM:SS UTC"
    // Returns number of characters written (not including null terminator), or 0 if NTP not synchronized
    static int getUTCTime(char *buf, size_t bufSize);

private:
    static int formatTime(bool utc, char *buf, size_t bufSize);

    static const char *_ntpServer;
    static bool _started;
    static uint32_t _ntpEpoch;
    static uint32_t _ntpMillis;

    friend class CrashSaver;
};

#endif // TimeManager_h
