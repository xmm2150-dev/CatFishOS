/*
 * rtc.h - Real-Time Clock & 32.768 kHz oscillator (OSC32K) driver (0xE4300000).
 *
 * Brings up the SoC 32.768 kHz clock domain shared by RTC (cid 59, dom 35)
 * and the keypad scan engine KPD (cid 48, dom 35), replicating stock CODE
 * sub_401FC38C(1) and sub_401FC000.
 */
#ifndef CATFISHOS_RTC_H
#define CATFISHOS_RTC_H

#include <stdint.h>

#define RTC_OK          0
#define RTC_ERR_TIMEOUT (-1)

/* Initialize OSC32K (32.768 kHz) and start the hardware RTC counter.
 * Fast-paths when OSC32K is already running (warm reboot with battery). */
int rtc_init(void);

/* Register an IPC-yielding ms delay hook (e.g. msleep) before rtc_init() so
 * the 1 s cold crystal startup delay keeps IPC/USB/IRQs serviced. */
void rtc_set_delay_hook(void (*delay_ms_fn)(uint32_t ms));

/* Register a microsecond busy-wait hook (e.g. udelay) so rtc.c stays
 * decoupled from kernel/time.h. */
void rtc_set_udelay_hook(void (*udelay_fn)(uint32_t us));

/* Read current subsecond (32768 Hz) counter and decoded elapsed seconds. */
void rtc_read_counters(uint32_t *subsec, uint32_t *sec);

/* Decode current hardware HH:MM:SS fields from RTC +0x28. */
void rtc_get_hms(uint32_t *hh, uint32_t *mm, uint32_t *ss);

/* Decode calendar date (year, month 1..12, day 1..31, wday 0=Sun..6=Sat) + HMS. */
void rtc_get_datetime(uint16_t *year, uint8_t *month, uint8_t *day, uint8_t *wday,
                      uint8_t *hh, uint8_t *mm, uint8_t *ss);

/* Set hardware RTC calendar date and time cleanly via async write-sync. */
int rtc_set_datetime(uint16_t year, uint8_t month, uint8_t day,
                     uint8_t hh, uint8_t mm, uint8_t ss);

/* Return days in month (1..12) accounting for leap years. */
uint8_t rtc_days_in_month(uint16_t year, uint8_t month);

/* Return 32.768 kHz subsecond counter (0xE4300020). */
uint32_t rtc_subsec(void);

/* Return decoded elapsed seconds (0xE4300028 bitfield -> 1 Hz seconds). */
uint32_t rtc_seconds(void);

#endif /* CATFISHOS_RTC_H */
