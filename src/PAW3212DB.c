/**
 * @file PAW3212DB.c
 * @brief PixArt PAW3212DB-TJDT / PAW3220DB-TJDS hardware SPI0 driver for CH591D.
 *
 * Implemented under Offensive Programming:
 *  - Domain-first hardware SPI0 transactions at 1.875 MHz (Fsys 60MHz / 32 < 2MHz max).
 *  - Zero defensive guards, null checks, or fallback rollbacks; preconditions live in PAW3212DB.h.
 *  - Native PB4 (20mA push-pull) power-rail gating with anti-backpower SPI pull-down.
 */
#include "PAW3212DB.h"
#include "CH59x_common.h"

/* ============================================================================
 * Hardware Pin Masks (CH591D Rev 2.4 Contract)
 * ============================================================================ */
#define PAW3212_PIN_NCS     GPIO_Pin_11  /* PA11 (Pin 1)  */
#define PAW3212_PIN_SCLK    GPIO_Pin_13  /* PA13 (Pin 19) */
#define PAW3212_PIN_MOSI    GPIO_Pin_14  /* PA14 (Pin 18) -> 3.3kOhm -> SDIO */
#define PAW3212_PIN_MISO    GPIO_Pin_15  /* PA15 (Pin 17) -> SDIO direct */
#define PAW3212_PIN_MOT     GPIO_Pin_8   /* PA8  (Pin 6)  -> MOTION active-low */
#define PAW3212_PIN_PWR     GPIO_Pin_4   /* PB4  (Pin 11) -> 20mA SENSOR_PWR rail */

/* SPI0 clock divider: 60MHz / 32 = 1.875 MHz (strictly below PAW3212DB 2MHz FSCLK max) */
#define PAW3212_SPI0_CLK_DIV  32u

static PAW3212DB_State  s_PawState     = PAW3212DB_UNCONFIGURED;
static unsigned short   s_ProductId    = 0u;

/* ============================================================================
 * Internal Hardware SPI0 Primitives (3-Wire SDIO over 4-Wire Native SPI0)
 * ============================================================================ */

static void PAW3212_BusInit(void)
{
    GPIOA_SetBits(PAW3212_PIN_NCS | PAW3212_PIN_SCLK | PAW3212_PIN_MOSI);
    GPIOA_ModeCfg(PAW3212_PIN_NCS | PAW3212_PIN_SCLK | PAW3212_PIN_MOSI, GPIO_ModeOut_PP_5mA);
    GPIOA_ModeCfg(PAW3212_PIN_MISO, GPIO_ModeIN_Floating);
    GPIOA_ModeCfg(PAW3212_PIN_MOT, GPIO_ModeIN_PU);

    R8_SPI0_CLOCK_DIV = PAW3212_SPI0_CLK_DIV;
    R8_SPI0_CTRL_MOD  = RB_SPI_ALL_CLEAR;
    R8_SPI0_CTRL_MOD  = RB_SPI_MOSI_OE | RB_SPI_SCK_OE | RB_SPI_MST_SCK_MOD; /* Mode 3 (CPOL=1, CPHA=1) */
    R8_SPI0_CTRL_CFG &= ~RB_SPI_BIT_ORDER;                                   /* MSB first */
}

static void PAW3212_SpiSendByte(unsigned char Byte)
{
    R8_SPI0_CTRL_MOD &= ~RB_SPI_FIFO_DIR;
    R8_SPI0_BUFFER = Byte;
    while (!(R8_SPI0_INT_FLAG & RB_SPI_FREE))
    {
    }
}

static unsigned char PAW3212_SpiRecvByte(void)
{
    /* Release MOSI to Hi-Z during read phase so SDIO has zero contention */
    R8_SPI0_CTRL_MOD &= ~RB_SPI_MOSI_OE;
    GPIOA_ModeCfg(PAW3212_PIN_MOSI, GPIO_ModeIN_Floating);

    R8_SPI0_CTRL_MOD &= ~RB_SPI_FIFO_DIR;
    R8_SPI0_BUFFER = 0xFFu;
    while (!(R8_SPI0_INT_FLAG & RB_SPI_FREE))
    {
    }
    unsigned char Value = R8_SPI0_BUFFER;

    GPIOA_ModeCfg(PAW3212_PIN_MOSI, GPIO_ModeOut_PP_5mA);
    R8_SPI0_CTRL_MOD |= RB_SPI_MOSI_OE;
    return Value;
}

