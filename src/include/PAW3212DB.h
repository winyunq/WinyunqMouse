/**
 * @file PAW3212DB.h
 * @brief PixArt PAW3212DB-TJDT / PAW3220DB-TJDS 3-wire SPI0 driver contract.
 *
 * Register addresses and bitfields match PixArt PAW3212DB-TJDT-DS-R1.2-19112014
 * (Section 16-17, High Voltage Segment 2.1V-3.6V with 4.7uF on VDDA).
 * Uses CH591D native hardware SPI0 (PA13 SCK0, PA14 MOSI via 3.3kOhm, PA15 MISO,
 * PA11 NCS, PA8 MOTION) and PB4 (20mA push-pull) direct power rail control.
 */
#ifndef WINYUNQ_PAW3212DB_H
#define WINYUNQ_PAW3212DB_H

/* ============================================================================
 * Datasheet-Verified Register Map (PAW3212DB-TJDT / PAW3220DB-TJDS)
 * ============================================================================ */
#define PAW3212DB_REG_PRODUCT_ID1     0x00u  /**< R   Default 0x30 (PID[11:4]) */
#define PAW3212DB_REG_PRODUCT_ID2     0x01u  /**< R   Default 0x02 (PID[3:0] | VID[3:0]) */
#define PAW3212DB_REG_MOTION_STATUS   0x02u  /**< R   Bit7=Motion, Bit4=DYOVF, Bit3=DXOVF */
#define PAW3212DB_REG_DELTA_X         0x03u  /**< R   8-bit 2's complement Delta_X[7:0] */
#define PAW3212DB_REG_DELTA_Y         0x04u  /**< R   8-bit 2's complement Delta_Y[7:0] */
#define PAW3212DB_REG_OPERATION_MODE  0x05u  /**< R/W Default 0xB8 (Sleep1/2 & Wakeup) */
#define PAW3212DB_REG_CONFIGURATION   0x06u  /**< R/W Default 0x11 (Reset, Slp3_Enh, PD_Enh) */
#define PAW3212DB_REG_WRITE_PROTECT   0x09u  /**< R/W 0x5A=Unlock regs >0x09, 0x00=Lock */
#define PAW3212DB_REG_SLEEP1          0x0Au  /**< R/W Default 0x77 (Slp1_Freq[7:4], Etm[3:0]) */
#define PAW3212DB_REG_SLEEP2          0x0Bu  /**< R/W Default 0x10 */
#define PAW3212DB_REG_SLEEP3          0x0Cu  /**< R/W Default 0x70 */
#define PAW3212DB_REG_CPI_X           0x0Du  /**< R/W Default 0x1B (38 CPI/step, range 16..63) */
#define PAW3212DB_REG_CPI_Y           0x0Eu  /**< R/W Default 0x1B (38 CPI/step, range 16..63) */
#define PAW3212DB_REG_DELTA_XY_HI     0x12u  /**< R   [7:4]=X[11:8], [3:0]=Y[11:8] (12-bit mode) */
#define PAW3212DB_REG_IQC             0x13u  /**< R   Image Quality Complement (0..255, lower=better) */
#define PAW3212DB_REG_SHUTTER         0x14u  /**< R   [4:0] LED shutter index ((N+1)*7.1us) */
#define PAW3212DB_REG_FRAME_AVG       0x17u  /**< R   Average frame brightness (0..255) */
#define PAW3212DB_REG_MOUSE_OPTION    0x19u  /**< R/W Bit5=XY_SW, Bit4=Y_Inv, Bit3=X_Inv, Bit2=12bit */
#define PAW3212DB_REG_SPI_MODE        0x26u  /**< R/W Default 0xB4 (3-wire SPI default) */

/* Register bitfields and protocol constants */
#define PAW3212DB_PID1_EXPECTED       0x30u
#define PAW3212DB_MOTION_BIT          0x80u
#define PAW3212DB_CFG_RESET           0x80u
#define PAW3212DB_CFG_SLP3_ENH        0x20u
#define PAW3212DB_CFG_PD_ENH          0x08u
#define PAW3212DB_WP_UNLOCK           0x5Au
#define PAW3212DB_WP_LOCK             0x00u
#define PAW3212DB_OPT_XY12BIT         0x04u
#define PAW3212DB_SPI_WRITE_BIT       0x80u

/** Default CPI register code (32 * 38 = 1216 CPI on PAW3212DB; valid domain [16..63]). */
#ifndef PAW3212DB_CPI_DEFAULT
#define PAW3212DB_CPI_DEFAULT         0x20u
#endif

