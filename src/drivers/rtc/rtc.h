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

/* Read current RTC registers (subsecond 32768 Hz counter and second counter). */
void rtc_read_counters(uint32_t *subsec, uint32_t *sec);

/* Return 32.768 kHz subsecond counter (0xE4300020). */
uint32_t rtc_subsec(void);

/* Return seconds counter (0xE4300028). */
uint32_t rtc_seconds(void);

#endif /* CATFISHOS_RTC_H */