static unsigned char PAW3212_ReadReg(unsigned char RegAddr)
{
    GPIOA_ResetBits(PAW3212_PIN_NCS);
    DelayUs(2);                                  /* tNCS-LEAD >= 1us */
    PAW3212_SpiSendByte((unsigned char)(RegAddr & 0x7Fu));
    DelayUs(3);                                  /* tHOLD / tDLY-RD turnaround */
    unsigned char Value = PAW3212_SpiRecvByte();
    DelayUs(2);                                  /* tNCS-LAG >= 1us */
    GPIOA_SetBits(PAW3212_PIN_NCS);
    DelayUs(2);                                  /* tNCS-HI >= 2us */
    return Value;
}

static void PAW3212_WriteReg(unsigned char RegAddr, unsigned char Value)
{
    GPIOA_ResetBits(PAW3212_PIN_NCS);
    DelayUs(2);                                  /* tNCS-LEAD >= 1us */
    PAW3212_SpiSendByte((unsigned char)(RegAddr | PAW3212DB_SPI_WRITE_BIT));
    PAW3212_SpiSendByte(Value);
    DelayUs(2);                                  /* tNCS-LAG >= 1us */
    GPIOA_SetBits(PAW3212_PIN_NCS);
    DelayUs(2);                                  /* tNCS-HI >= 2us */
}

static signed short PAW3212_SignExtend12(unsigned short Raw12)
{
    unsigned short Masked = (unsigned short)(Raw12 & 0x0FFFu);
    if (Masked & 0x0800u)
    {
        Masked |= 0xF000u;
    }
    return (signed short)Masked;
}

/* ============================================================================
 * Public Interface
 * ============================================================================ */

void PAW3212DB_Init(void)
{
    s_PawState = PAW3212DB_STARTING;

    /* 1. Power sensor & optical LED rail via PB4 (20mA push-pull) + stabilize 4.7uF VDDA */
    GPIOB_SetBits(PAW3212_PIN_PWR);
    GPIOB_ModeCfg(PAW3212_PIN_PWR, GPIO_ModeOut_PP_20mA);
    DelayMs(10);

    /* 2. Configure SPI0 and pulse NCS low for tNCSPU >= 1ms to lock 3-wire SPI mode */
    PAW3212_BusInit();
    GPIOA_ResetBits(PAW3212_PIN_NCS);
    DelayMs(2);
    GPIOA_SetBits(PAW3212_PIN_NCS);
    DelayUs(10);

    /* 3. Verify Product_ID1 (0x30) and Product_ID2 (0x02 for PAW3212DB) */
    unsigned char Id1 = PAW3212_ReadReg(PAW3212DB_REG_PRODUCT_ID1);
    unsigned char Id2 = PAW3212_ReadReg(PAW3212DB_REG_PRODUCT_ID2);
    s_ProductId = (unsigned short)(((unsigned short)Id2 << 8) | Id1);

    if (Id1 != PAW3212DB_PID1_EXPECTED)
    {
        s_PawState = PAW3212DB_NOT_FOUND;
        return;
    }

    /* 4. Full software reset to establish deterministic register baseline */
    PAW3212_WriteReg(PAW3212DB_REG_CONFIGURATION, PAW3212DB_CFG_RESET);
    DelayMs(5);

    /* 5. Enable Sleep3 (4uA) in Configuration (0x06), unlock >0x09, set 12-bit + CPI */
    unsigned char Cfg = PAW3212_ReadReg(PAW3212DB_REG_CONFIGURATION);
    PAW3212_WriteReg(PAW3212DB_REG_CONFIGURATION, (unsigned char)(Cfg | PAW3212DB_CFG_SLP3_ENH));

    PAW3212_WriteReg(PAW3212DB_REG_WRITE_PROTECT, PAW3212DB_WP_UNLOCK);
    PAW3212_WriteReg(PAW3212DB_REG_MOUSE_OPTION, PAW3212DB_OPT_XY12BIT);
    PAW3212_WriteReg(PAW3212DB_REG_CPI_X, PAW3212DB_CPI_DEFAULT);
    PAW3212_WriteReg(PAW3212DB_REG_CPI_Y, PAW3212DB_CPI_DEFAULT);
    PAW3212_WriteReg(PAW3212DB_REG_WRITE_PROTECT, PAW3212DB_WP_LOCK);

    /* 6. Readback verification of 12-bit option */
    unsigned char OptReadback = PAW3212_ReadReg(PAW3212DB_REG_MOUSE_OPTION);
    if ((OptReadback & PAW3212DB_OPT_XY12BIT) == 0u)
    {
        s_PawState = PAW3212DB_ERROR;
        return;
    }

    /* 7. Arm PA8 MOTION falling-edge interrupt for low-latency wakeup */
    GPIOA_ITModeCfg(PAW3212_PIN_MOT, GPIO_ITMode_FallEdge);
    GPIOA_ClearITFlagBit(PAW3212_PIN_MOT);

    s_PawState = PAW3212DB_READY;
}

