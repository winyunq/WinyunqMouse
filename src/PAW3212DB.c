/**
 * @file PAW3212DB.c
 * @brief PixArt PAW3212DB-TJDT / PAW3220DB-TJDS 硬件 SPI0 驱动（CH591D）。
 * @details 严格遵循进攻性编程：SPI0 时钟分频固定为 1.875 MHz（低于 2 MHz 器件上限），
 * 所有调用契约写在 PAW3212DB.h，函数体不含防御性空指针检查或参数钳位。
 */
#include "PAW3212DB.h"
#include "CH59x_common.h"

#define PawPinNcs     GPIO_Pin_11 /**< PA11 (Pin 1)  片选，低有效 */
#define PawPinSclk    GPIO_Pin_13 /**< PA13 (Pin 19) SPI0 时钟 */
#define PawPinMosi    GPIO_Pin_14 /**< PA14 (Pin 18) 经 3.3 kOhm 限流电阻接 SDIO */
#define PawPinMiso    GPIO_Pin_15 /**< PA15 (Pin 17) 直连 SDIO 读回 */
#define PawPinMot     GPIO_Pin_8  /**< PA8  (Pin 6)  MOTION 低有效中断 */
#define PawPinPwr     GPIO_Pin_4  /**< PB4  (Pin 11) 20 mA 传感器供电轨 */
#define PawSpiClkDiv  32u         /**< 60 MHz / 32 = 1.875 MHz，严格低于 2 MHz FSCLK 上限 */

static PAW3212DB_State PawState  = PAW3212DB_UNCONFIGURED;
static unsigned short  ProductId = 0u;

/**
 * @brief 初始化 CH591D 硬件 SPI0 为 Mode 3（CPOL=1, CPHA=1）主模式及 3 线半双工 SDIO 引脚。
 * @post NCS/SCLK/MOSI 处于高电平空闲态，MISO 浮空输入，MOT 内部上拉。
 */
static void PawBusInit(void)
{
    GPIOA_SetBits(PawPinNcs | PawPinSclk | PawPinMosi);
    GPIOA_ModeCfg(PawPinNcs | PawPinSclk | PawPinMosi, GPIO_ModeOut_PP_5mA);
    GPIOA_ModeCfg(PawPinMiso, GPIO_ModeIN_Floating);
    GPIOA_ModeCfg(PawPinMot, GPIO_ModeIN_PU);

    R8_SPI0_CLOCK_DIV = PawSpiClkDiv;
    R8_SPI0_CTRL_MOD  = RB_SPI_ALL_CLEAR;
    R8_SPI0_CTRL_MOD  = RB_SPI_MOSI_OE | RB_SPI_SCK_OE | RB_SPI_MST_SCK_MOD;
    R8_SPI0_CTRL_CFG &= ~RB_SPI_BIT_ORDER;
}

/**
 * @brief 通过硬件 SPI0 发送单字节并等待移位完成。
 * @param Byte 待发送字节（地址帧或写数据帧）。
 */
static void PawSpiSendByte(unsigned char Byte)
{
    R8_SPI0_CTRL_MOD &= ~RB_SPI_FIFO_DIR;
    R8_SPI0_BUFFER = Byte;
    while (!(R8_SPI0_INT_FLAG & RB_SPI_FREE))
    {
    }
}

/**
 * @brief 释放 MOSI 为高阻态后在 SDIO 上读回单字节，避免与传感器驱动端总线冲突。
 * @return 从 MISO 采样得到的寄存器字节。
 */
static unsigned char PawSpiRecvByte(void)
{
    R8_SPI0_CTRL_MOD &= ~RB_SPI_MOSI_OE;
    GPIOA_ModeCfg(PawPinMosi, GPIO_ModeIN_Floating);

    R8_SPI0_CTRL_MOD &= ~RB_SPI_FIFO_DIR;
    R8_SPI0_BUFFER = 0xFFu;
    while (!(R8_SPI0_INT_FLAG & RB_SPI_FREE))
    {
    }
    unsigned char Value = R8_SPI0_BUFFER;

    GPIOA_ModeCfg(PawPinMosi, GPIO_ModeOut_PP_5mA);
    R8_SPI0_CTRL_MOD |= RB_SPI_MOSI_OE;
    return Value;
}

/**
 * @brief 读取 PAW3212DB/PAW3220DB 单个寄存器，满足手册 tNCS-LEAD/tDLY-RD/tNCS-HI 时序。
 * @param RegAddr 7 位寄存器地址（bit7=0 表示读）。
 * @return 寄存器当前值。
 */
static unsigned char PawReadReg(unsigned char RegAddr)
{
    GPIOA_ResetBits(PawPinNcs);
    DelayUs(2);
    PawSpiSendByte(RegAddr);
    DelayUs(3);
    unsigned char Value = PawSpiRecvByte();
    DelayUs(2);
    GPIOA_SetBits(PawPinNcs);
    DelayUs(2);
    return Value;
}

/**
 * @brief 写入 PAW3212DB/PAW3220DB 单个寄存器（自动置位 bit7 写标志）。
 * @param RegAddr 7 位寄存器地址。
 * @param Value 待写入字节。
 */
static void PawWriteReg(unsigned char RegAddr, unsigned char Value)
{
    GPIOA_ResetBits(PawPinNcs);
    DelayUs(2);
    PawSpiSendByte((unsigned char)(RegAddr | PAW3212DB_SPI_WRITE_BIT));
    PawSpiSendByte(Value);
    DelayUs(2);
    GPIOA_SetBits(PawPinNcs);
    DelayUs(2);
}

