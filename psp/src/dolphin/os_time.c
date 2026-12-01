/* Dolphin SDK time on the PSP. The GameCube's time base counts at a quarter of
 * the bus clock (40.5 MHz) from 2000-01-01 00:00; here it comes from the RTC,
 * which counts microseconds. */

#include <psprtc.h>

#include <dolphin/os.h>

/* The RTC tick (microseconds since 0001-01-01) of 2000-01-01 00:00. */
static u64 epoch_2000(void) {
    static u64 epoch;
    if (epoch == 0) {
        ScePspDateTime t = {0};
        t.year = 2000;
        t.month = 1;
        t.day = 1;
        sceRtcGetTick(&t, &epoch);
    }
    return epoch;
}

static u64 now_us_since_2000(void) {
    u64 tick;
    sceRtcGetCurrentTick(&tick);
    return tick - epoch_2000();
}

/* Microseconds to time base ticks: 40.5 per microsecond. */
OSTime OSGetTime(void) {
    return (OSTime)(now_us_since_2000() * 81 / 2);
}

OSTick OSGetTick(void) {
    return (OSTick)OSGetTime();
}

void OSTicksToCalendarTime(OSTime ticks, OSCalendarTime *td) {
    u64 us = (u64)(ticks * 2 / 81);
    u64 tick = epoch_2000() + us;
    ScePspDateTime t;
    static const int days_before_month[2][12] = {
        {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334},
        {0, 31, 60, 91, 121, 152, 182, 213, 244, 274, 305, 335},
    };
    int leap;

    sceRtcSetTick(&t, &tick);
    leap = sceRtcIsLeapYear(t.year) == 1;
    td->sec = t.second;
    td->min = t.minute;
    td->hour = t.hour;
    td->mday = t.day;
    td->mon = t.month - 1;
    td->year = t.year;
    td->wday = sceRtcGetDayOfWeek(t.year, t.month, t.day);
    td->yday = days_before_month[leap][t.month - 1] + t.day - 1;
    td->msec = (int)(t.microsecond / 1000);
    td->usec = (int)(t.microsecond % 1000);
}