PAW3212DB_State PAW3212DB_GetState(void)
{
    return s_PawState;
}

unsigned short PAW3212DB_GetProductID(void)
{
    return s_ProductId;
}

unsigned char PAW3212DB_ReadMotion(signed short *OutDeltaX, signed short *OutDeltaY)
{
    *OutDeltaX = 0;
    *OutDeltaY = 0;

    unsigned char Status = PAW3212_ReadReg(PAW3212DB_REG_MOTION_STATUS);
    if ((Status & PAW3212DB_MOTION_BIT) == 0u)
    {
        return 0u;
    }

    unsigned char LoX = PAW3212_ReadReg(PAW3212DB_REG_DELTA_X);
    unsigned char LoY = PAW3212_ReadReg(PAW3212DB_REG_DELTA_Y);
    unsigned char HiXY = PAW3212_ReadReg(PAW3212DB_REG_DELTA_XY_HI);

    unsigned short RawX = (unsigned short)(((unsigned short)(HiXY & 0xF0u) << 4) | LoX);
    unsigned short RawY = (unsigned short)(((unsigned short)(HiXY & 0x0Fu) << 8) | LoY);

    *OutDeltaX = PAW3212_SignExtend12(RawX);
    *OutDeltaY = PAW3212_SignExtend12(RawY);
    return 1u;
}

void PAW3212DB_SetCpi(unsigned char CpiCodeX, unsigned char CpiCodeY)
{
    PAW3212_WriteReg(PAW3212DB_REG_WRITE_PROTECT, PAW3212DB_WP_UNLOCK);
    PAW3212_WriteReg(PAW3212DB_REG_CPI_X, (unsigned char)(CpiCodeX & 0x3Fu));
    PAW3212_WriteReg(PAW3212DB_REG_CPI_Y, (unsigned char)(CpiCodeY & 0x3Fu));
    PAW3212_WriteReg(PAW3212DB_REG_WRITE_PROTECT, PAW3212DB_WP_LOCK);
}

unsigned char PAW3212DB_ReadImageQuality(void)
{
    return PAW3212_ReadReg(PAW3212DB_REG_IQC);
}

unsigned char PAW3212DB_PowerDown(void)
{
    unsigned char Cfg = PAW3212_ReadReg(PAW3212DB_REG_CONFIGURATION);
    PAW3212_WriteReg(PAW3212DB_REG_CONFIGURATION, (unsigned char)(Cfg | PAW3212DB_CFG_PD_ENH));
    s_PawState = PAW3212DB_POWERED_DOWN;
    return 1u;
}

void PAW3212DB_HardPowerOff(void)
{
    /* 1. Clear hardware SPI0 and clamp all signal lines to 0V (anti-backpower) */
    R8_SPI0_CTRL_MOD = RB_SPI_ALL_CLEAR;
    GPIOA_ModeCfg(
        PAW3212_PIN_NCS | PAW3212_PIN_SCLK | PAW3212_PIN_MOSI | PAW3212_PIN_MISO | PAW3212_PIN_MOT,
        GPIO_ModeIN_PD
    );

    /* 2. Cut PB4 power rail: 0uA on both PAW3212DB/PAW3220DB and external optical LED */
    GPIOB_ResetBits(PAW3212_PIN_PWR);
    GPIOB_ModeCfg(PAW3212_PIN_PWR, GPIO_ModeOut_PP_5mA);

    s_PawState = PAW3212DB_POWERED_DOWN;
}