/**
 * @brief 将 12 位二进制补码位移符号扩展为 16 位有符号整数。
 * @param Raw12 低 12 位有效的原始位移值。
 * @return 范围 [-2048, +2047] 的有符号位移。
 */
static signed short PawSignExtend12(unsigned short Raw12)
{
    unsigned short Masked = (unsigned short)(Raw12 & 0x0FFFu);
    if (Masked & 0x0800u)
    {
        Masked |= 0xF000u;
    }
    return (signed short)Masked;
}

void PAW3212DB_Init(void)
{
    PawState = PAW3212DB_STARTING;

    GPIOB_SetBits(PawPinPwr);
    GPIOB_ModeCfg(PawPinPwr, GPIO_ModeOut_PP_20mA);
    DelayMs(10);

    PawBusInit();
    GPIOA_ResetBits(PawPinNcs);
    DelayMs(2);
    GPIOA_SetBits(PawPinNcs);
    DelayUs(10);

    unsigned char Id1 = PawReadReg(PAW3212DB_REG_PRODUCT_ID1);
    unsigned char Id2 = PawReadReg(PAW3212DB_REG_PRODUCT_ID2);
    ProductId = (unsigned short)(((unsigned short)Id2 << 8) | Id1);

    if (Id1 != PAW3212DB_PID1_EXPECTED)
    {
        PawState = PAW3212DB_NOT_FOUND;
        return;
    }

    PawWriteReg(PAW3212DB_REG_CONFIGURATION, PAW3212DB_CFG_RESET);
    DelayMs(5);

    unsigned char Cfg = PawReadReg(PAW3212DB_REG_CONFIGURATION);
    PawWriteReg(PAW3212DB_REG_CONFIGURATION, (unsigned char)(Cfg | PAW3212DB_CFG_SLP3_ENH));

    PawWriteReg(PAW3212DB_REG_WRITE_PROTECT, PAW3212DB_WP_UNLOCK);
    PawWriteReg(PAW3212DB_REG_MOUSE_OPTION, PAW3212DB_OPT_XY12BIT);
    PawWriteReg(PAW3212DB_REG_CPI_X, PAW3212DB_CPI_DEFAULT);
    PawWriteReg(PAW3212DB_REG_CPI_Y, PAW3212DB_CPI_DEFAULT);
    PawWriteReg(PAW3212DB_REG_WRITE_PROTECT, PAW3212DB_WP_LOCK);

    unsigned char OptReadback = PawReadReg(PAW3212DB_REG_MOUSE_OPTION);
    if ((OptReadback & PAW3212DB_OPT_XY12BIT) == 0u)
    {
        PawState = PAW3212DB_ERROR;
        return;
    }

    GPIOA_ITModeCfg(PawPinMot, GPIO_ITMode_FallEdge);
    GPIOA_ClearITFlagBit(PawPinMot);
    PawState = PAW3212DB_READY;
}

PAW3212DB_State PAW3212DB_GetState(void)
{
    return PawState;
}

unsigned short PAW3212DB_GetProductID(void)
{
    return ProductId;
}

unsigned char PAW3212DB_ReadMotion(signed short *OutDeltaX, signed short *OutDeltaY)
{
    *OutDeltaX = 0;
    *OutDeltaY = 0;

    unsigned char Status = PawReadReg(PAW3212DB_REG_MOTION_STATUS);
    if ((Status & PAW3212DB_MOTION_BIT) == 0u)
    {
        return 0u;
    }

    unsigned char LoX  = PawReadReg(PAW3212DB_REG_DELTA_X);
    unsigned char LoY  = PawReadReg(PAW3212DB_REG_DELTA_Y);
    unsigned char HiXY = PawReadReg(PAW3212DB_REG_DELTA_XY_HI);

    unsigned short RawX = (unsigned short)(((unsigned short)(HiXY & 0xF0u) << 4) | LoX);
    unsigned short RawY = (unsigned short)(((unsigned short)(HiXY & 0x0Fu) << 8) | LoY);

    *OutDeltaX = PawSignExtend12(RawX);
    *OutDeltaY = PawSignExtend12(RawY);
    return 1u;
}

void PAW3212DB_SetCpi(unsigned char CpiCodeX, unsigned char CpiCodeY)
{
    PawWriteReg(PAW3212DB_REG_WRITE_PROTECT, PAW3212DB_WP_UNLOCK);
    PawWriteReg(PAW3212DB_REG_CPI_X, CpiCodeX);
    PawWriteReg(PAW3212DB_REG_CPI_Y, CpiCodeY);
    PawWriteReg(PAW3212DB_REG_WRITE_PROTECT, PAW3212DB_WP_LOCK);
}

unsigned char PAW3212DB_ReadImageQuality(void)
{
    return PawReadReg(PAW3212DB_REG_IQC);
}

unsigned char PAW3212DB_PowerDown(void)
{
    unsigned char Cfg = PawReadReg(PAW3212DB_REG_CONFIGURATION);
    PawWriteReg(PAW3212DB_REG_CONFIGURATION, (unsigned char)(Cfg | PAW3212DB_CFG_PD_ENH));
    PawState = PAW3212DB_POWERED_DOWN;
    return 1u;
}

void PAW3212DB_HardPowerOff(void)
{
    R8_SPI0_CTRL_MOD = RB_SPI_ALL_CLEAR;
    GPIOA_ModeCfg(
        PawPinNcs | PawPinSclk | PawPinMosi | PawPinMiso | PawPinMot,
        GPIO_ModeIN_PD
    );
    GPIOB_ResetBits(PawPinPwr);
    GPIOB_ModeCfg(PawPinPwr, GPIO_ModeOut_PP_5mA);
    PawState = PAW3212DB_POWERED_DOWN;
}
