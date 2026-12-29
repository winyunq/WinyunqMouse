/**
 * @file OpticalSensor.h
 * @brief Compile-time modular optical sensor interface for WinyunqMouse.
 *
 * Selects the active sensor driver at compile time via Makefile flag:
 *   - Default / -DSENSOR_PAW3805EK=1 : PixArt PAW3805EK-CJV1 (3000 CPI, Track-On-Glass)
 *   - -DSENSOR_PAW3212DB=1           : PixArt PAW3212DB-TJDT / PAW3220DB-TJDS (DIP-8, ultra-low-power)
 *
 * Zero runtime dispatch overhead; callers invoke OpticalSensor_* directly.
 */
#ifndef WINYUNQ_OPTICAL_SENSOR_H
#define WINYUNQ_OPTICAL_SENSOR_H

#if defined(SENSOR_PAW3212DB)

#include "PAW3212DB.h"

typedef PAW3212DB_State OpticalSensor_State;

#define OPTICAL_SENSOR_UNCONFIGURED  PAW3212DB_UNCONFIGURED
#define OPTICAL_SENSOR_STARTING      PAW3212DB_STARTING
#define OPTICAL_SENSOR_READY         PAW3212DB_READY
#define OPTICAL_SENSOR_NOT_FOUND     PAW3212DB_NOT_FOUND
#define OPTICAL_SENSOR_POWERED_DOWN  PAW3212DB_POWERED_DOWN
#define OPTICAL_SENSOR_ERROR         PAW3212DB_ERROR

#define OpticalSensor_Init()                 PAW3212DB_Init()
#define OpticalSensor_GetState()             PAW3212DB_GetState()
#define OpticalSensor_GetProductID()         PAW3212DB_GetProductID()
#define OpticalSensor_ReadMotion(dx, dy)     PAW3212DB_ReadMotion((dx), (dy))
#define OpticalSensor_SetCpi(cx, cy)         PAW3212DB_SetCpi((cx), (cy))
#define OpticalSensor_ReadImageQuality()     PAW3212DB_ReadImageQuality()
#define OpticalSensor_PowerDown()            PAW3212DB_PowerDown()
#define OpticalSensor_HardPowerOff()         PAW3212DB_HardPowerOff()

#else /* Default: SENSOR_PAW3805EK */

#include "PAW3805EK.h"

typedef PAW3805EK_State OpticalSensor_State;

#define OPTICAL_SENSOR_UNCONFIGURED  PAW3805EK_UNCONFIGURED
#define OPTICAL_SENSOR_STARTING      PAW3805EK_STARTING
#define OPTICAL_SENSOR_READY         PAW3805EK_READY
#define OPTICAL_SENSOR_NOT_FOUND     PAW3805EK_NOT_FOUND
#define OPTICAL_SENSOR_POWERED_DOWN  PAW3805EK_POWERED_DOWN
#define OPTICAL_SENSOR_ERROR         PAW3805EK_ERROR

#define OpticalSensor_Init()                 PAW3805EK_Init()
#define OpticalSensor_GetState()             PAW3805EK_GetState()
#define OpticalSensor_GetProductID()         PAW3805EK_GetProductID()
#define OpticalSensor_ReadMotion(dx, dy)     PAW3805EK_ReadMotion((dx), (dy))
#define OpticalSensor_SetCpi(cx, cy)         ((void)(cx), (void)(cy))
#define OpticalSensor_ReadImageQuality()     ((unsigned char)0)
#define OpticalSensor_PowerDown()            PAW3805EK_PowerDown()
#define OpticalSensor_HardPowerOff()         PAW3805EK_HardPowerOff()

#endif /* SENSOR_PAW3212DB */

#endif /* WINYUNQ_OPTICAL_SENSOR_H */
