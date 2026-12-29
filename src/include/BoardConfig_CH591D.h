/**
 * @file BoardConfig_CH591D.h
 * @brief WinyunqMouse Rev 2.2 (CH591D QFN-20 3x3mm) board-level hardware contract.
 *
 * All macros establish the fixed hardware domain for CH591D before Configure.h
 * is processed via makefile `-include`:
 *  - USB ISP BOOT & left click share PB7 (Pin 10), active-low with internal pull-up.
 *  - PAW3805EK runs on native hardware SPI0 (PA13/PA14/PA15) with CS on PA11 (Pin 1).
 *  - PAW3805EK VDD/VLED is powered directly by PB4 (Pin 11, 20mA push-pull) + 10uF tank cap.
 *  - Battery divider (1MOhm + 1MOhm + 100nF) feeds PA12 (Pin 20, AIN2) for BLE BAS (0x180F).
 *  - Status LEDs and dual-bank OTA are excluded in this board target.
 */
#ifndef WINYUNQ_BOARD_CONFIG_CH591D_H
#define WINYUNQ_BOARD_CONFIG_CH591D_H

#ifdef BOARD_CH591D

/** Left mouse button multiplexed with WCH ROM USB ISP BOOT trigger (active-low). */
#define LeftTouch               GPIO_Pin_7

/** PAW3805EK optical sensor hardware SPI0 wiring and motion wakeup pin. */
#define PAW3805EK_CONFIGURED    1
#define PAW3805EK_USE_HW_SPI0   1

#define PAW3805EK_NCS_PORT      0   /* PA11 (Pin 1): Chip Select (active-low) */
#define PAW3805EK_NCS_PIN       11
#define PAW3805EK_SCLK_PORT     0   /* PA13 (Pin 19): Hardware SPI0 SCK0 */
#define PAW3805EK_SCLK_PIN      13
#define PAW3805EK_MOSI_PORT     0   /* PA14 (Pin 18): Hardware SPI0 MOSI -> 3.3kOhm -> SDIO */
#define PAW3805EK_MOSI_PIN      14
#define PAW3805EK_MISO_PORT     0   /* PA15 (Pin 17): Hardware SPI0 MISO -> SDIO */
#define PAW3805EK_MISO_PIN      15
#define PAW3805EK_SDIO_PORT     0   /* Retained for shared macro signature */
#define PAW3805EK_SDIO_PIN      15
#define PAW3805EK_MOT_PORT      0   /* PA8 (Pin 6): MOTION falling-edge wakeup */
#define PAW3805EK_MOT_PIN       8

/** PB4 (Pin 11) 20mA push-pull direct power rail for PAW3805EK VDD/VLED (0uA off-state). */
#define PAW3805EK_PWR_PORT      1
#define PAW3805EK_PWR_PIN       4

/** Default sensor tuning: 3000 CPI (CPI_X=0x70, CPI_Y=0x7B), 4.8mA IR LED current. */
#define PAW3805EK_CPI_X         0x70
#define PAW3805EK_CPI_Y         0x7B
#define PAW3805EK_LED_CURRENT   0x04

/** Battery idle window before hard-cutting sensor power and entering Shutdown (10 min in 0.625ms ticks). */
#define CH591D_DEEP_SLEEP_TICKS (10UL * 60UL * 1600UL)

/** Battery voltage divider input: PA12 (Pin 20, AIN2), 1MOhm/1MOhm ratio = 1/2. */
#define power                   GPIO_Pin_12
#define PoweGPIOChannel         CH_EXTIN_2
#define BAT_DIVIDER_RATIO_NUM   2
#define BAT_ADC_FULL_MV         4200
#define BAT_ADC_EMPTY_MV        3300

/**
 * Maps a single-cell LiPo open-circuit voltage to a piecewise-linear state of charge.
 *
 * Advances forward from 0% baseline through ascending voltage plateaus so every
 * threshold reflects the positive LiPo discharge curve.
 *
 * @param BatteryMillivolts Measured cell voltage in millivolts [3300..4200].
 * @pre ADC calibration and 1/2 divider scaling have already been applied by the caller.
 * @return Charge percentage in [0, 100].
 */
static inline unsigned char CH591D_LiPoMvToPercent(unsigned short BatteryMillivolts)
{
    unsigned char Percent = 0;

    if (BatteryMillivolts > 3300)  Percent = (unsigned char)((BatteryMillivolts - 3300) * 5 / 250);
    if (BatteryMillivolts >= 3550) Percent = (unsigned char)(5  + (BatteryMillivolts - 3550) * 20 / 190);
    if (BatteryMillivolts >= 3740) Percent = (unsigned char)(25 + (BatteryMillivolts - 3740) * 35 / 160);
    if (BatteryMillivolts >= 3900) Percent = (unsigned char)(60 + (BatteryMillivolts - 3900) * 25 / 160);
    if (BatteryMillivolts >= 4060) Percent = (unsigned char)(85 + (BatteryMillivolts - 4060) * 15 / 120);
    if (BatteryMillivolts >= 4180) Percent = 100;

    return Percent;
}

/** Zero-LED build eliminates PWM timer allocation and LED GPIO switching. */
#ifdef WINYUNQ_NO_LED
#undef  LEDPWMChannel
#define OpenLED()               ((void)0)
#define CloseLED()              ((void)0)
#endif

/** Internal DC-DC buck converter enabled by default (3.5mA RX vs 7.5mA LDO). */
#ifndef DCDC_ENABLE
#define DCDC_ENABLE             1
#endif

#endif /* BOARD_CH591D */
#endif /* WINYUNQ_BOARD_CONFIG_CH591D_H */