/** Driver lifecycle states. */
typedef enum
{
    PAW3212DB_UNCONFIGURED = 0,  /**< Driver has not been initialized since boot. */
    PAW3212DB_STARTING,          /**< Power rail active; awaiting register handshake. */
    PAW3212DB_READY,             /**< Product ID verified, 12-bit mode & Sleep3 armed. */
    PAW3212DB_NOT_FOUND,         /**< Product_ID1 != 0x30 on SPI0 bus. */
    PAW3212DB_POWERED_DOWN,      /**< Software Power-Down or PB4 hard power-off active. */
    PAW3212DB_ERROR              /**< Register readback mismatch after configuration. */
} PAW3212DB_State;

/**
 * Powers on the PAW3212DB/PAW3220DB rail via PB4, configures hardware SPI0,
 * verifies Product_ID1 (0x30), enables 12-bit motion output and Sleep3, and
 * arms the PA8 MOTION falling-edge interrupt.
 *
 * @pre BLE/TMOS and 60MHz system clock are initialized; PA11/13/14/15, PA8, and PB4
 *      are wired per BoardConfig_CH591D.h.
 * @post State transitions to PAW3212DB_READY on ID match, or PAW3212DB_NOT_FOUND /
 *       PAW3212DB_ERROR on bus failure.
 */
void PAW3212DB_Init(void);

/**
 * Returns the current driver lifecycle state without touching the SPI bus.
 *
 * @return Current PAW3212DB_State value.
 */
PAW3212DB_State PAW3212DB_GetState(void);

/**
 * Returns the cached 16-bit Product ID captured during initialization
 * (high byte = Product_ID2, low byte = Product_ID1).
 *
 * @return Cached (Product_ID2 << 8) | Product_ID1.
 */
unsigned short PAW3212DB_GetProductID(void);

/**
 * Reads one 12-bit signed motion sample when Motion_Status bit 7 is set.
 *
 * Reads Motion_Status (0x02) first per datasheet requirement, then fetches
 * Delta_X (0x03), Delta_Y (0x04), and Delta_XY_Hi (0x12) and sign-extends
 * both 12-bit 2's complement deltas into [-2048, +2047].
 *
 * @param OutDeltaX Non-null output pointer receiving signed X counts (0 if no motion).
 * @param OutDeltaY Non-null output pointer receiving signed Y counts (0 if no motion).
 * @pre PAW3212DB_GetState() == PAW3212DB_READY and called from cooperative TMOS context.
 * @post Sensor motion registers are cleared when a sample is returned.
 * @return 1 when valid motion counts were read, 0 when no motion was pending.
 */
unsigned char PAW3212DB_ReadMotion(signed short *OutDeltaX, signed short *OutDeltaY);

/**
 * Updates X and Y CPI resolution registers with write-protect unlock/lock framing.
 *
 * @param CpiCodeX X-axis CPI register code in [16..63] (38 CPI/step on PAW3212DB).
 * @param CpiCodeY Y-axis CPI register code in [16..63] (38 CPI/step on PAW3212DB).
 * @pre PAW3212DB_GetState() == PAW3212DB_READY and called from cooperative TMOS context.
 * @post CPI_X (0x0D) and CPI_Y (0x0E) hold the requested codes and Write_Protect is re-locked.
 */
void PAW3212DB_SetCpi(unsigned char CpiCodeX, unsigned char CpiCodeY);

/**
 * Reads the live Image Quality Complement (IQC, register 0x13) for optical tuning.
 *
 * @pre PAW3212DB_GetState() == PAW3212DB_READY and called from cooperative TMOS context.
 * @return IQC value in [0..255] (lower values indicate sharper surface focus).
 */
unsigned char PAW3212DB_ReadImageQuality(void);

/**
 * Places the sensor into software Power-Down mode (Configuration bit 3 = PD_Enh, ~3uA)
 * while retaining register contents.
 *
 * @pre PAW3212DB_GetState() == PAW3212DB_READY and called from cooperative TMOS context.
 * @post Configuration.PD_Enh is set and driver state becomes PAW3212DB_POWERED_DOWN.
 * @return 1 on command dispatch.
 */
unsigned char PAW3212DB_PowerDown(void);

/**
 * Hard-cuts sensor and optical LED power via PB4 with zero ESD diode back-powering.
 *
 * @pre Called from cooperative TMOS task context on CH591D hardware.
 * @post Hardware SPI0 is disabled, PA8/11/13/14/15 are configured as input pull-down (0V),
 *       PB4 is driven low (0uA on VDD and optical LED), and state is PAW3212DB_POWERED_DOWN.
 */
void PAW3212DB_HardPowerOff(void);

#endif /* WINYUNQ_PAW3212DB_H */
