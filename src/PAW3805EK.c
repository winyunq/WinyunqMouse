/**
 * @file PAW3805EK.c
 * @brief PAW3805EK-CJV1 软件三线 SPI 驱动，无外部收发合并电路。
 * @details 依据 PixArt Product Datasheet v1.4 (03 July 2019), sections 6-9。
 * 本地手册：D:/Download/df74766c5184f1df9371a12c3a45594c.pdf。
 * 表 6：SCLK 高/低、数据建立/保持均 >=250 ns；NCS lead/lag >=1 us、high >=2 us。
 * 双 ID 和初始化寄存器回读都通过后才进入 READY。
 */
#include "PAW3805EK.h"

#if (PAW3805EK_CONFIGURED != 0) && (PAW3805EK_CONFIGURED != 1)
#error "PAW3805EK_CONFIGURED must be 0 or 1"
#endif

static PAW3805EK_State paw_state = PAW3805EK_UNCONFIGURED;
static unsigned short paw_product_id = 0xffff;

#if PAW3805EK_CONFIGURED
#include "CONFIG.h"

/* 1 us 半周期覆盖表 6 的 250 ns 最小值；位循环在 RAM 中执行。 */
#define PAW3805EK_HALF_CLOCK_US 1
#define PAW3805EK_READ_TURNAROUND_US 1

#define PAW_PIN_VALID(port, pin) (((port) == 0 && (pin) >= 0 && (pin) <= 15) || \
                                ((port) == 1 && (pin) >= 0 && (pin) <= 23))
#ifdef BOARD_CH591D
/* CH591D QFN-20: PA12=电池ADC, PB7=左键/BOOT, PB10/PB11=USB; PA13-15 为原生硬件 SPI0 */
#define PAW_PIN_RESERVED(port, pin) (((port) == 0 && (pin) == 12) || \
                                     ((port) == 1 && ((pin) == 7 || (pin) == 10 || (pin) == 11)))
#else
#define PAW_PIN_RESERVED(port, pin) (((port) == 0 && ((pin) == 9 || (pin) == 12 || (pin) == 13)) || \
                                     ((port) == 1 && ((pin) == 10 || (pin) == 11 || (pin) == 22)))
#endif
#define PAW_PINS_EQUAL(ap, an, bp, bn) ((ap) == (bp) && (an) == (bn))
#if !defined(PAW3805EK_MOT_PORT) || !defined(PAW3805EK_MOT_PIN)
#error "Configure the PAW3805EK MOT interrupt GPIO"
#endif
#if !PAW_PIN_VALID(PAW3805EK_MOT_PORT, PAW3805EK_MOT_PIN) || \
    PAW_PIN_RESERVED(PAW3805EK_MOT_PORT, PAW3805EK_MOT_PIN) || \
    (PAW3805EK_MOT_PORT == 1 && (PAW3805EK_MOT_PIN == 8 || PAW3805EK_MOT_PIN == 9 || \
      (PAW3805EK_MOT_PIN >= 16 && PAW3805EK_MOT_PIN <= 21))) || \
    PAW_PINS_EQUAL(PAW3805EK_MOT_PORT, PAW3805EK_MOT_PIN, PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN) || \
    PAW_PINS_EQUAL(PAW3805EK_MOT_PORT, PAW3805EK_MOT_PIN, PAW3805EK_SCLK_PORT, PAW3805EK_SCLK_PIN) || \
    PAW_PINS_EQUAL(PAW3805EK_MOT_PORT, PAW3805EK_MOT_PIN, PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN)
#error "Invalid, conflicting or non-interrupt-capable PAW3805EK MOT GPIO"
#endif
#if !PAW_PIN_VALID(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN) || \
    !PAW_PIN_VALID(PAW3805EK_SCLK_PORT, PAW3805EK_SCLK_PIN) || \
    !PAW_PIN_VALID(PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN)
#error "Invalid PAW3805EK GPIO bank or pin number"
#endif
#if PAW_PIN_RESERVED(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN) || \
    PAW_PIN_RESERVED(PAW3805EK_SCLK_PORT, PAW3805EK_SCLK_PIN) || \
    PAW_PIN_RESERVED(PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN)
#error "PAW3805EK GPIO conflicts with existing UART, battery, LED or button"
#endif
#if PAW_PINS_EQUAL(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, PAW3805EK_SCLK_PORT, PAW3805EK_SCLK_PIN) || \
    PAW_PINS_EQUAL(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN) || \
    PAW_PINS_EQUAL(PAW3805EK_SCLK_PORT, PAW3805EK_SCLK_PIN, PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN)
#error "PAW3805EK NCS, SCLK and SDIO must use different GPIOs"
#endif
#if defined(PAW3805EK_MFIO_PORT) != defined(PAW3805EK_MFIO_PIN)
#error "Specify both PAW3805EK MFIO port and pin, or neither"
#endif
#ifdef PAW3805EK_MFIO_PIN
#if PAW_PINS_EQUAL(PAW3805EK_MOT_PORT, PAW3805EK_MOT_PIN, PAW3805EK_MFIO_PORT, PAW3805EK_MFIO_PIN)
#error "PAW3805EK MOT and MFIO must use different GPIOs"
#endif
#if !PAW_PIN_VALID(PAW3805EK_MFIO_PORT, PAW3805EK_MFIO_PIN) || \
    PAW_PIN_RESERVED(PAW3805EK_MFIO_PORT, PAW3805EK_MFIO_PIN) || \
    PAW_PINS_EQUAL(PAW3805EK_MFIO_PORT, PAW3805EK_MFIO_PIN, PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN) || \
    PAW_PINS_EQUAL(PAW3805EK_MFIO_PORT, PAW3805EK_MFIO_PIN, PAW3805EK_SCLK_PORT, PAW3805EK_SCLK_PIN) || \
    PAW_PINS_EQUAL(PAW3805EK_MFIO_PORT, PAW3805EK_MFIO_PIN, PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN)
#error "Invalid or conflicting PAW3805EK MFIO GPIO"
#endif
#endif

#define PAW_EVENT_PROBE  0x0001
#define PAW_EVENT_VERIFY 0x0002
/* TMOS tick = 0.625 ms；8 ticks = 5 ms，扣除一个 tick 的量化相位仍有
 * 4.375 ms，避免实际复位等待短于已知的 4 ms。 */
#define PAW_RESET_TICKS 8
/* 应用层失败重试策略，不是传感器规定的上电等待时间。 */
#define PAW_RETRY_TICKS 16
#define PAW_PROBE_LIMIT 3

static unsigned char paw_task = INVALID_TASK_ID;
static unsigned char paw_probe_count;
static unsigned char paw_waiting_reset;
static unsigned char paw_sync_phase;
static void paw_diag_set_mode(unsigned char port, unsigned char pin, GPIOModeTypeDef mode);
static GPIOModeTypeDef paw_ble_recv_mode = GPIO_ModeIN_Floating;
#ifdef WINYUNQ_USB_DEBUG
static GPIOModeTypeDef paw_receive_mode = GPIO_ModeIN_Floating;
static unsigned char paw_trace_enabled, paw_trace_index, paw_trace[18];
static struct { uint32_t ticks; unsigned char pins; } paw_wave[64];
static unsigned char paw_wave_count, paw_wave_active, paw_wave_overflow;
static uint32_t paw_wave_hz;
static uint32_t paw_timing[6];
static unsigned char paw_timing_ids[2];
/* INIT report: checkpoints 10..13, wait ticks 14..21, SDIO config 22..23,
 * first failed comparison 24..26, valid checkpoints 27, 18 command/value pairs 28..63. */
static unsigned char paw_init_report[64], paw_init_collecting;
static uint32_t paw_init_wait_started;
static void paw_wave_capture(void);
#endif

/** @brief 设置一个板级 GPIO 电平，端口 0 为 A、1 为 B。 */
__attribute__((always_inline)) static inline void paw_pin_write(unsigned char port, unsigned char pin, unsigned char high)
{
    unsigned long mask = 1UL << pin;
    if (port == 0)
    {
        if (high) GPIOA_SetBits(mask);
        else GPIOA_ResetBits(mask);
    }
    else
    {
        if (high) GPIOB_SetBits(mask);
        else GPIOB_ResetBits(mask);
    }
#ifdef WINYUNQ_USB_DEBUG
    if (paw_wave_active) paw_wave_capture();
#endif
}

/** @brief 配置 GPIO 方向；SDIO 接收时不启用 MCU 内部上拉/下拉。 */
__attribute__((always_inline)) static inline void paw_pin_mode(unsigned char port, unsigned char pin, unsigned char output)
{
    GPIOModeTypeDef mode = output ? GPIO_ModeOut_PP_5mA : paw_ble_recv_mode;
#ifdef WINYUNQ_USB_DEBUG
    if (!output) mode = paw_receive_mode;
#endif
    if (port == 0) GPIOA_ModeCfg(1UL << pin, mode);
    else GPIOB_ModeCfg(1UL << pin, mode);
#ifdef WINYUNQ_USB_DEBUG
    if (paw_wave_active) paw_wave_capture();
#endif
}

/** @brief 驱动 Mode 3 时钟：空闲高电平，下降沿换位，上升沿采样。 */
__attribute__((always_inline)) static inline void paw_clock(unsigned char high)
{
    paw_pin_write(PAW3805EK_SCLK_PORT, PAW3805EK_SCLK_PIN, high);
}

#ifdef WINYUNQ_USB_DEBUG
static unsigned char paw_trace_pins(void)
{
    unsigned long ncs = 1UL << PAW3805EK_NCS_PIN, clock = 1UL << PAW3805EK_SCLK_PIN;
    unsigned long data = 1UL << PAW3805EK_SDIO_PIN;
    unsigned char pins = (PAW3805EK_NCS_PORT ? GPIOB_ReadPortPin(ncs) : GPIOA_ReadPortPin(ncs)) != 0;
    if (PAW3805EK_SCLK_PORT ? GPIOB_ReadPortPin(clock) : GPIOA_ReadPortPin(clock)) pins |= 2;
    if (PAW3805EK_SDIO_PORT ? GPIOB_ReadPortPin(data) : GPIOA_ReadPortPin(data)) pins |= 4;
    if ((PAW3805EK_SDIO_PORT ? R32_PB_DIR : R32_PA_DIR) & data) pins |= 8;
    return pins;
}

static unsigned char paw_init_pins(void)
{
    unsigned char pins = paw_trace_pins();
    unsigned long motion = 1UL << PAW3805EK_MOT_PIN;
    if (PAW3805EK_MOT_PORT ? GPIOB_ReadPortPin(motion) : GPIOA_ReadPortPin(motion)) pins |= 16;
#ifdef PAW3805EK_MFIO_PIN
    unsigned long mfio = 1UL << PAW3805EK_MFIO_PIN;
    if (PAW3805EK_MFIO_PORT ? GPIOB_ReadPortPin(mfio) : GPIOA_ReadPortPin(mfio)) pins |= 32;
#endif
    return pins;
}

static unsigned char paw_init_sdio_config(void)
{
    unsigned long mask = 1UL << PAW3805EK_SDIO_PIN;
    unsigned char config = 0;
    if ((PAW3805EK_SDIO_PORT ? R32_PB_DIR : R32_PA_DIR) & mask) config |= 1;
    if ((PAW3805EK_SDIO_PORT ? R32_PB_PU : R32_PA_PU) & mask) config |= 2;
    if ((PAW3805EK_SDIO_PORT ? R32_PB_PD_DRV : R32_PA_PD_DRV) & mask) config |= 4;
    return config;
}

static void paw_init_elapsed(unsigned char offset)
{
    uint32_t ticks = TMOS_GetSystemClock() - paw_init_wait_started;
    unsigned char i;
    for (i = 0; i < 4; ++i) paw_init_report[offset+i] = (unsigned char)(ticks >> (8*i));
}

static void paw_init_transfer(unsigned char command, unsigned char value)
{
    if (!paw_init_collecting) return;
    unsigned char count = paw_init_report[8];
    if (count == 18) { paw_init_report[9] = 1; return; }
    paw_init_report[28+count*2] = command;
    paw_init_report[29+count*2] = value;
    paw_init_report[8] = count + 1;
}

static void paw_init_finish(unsigned char phase)
{
    paw_init_report[7] = phase;
    paw_init_report[13] = paw_init_pins();
    paw_init_report[23] = paw_init_sdio_config();
    paw_init_report[27] |= 8;
    paw_init_collecting = 0;
}

static void paw_wave_append(uint32_t ticks, unsigned char pins)
{
    if (paw_wave_count && !(pins & 16) && (paw_wave[paw_wave_count-1].pins & 15) == pins) return;
    if (paw_wave_count == 64) { paw_wave_overflow = 1; return; }
    paw_wave[paw_wave_count].ticks = ticks;
    paw_wave[paw_wave_count++].pins = pins;
}

static void paw_wave_capture(void)
{
    uint32_t ticks = TMR0_GetCurrentTimer();
    paw_wave_append(ticks, paw_trace_pins());
}
#define PAW_TRACE_LOW() do { if (paw_trace_enabled) paw_trace[paw_trace_index] = paw_trace_pins(); } while (0)
#define PAW_TRACE_HIGH() do { if (paw_trace_enabled) paw_trace[paw_trace_index++] |= paw_trace_pins() << 4; } while (0)
#else
#define PAW_TRACE_LOW() ((void)0)
#define PAW_TRACE_HIGH() ((void)0)
#endif

#if defined(PAW3805EK_USE_HW_SPI0) && PAW3805EK_USE_HW_SPI0
/**
 * Shifts one MSB-first byte out over hardware SPI0 (PA13=SCK0, PA14=MOSI via 3.3kOhm to SDIO).
 *
 * @param Value Byte to transmit in SPI Mode 3 at 1.875MHz (60MHz / 32).
 * @pre SPI0 master is initialized and chip select PA11 is asserted low.
 * @post PA14 holds push-pull output state and SCLK returns idle-high.
 */
static __HIGH_CODE void paw_send(unsigned char Value)
{
    GPIOA_ModeCfg(GPIO_Pin_14, GPIO_ModeOut_PP_5mA);
    SPI0_MasterSendByte(Value);
}

/**
 * Clocks one MSB-first byte in from PA15 (MISO direct to SDIO) while floating MOSI.
 *
 * @pre SPI0 master is initialized, chip select PA11 is low, and sensor owns SDIO.
 * @post PA14 is restored to push-pull output for the next command phase.
 * @return Byte sampled on SCLK rising edges.
 */
static __HIGH_CODE unsigned char paw_receive(void)
{
    unsigned char Value;

    GPIOA_ModeCfg(GPIO_Pin_14, GPIO_ModeIN_Floating);
    Value = SPI0_MasterRecvByte();
    GPIOA_ModeCfg(GPIO_Pin_14, GPIO_ModeOut_PP_5mA);

    return Value;
}

/**
 * Opens an exclusive SPI0 transaction by asserting PA11 (NCS) low for tNCS-LEAD (1us).
 *
 * @pre No SPI0 transaction is currently active.
 * @post PA14 is push-pull output and PA11 is low.
 */
__attribute__((always_inline)) static inline void paw_begin(void)
{
    GPIOA_ModeCfg(GPIO_Pin_14, GPIO_ModeOut_PP_5mA);
    paw_pin_write(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, 0);
    DelayUs(1);
}

/**
 * Closes an active SPI0 transaction, floats MOSI, and observes tNCS-HI (2us).
 *
 * @pre An SPI0 transaction opened by paw_begin() has completed its final clock edge.
 * @post PA11 is high and PA14 is floating high-Z.
 */
__attribute__((always_inline)) static inline void paw_end(void)
{
    DelayUs(1);
    paw_pin_write(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, 1);
    GPIOA_ModeCfg(GPIO_Pin_14, GPIO_ModeIN_Floating);
    DelayUs(2);
}
#else
/** @brief 在片选有效期间发送一个 MSB-first 字节，结束时 SCLK 为高。 */
static __HIGH_CODE void paw_send(unsigned char value)
{
    unsigned char bit;
    for (bit = 0; bit < 8; ++bit)
    {
        paw_clock(0);
        paw_pin_write(PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN, (value & 0x80) != 0);
        DelayUs(PAW3805EK_HALF_CLOCK_US);
        PAW_TRACE_LOW();
        paw_clock(1);
        DelayUs(PAW3805EK_HALF_CLOCK_US);
        PAW_TRACE_HIGH();
        value <<= 1;
    }
}

/** @brief SDIO 已释放为输入时接收一个 MSB-first 字节。 */
static __HIGH_CODE unsigned char paw_receive(void)
{
    unsigned char bit, value = 0, sample;
    unsigned long mask = 1UL << PAW3805EK_SDIO_PIN;
    for (bit = 0; bit < 8; ++bit)
    {
        paw_clock(0);
        DelayUs(PAW3805EK_HALF_CLOCK_US);
        PAW_TRACE_LOW();
        paw_clock(1);
        value <<= 1;
#ifdef WINYUNQ_USB_DEBUG
        uint32_t sampled_at = paw_wave_active ? TMR0_GetCurrentTimer() : 0;
#endif
        if (PAW3805EK_SDIO_PORT == 0)
            sample = GPIOA_ReadPortPin(mask) != 0;
        else
            sample = GPIOB_ReadPortPin(mask) != 0;
        value |= sample;
#ifdef WINYUNQ_USB_DEBUG
        if (paw_wave_active) paw_wave_append(sampled_at, (paw_trace_pins() & ~4) | (sample ? 4 : 0) | 16);
#endif
        DelayUs(PAW3805EK_HALF_CLOCK_US);
        PAW_TRACE_HIGH();
    }
    return value;
}

/** @brief 打开独占总线事务；不屏蔽中断。 */
__attribute__((always_inline)) static inline void paw_begin(void)
{
    paw_pin_mode(PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN, 1);
    paw_pin_write(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, 0);
    DelayUs(PAW3805EK_HALF_CLOCK_US);
}

/** @brief 先释放片选，再释放 SDIO，保留高电平空闲时钟。 */
__attribute__((always_inline)) static inline void paw_end(void)
{
    DelayUs(1); /* tNCS-LAG >=1 us。 */
    paw_pin_write(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, 1);
    paw_pin_mode(PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN, 0);
    DelayUs(2); /* tNCS-HI >=2 us，包括背靠背的寄存器访问。 */
}

#endif /* PAW3805EK_USE_HW_SPI0 */

/** @brief 地址保持等待后释放 SDIO，再开始接收时钟。 */
static __HIGH_CODE unsigned char paw_read(unsigned char address)
{
    unsigned char value;
#ifdef WINYUNQ_USB_DEBUG
    if (paw_trace_enabled)
    {
        paw_trace_index = 0; paw_trace[16] = address;
        paw_wave_hz = GetSysClock();
        /* TMR0 is unused by this application's HAL/RTC scheduler; no timer IRQ or pin output. */
        TMR0_TimerInit(0x03ffffff);
        paw_wave_count = paw_wave_overflow = 0;
        paw_wave_active = 1;
        paw_wave_capture();
    }
#endif
    paw_begin();
    paw_send(address & 0x7f);
    DelayUs(PAW3805EK_READ_TURNAROUND_US);
#if !defined(PAW3805EK_USE_HW_SPI0) || !PAW3805EK_USE_HW_SPI0
    paw_pin_mode(PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN, 0);
#endif
    value = paw_receive();
    paw_end();
#ifdef WINYUNQ_USB_DEBUG
    if (paw_trace_enabled)
    {
        paw_trace[17] = value;
        paw_wave_active = 0;
        TMR0_Disable();
    }
#endif

#ifdef WINYUNQ_USB_DEBUG
    paw_init_transfer(address & 0x7f, value);
#endif
    return value;
}

/** @brief 写寄存器，地址最高位 1 表示写。 */
static __HIGH_CODE void paw_write(unsigned char address, unsigned char value)
{
    paw_begin();
    paw_send(address | 0x80);
    paw_send(value);
    paw_end();
#ifdef WINYUNQ_USB_DEBUG
    paw_init_transfer(address | 0x80, value);
#endif
}

/** @brief 仅当两个产品 ID 均匹配确切型号时接受传感器。 */
static unsigned char paw_identified(void)
{
    unsigned char first = paw_read(0x00);
    unsigned char second = paw_read(0x01);
    paw_product_id = (unsigned short)(((unsigned short)second << 8) | first);
    return first == 0x31 && second == 0x61;
}

/** @brief 设置并回读 16 位位移、MFIO 空功能和三级自动休眠。 */
#ifndef PAW3805EK_CPI_X
#define PAW3805EK_CPI_X 0x70
#endif
#ifndef PAW3805EK_CPI_Y
#define PAW3805EK_CPI_Y 0x7B
#endif
#ifndef PAW3805EK_LED_CURRENT
#define PAW3805EK_LED_CURRENT 0x04
#endif

static unsigned char paw_configure(void)
{
    static const unsigned char addresses[8] = {0x0d, 0x0e, 0x51, 0x19, 0x26, 0x09, 0x05, 0x06};
    static const unsigned char expected[8] = {
        (unsigned char)(PAW3805EK_CPI_X & 0x7f),
        (unsigned char)(PAW3805EK_CPI_Y & 0x7f),
        (unsigned char)(PAW3805EK_LED_CURRENT & 0x1f),
        0x14, 0x34, 0x00, 0xb8, 0x30
    };
    unsigned char i, valid = 1;
    paw_write(0x09, 0x5a);
    paw_write(0x0d, expected[0]);
    paw_write(0x0e, expected[1]);
    paw_write(0x51, expected[2]);
    paw_write(0x19, 0x14);
    paw_write(0x26, 0x34);
    paw_write(0x09, 0x00);
    paw_write(0x05, 0xb8);
    paw_write(0x06, 0x30); /* 保留复位值的 bit4，启用 Slp3_EnH，清除掉电位。 */
    for (i = 0; i < 8; ++i)
    {
        unsigned char value = paw_read(addresses[i]);
        if (value == expected[i]) continue;
        valid = 0;
#ifdef WINYUNQ_USB_DEBUG
        if (paw_init_report[24] == 0xff)
        {
            paw_init_report[24] = addresses[i];
            paw_init_report[25] = expected[i];
            paw_init_report[26] = value;
        }
#endif
    }
    return valid;
}

/**
 * @brief 上电等待后软复位，等待完成，再检查双 ID 并配置/回读寄存器。
 * @param task_id TMOS 提供的任务编号。
 * @param events 待处理事件位图。
 * @return 未处理事件位，避免吞掉同时到达的另一个本任务事件。
 */
static uint16 paw_process(uint8 task_id, uint16 events)
{
    (void)task_id;
    if (events & PAW_EVENT_PROBE)
    {
        if (paw_state == PAW3805EK_STARTING && !paw_waiting_reset)
        {
            if (paw_sync_phase == 0)
            {
                paw_sync_phase = 1;
#ifdef WINYUNQ_USB_DEBUG
                paw_init_report[7] = 2;
                paw_init_wait_started = TMOS_GetSystemClock();
#endif
                if (!tmos_start_task(paw_task, PAW_EVENT_PROBE, 81))
                {
                    paw_state = PAW3805EK_ERROR;
#ifdef WINYUNQ_USB_DEBUG
                    paw_init_finish(8);
#endif
                }
                return events ^ PAW_EVENT_PROBE;
            }
#ifdef WINYUNQ_USB_DEBUG
            paw_init_elapsed(14);
            paw_init_report[10] = paw_init_pins();
            paw_init_report[22] = paw_init_sdio_config();
            paw_init_report[27] |= 1;
            paw_init_collecting = 1;
#endif
            paw_write(0x06, 0x80);
#ifdef WINYUNQ_USB_DEBUG
            paw_init_report[11] = paw_init_pins();
            paw_init_report[27] |= 2;
            paw_init_report[7] = 3;
            paw_init_wait_started = TMOS_GetSystemClock();
            paw_init_collecting = 0;
#endif
            paw_waiting_reset = 1;
            if (!tmos_start_task(paw_task, PAW_EVENT_VERIFY, PAW_RESET_TICKS))
            {
                paw_state = PAW3805EK_ERROR;
#ifdef WINYUNQ_USB_DEBUG
                paw_init_finish(8);
#endif
            }
        }
        return events ^ PAW_EVENT_PROBE;
    }
    if (events & PAW_EVENT_VERIFY)
    {
        if (paw_state == PAW3805EK_STARTING && paw_waiting_reset)
        {
#ifdef WINYUNQ_USB_DEBUG
            if (paw_probe_count == 0)
            {
                paw_init_elapsed(18);
                paw_init_report[12] = paw_init_pins();
                paw_init_report[27] |= 4;
            }
            paw_init_report[7] = 4;
            paw_init_collecting = 1;
#endif
            ++paw_probe_count;
            if (paw_identified())
            {
#ifdef WINYUNQ_USB_DEBUG
                paw_init_report[7] = 5;
#endif
                paw_state = paw_configure() ? PAW3805EK_READY : PAW3805EK_ERROR;
#ifdef WINYUNQ_USB_DEBUG
                paw_init_finish(paw_state == PAW3805EK_READY ? 6 : 9);
#endif
            }
            else if (paw_probe_count < PAW_PROBE_LIMIT)
            {
                if (!tmos_start_task(paw_task, PAW_EVENT_VERIFY, PAW_RETRY_TICKS))
                {
                    paw_state = PAW3805EK_ERROR;
#ifdef WINYUNQ_USB_DEBUG
                    paw_init_finish(8);
#endif
                }
            }
            else
            {
                paw_state = PAW3805EK_NOT_FOUND;
#ifdef WINYUNQ_USB_DEBUG
                paw_init_finish(7);
#endif
            }
#ifdef WINYUNQ_USB_DEBUG
            paw_init_collecting = 0;
#endif
        }
        return events ^ PAW_EVENT_VERIFY;
    }
    return 0;
}
#endif

void PAW3805EK_Init(void)
{
#if PAW3805EK_CONFIGURED
#ifdef WINYUNQ_USB_DEBUG
    unsigned char generation = paw_init_report[6] + 1, i;
    for (i = 0; i < 64; ++i) paw_init_report[i] = 0;
    paw_init_report[6] = generation;
    paw_init_report[7] = 1;
    paw_init_report[24] = 0xff;
    paw_init_collecting = 0;
#endif
    if (paw_task == INVALID_TASK_ID)
        paw_task = TMOS_ProcessEventRegister(paw_process);
    if (paw_task == INVALID_TASK_ID)
    {
        paw_state = PAW3805EK_ERROR;
#ifdef WINYUNQ_USB_DEBUG
        paw_init_finish(8);
#endif
        return;
    }
    /* Init 不在本任务回调内部调用，因此可安全取消旧定时器和已排队事件。 */
    tmos_stop_task(paw_task, PAW_EVENT_PROBE);
    tmos_stop_task(paw_task, PAW_EVENT_VERIFY);
    tmos_clear_event(paw_task, PAW_EVENT_PROBE | PAW_EVENT_VERIFY);
#if defined(PAW3805EK_PWR_PORT) && defined(PAW3805EK_PWR_PIN)
    /* GPIO 20mA 推挽直驱传感器供电 (CH591D: PB4)，等待 10uF 储能电容充电稳定 */
    paw_pin_write(PAW3805EK_PWR_PORT, PAW3805EK_PWR_PIN, 1);
    paw_diag_set_mode(PAW3805EK_PWR_PORT, PAW3805EK_PWR_PIN, GPIO_ModeOut_PP_20mA);
    DelayMs(5);
#endif
#ifdef PAW3805EK_MFIO_PIN
    /* MFIO 是可选控制输入；保持低电平，不触发高有效的复位/掉电。 */
    paw_pin_write(PAW3805EK_MFIO_PORT, PAW3805EK_MFIO_PIN, 0);
    paw_pin_mode(PAW3805EK_MFIO_PORT, PAW3805EK_MFIO_PIN, 1);
#endif
#if defined(PAW3805EK_USE_HW_SPI0) && PAW3805EK_USE_HW_SPI0
    paw_pin_write(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, 1);
    paw_pin_mode(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, 1);
    GPIOA_SetBits(GPIO_Pin_13);
    GPIOA_ModeCfg(GPIO_Pin_13 | GPIO_Pin_14, GPIO_ModeOut_PP_5mA);
    GPIOA_ModeCfg(GPIO_Pin_15, GPIO_ModeIN_Floating);
    SPI0_MasterDefInit();
    SPI0_DataMode(Mode3_HighBitINFront);
    /* 60MHz / 32 = 1.875MHz <= PAW3805EK 2MHz 上限 */
    SPI0_CLKCfg(32);
#else
    paw_pin_write(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, 1);
    paw_pin_write(PAW3805EK_SCLK_PORT, PAW3805EK_SCLK_PIN, 1);
    paw_pin_mode(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, 1);
    paw_pin_mode(PAW3805EK_SCLK_PORT, PAW3805EK_SCLK_PIN, 1);
    paw_pin_mode(PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN, 0);
#endif
    paw_probe_count = 0;
    paw_waiting_reset = 0;
    paw_sync_phase = 0;
    paw_state = PAW3805EK_STARTING;
    if (tmos_set_event(paw_task, PAW_EVENT_PROBE) != 0)
    {
        paw_state = PAW3805EK_ERROR;
#ifdef WINYUNQ_USB_DEBUG
        paw_init_finish(8);
#endif
    }
#else
    paw_state = PAW3805EK_UNCONFIGURED;
#endif
}

PAW3805EK_State PAW3805EK_GetState(void)
{
    return paw_state;
}

unsigned short PAW3805EK_GetProductID(void)
{
    return paw_product_id;
}

#ifdef WINYUNQ_USB_DEBUG
void PAW3805EK_DebugReadRegister(unsigned char address, unsigned char values[4])
{
    values[0] = address;
    values[1] = 0xff; values[2] = values[3] = 0;
#if PAW3805EK_CONFIGURED
    values[2] = paw_init_pins();
    paw_trace_enabled = 1;
    values[1] = paw_read(address);
    paw_trace_enabled = 0;
    values[3] = paw_init_pins();
#endif
}

void PAW3805EK_GetInitReport(unsigned char report[64])
{
    unsigned char i;
    for (i = 0; i < 64; ++i) report[i] = 0;
#if PAW3805EK_CONFIGURED
    for (i = 6; i < 64; ++i) report[i] = paw_init_report[i];
#endif
    report[0] = 12;
    report[1] = 'I'; report[2] = 'N'; report[3] = 'I'; report[4] = 'T'; report[5] = 8;
}

unsigned short PAW3805EK_GetInitProgress(void)
{
#if PAW3805EK_CONFIGURED
    return (unsigned short)(paw_probe_count | ((unsigned short)paw_waiting_reset << 8));
#else
    return 0;
#endif
}

void PAW3805EK_ReadDebugRegisters(unsigned char values[6])
{
    unsigned char i;
#if PAW3805EK_CONFIGURED
    static const unsigned char addresses[6] = {0x00, 0x01, 0x05, 0x06, 0x09, 0x26};
    for(i = 0; i < 6; ++i)
    {
        paw_trace_enabled = i == 0; /* 保存导致识别失败的 ID1 帧。 */
        values[i] = paw_read(addresses[i]);
    }
    paw_trace_enabled = 0;
#else
    for(i = 0; i < 6; ++i) values[i] = 0xff;
#endif
}

void PAW3805EK_GetSPITrace(unsigned char values[18])
{
    unsigned char i;
    for (i = 0; i < 18; ++i)
#if PAW3805EK_CONFIGURED
        values[i] = paw_trace[i];
#else
        values[i] = 0xff;
#endif
}

void PAW3805EK_GetWavePage(unsigned char page, unsigned char report[64])
{
    unsigned char i, j;
    for (i = 0; i < 64; ++i) report[i] = 0;
    report[0] = page + 4;
    report[1] = 'W'; report[2] = 'A'; report[3] = 'V'; report[4] = 'E'; report[5] = 8;
    report[6] = page;
#if PAW3805EK_CONFIGURED
    report[7] = paw_wave_count;
    report[9] = paw_trace[16]; report[10] = paw_trace[17]; report[11] = paw_wave_overflow;
    for (j = 0; j < 4; ++j) report[12+j] = (unsigned char)(paw_wave_hz >> (j*8));
    for (i = 0; i < 9 && page*9+i < paw_wave_count; ++i)
    {
        unsigned char index = page*9+i;
        report[16+i*5] = paw_wave[index].pins;
        for (j = 0; j < 4; ++j) report[17+i*5+j] = (unsigned char)(paw_wave[index].ticks >> (j*8));
        ++report[8];
    }
    /* Page 7 has at most sample 63 (bytes 16..20); its remaining bytes hold timing results. */
    if (page == 7)
    {
        report[24] = 'T'; report[25] = 'I'; report[26] = 'M'; report[27] = 'E';
        for (i = 0; i < 6; ++i)
            for (j = 0; j < 4; ++j) report[28+i*4+j] = (unsigned char)(paw_timing[i] >> (j*8));
        report[52] = paw_timing_ids[0]; report[53] = paw_timing_ids[1];
    }
#endif
}

__HIGH_CODE void PAW3805EK_DebugTiming(void)
{
#if PAW3805EK_CONFIGURED
    uint32_t start;
    unsigned int i;
    paw_trace_enabled = paw_wave_active = 0;
    paw_timing[0] = GetSysClock(); paw_timing[1] = 1000;
    TMR0_TimerInit(0x03ffffff);
    start = TMR0_GetCurrentTimer(); DelayUs(1000);
    paw_timing[2] = TMR0_GetCurrentTimer() - start;
    TMR0_Disable();
    TMR0_TimerInit(0x03ffffff);
    start = TMR0_GetCurrentTimer();
    for (i = 0; i < 1000; ++i) DelayUs(1);
    paw_timing[3] = TMR0_GetCurrentTimer() - start;
    TMR0_Disable();
    TMR0_TimerInit(0x03ffffff);
    start = TMR0_GetCurrentTimer(); paw_timing_ids[0] = paw_read(0);
    paw_timing[4] = TMR0_GetCurrentTimer() - start;
    start = TMR0_GetCurrentTimer(); paw_timing_ids[1] = paw_read(1);
    paw_timing[5] = TMR0_GetCurrentTimer() - start;
    TMR0_Disable();
#endif
}

void PAW3805EK_DebugGPIO(unsigned char values[19])
{
#if PAW3805EK_CONFIGURED
    static const unsigned char ports[5] = {PAW3805EK_MFIO_PORT, PAW3805EK_MOT_PORT,
        PAW3805EK_NCS_PORT, PAW3805EK_SCLK_PORT, PAW3805EK_SDIO_PORT};
    static const unsigned char pins[5] = {PAW3805EK_MFIO_PIN, PAW3805EK_MOT_PIN,
        PAW3805EK_NCS_PIN, PAW3805EK_SCLK_PIN, PAW3805EK_SDIO_PIN};
    static const GPIOModeTypeDef modes[3] = {GPIO_ModeIN_Floating, GPIO_ModeIN_PU, GPIO_ModeIN_PD};
    unsigned char pin, mode, sample;
    for (pin = 0; pin < 5; ++pin)
    {
        unsigned long mask = 1UL << pins[pin];
        unsigned long direction = ports[pin] ? R32_PB_DIR : R32_PA_DIR;
        unsigned long pullup = ports[pin] ? R32_PB_PU : R32_PA_PU;
        unsigned long drive = ports[pin] ? R32_PB_PD_DRV : R32_PA_PD_DRV;
        for (mode = 0; mode < 3; ++mode)
        {
            if (ports[pin]) GPIOB_ModeCfg(mask, modes[mode]);
            else GPIOA_ModeCfg(mask, modes[mode]);
            DelayUs(20);
            values[pin * 3 + mode] = 0;
            for (sample = 0; sample < 16; ++sample)
            {
                values[pin * 3 + mode] += (ports[pin] ? GPIOB_ReadPortPin(mask) : GPIOA_ReadPortPin(mask)) != 0;
                DelayUs(2);
            }
        }
        /* 只恢复被测位，USB 和其他 GPIO 的寄存器位保持原值。 */
        if (ports[pin])
        {
            R32_PB_PU = (R32_PB_PU & ~mask) | (pullup & mask);
            R32_PB_PD_DRV = (R32_PB_PD_DRV & ~mask) | (drive & mask);
            R32_PB_DIR = (R32_PB_DIR & ~mask) | (direction & mask);
        }
        else
        {
            R32_PA_PU = (R32_PA_PU & ~mask) | (pullup & mask);
            R32_PA_PD_DRV = (R32_PA_PD_DRV & ~mask) | (drive & mask);
            R32_PA_DIR = (R32_PA_DIR & ~mask) | (direction & mask);
        }
    }
    /* 在真正的读数据窗口施加相反弱偏置，区分传感器驱动与浮空残留电荷。 */
    paw_receive_mode = GPIO_ModeIN_PU;
    values[15] = paw_read(0); values[16] = paw_read(1);
    paw_receive_mode = GPIO_ModeIN_PD;
    values[17] = paw_read(0); values[18] = paw_read(1);
    paw_receive_mode = GPIO_ModeIN_Floating;
    paw_pin_mode(PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN, 0);
#else
    unsigned char i;
    for (i = 0; i < 19; ++i) values[i] = 0xff;
#endif
}
#endif


/* BLE 硬件探针：不依赖 USB，返回 20 字节诊断帧。 */
static unsigned char paw_diag_read_pin(unsigned char port, unsigned char pin)
{
    unsigned long mask = 1UL << pin;
    return (port ? GPIOB_ReadPortPin(mask) : GPIOA_ReadPortPin(mask)) != 0;
}

static void paw_diag_set_mode(unsigned char port, unsigned char pin, GPIOModeTypeDef mode)
{
    unsigned long mask = 1UL << pin;
    if (port) GPIOB_ModeCfg(mask, mode);
    else GPIOA_ModeCfg(mask, mode);
}

void PAW3805EK_BleDiag(unsigned char out[20])
{
    unsigned char i;
    for (i = 0; i < 20; ++i) out[i] = 0;
    out[0] = 0xD1;
    out[1] = (unsigned char)paw_state;
#if PAW3805EK_CONFIGURED
    out[2] = paw_probe_count;

#if defined(PAW3805EK_PWR_PORT) && defined(PAW3805EK_PWR_PIN)
    paw_pin_write(PAW3805EK_PWR_PORT, PAW3805EK_PWR_PIN, 1);
    paw_diag_set_mode(PAW3805EK_PWR_PORT, PAW3805EK_PWR_PIN, GPIO_ModeOut_PP_20mA);
    DelayMs(10);
#endif
    /* 1) 三种接收偏置下的双 ID 读数：区分浮空残余电荷回声 vs 传感器真实驱动 */
    paw_ble_recv_mode = GPIO_ModeIN_Floating;
#ifdef WINYUNQ_USB_DEBUG
    paw_receive_mode = GPIO_ModeIN_Floating;
#endif
    out[3] = paw_read(0x00);
    out[4] = paw_read(0x01);
    paw_ble_recv_mode = GPIO_ModeIN_PU;
#ifdef WINYUNQ_USB_DEBUG
    paw_receive_mode = GPIO_ModeIN_PU;
#endif
    out[5] = paw_read(0x00);
    out[6] = paw_read(0x01);
    paw_ble_recv_mode = GPIO_ModeIN_PD;
#ifdef WINYUNQ_USB_DEBUG
    paw_receive_mode = GPIO_ModeIN_PD;
#endif
    out[7] = paw_read(0x00);
    out[8] = paw_read(0x01);
    paw_ble_recv_mode = GPIO_ModeIN_Floating;
#ifdef WINYUNQ_USB_DEBUG
    paw_receive_mode = GPIO_ModeIN_Floating;
#endif

    /* 2) 引脚对地短路 / 对电源短路 / 两两连锡桥接扫描 (bit0=NCS, bit1=SCLK, bit2=SDIO, bit3=MFIO) */
    {
        unsigned char ports[4] = {
            PAW3805EK_NCS_PORT, PAW3805EK_SCLK_PORT, PAW3805EK_SDIO_PORT,
#ifdef PAW3805EK_MFIO_PIN
            PAW3805EK_MFIO_PORT
#else
            0xFF
#endif
        };
        unsigned char pins[4] = {
            PAW3805EK_NCS_PIN, PAW3805EK_SCLK_PIN, PAW3805EK_SDIO_PIN,
#ifdef PAW3805EK_MFIO_PIN
            PAW3805EK_MFIO_PIN
#else
            0xFF
#endif
        };
        unsigned char count = (ports[3] == 0xFF) ? 3 : 4;
        unsigned char short_gnd = 0, short_vdd = 0, bridge = 0, pair_bit = 0;
        unsigned char a, b;

        for (a = 0; a < count; ++a) paw_diag_set_mode(ports[a], pins[a], GPIO_ModeIN_PU);
        DelayUs(30);
        for (a = 0; a < count; ++a)
            if (!paw_diag_read_pin(ports[a], pins[a])) short_gnd |= (unsigned char)(1U << a);

        for (a = 0; a < count; ++a) paw_diag_set_mode(ports[a], pins[a], GPIO_ModeIN_PD);
        DelayUs(30);
        for (a = 0; a < count; ++a)
            if (paw_diag_read_pin(ports[a], pins[a])) short_vdd |= (unsigned char)(1U << a);

        for (a = 0; a < count; ++a) paw_diag_set_mode(ports[a], pins[a], GPIO_ModeIN_PU);
        for (a = 0; a < count; ++a)
        {
            for (b = a + 1; b < count; ++b)
            {
                if (!(short_gnd & (1U << b)))
                {
                    paw_pin_write(ports[a], pins[a], 0);
                    paw_diag_set_mode(ports[a], pins[a], GPIO_ModeOut_PP_5mA);
                    DelayUs(25);
                    if (!paw_diag_read_pin(ports[b], pins[b]))
                        bridge |= (unsigned char)(1U << pair_bit);
                    paw_diag_set_mode(ports[a], pins[a], GPIO_ModeIN_PU);
                    DelayUs(25);
                }
                ++pair_bit;
            }
        }
        out[9] = short_gnd;
        out[10] = short_vdd;
        out[11] = bridge;

        /* 3) 可选断电 ESD 保护二极管逐脚虚焊探针（需在 PAW3805EKConfig.h 定义 PAW3805EK_PWR_PORT/PIN） */
#if defined(PAW3805EK_PWR_PORT) && defined(PAW3805EK_PWR_PIN)
        {
            unsigned char esd = 0x80;
            paw_pin_write(PAW3805EK_PWR_PORT, PAW3805EK_PWR_PIN, 0);
            paw_diag_set_mode(PAW3805EK_PWR_PORT, PAW3805EK_PWR_PIN, GPIO_ModeOut_PP_20mA);
            for (a = 0; a < count; ++a) paw_diag_set_mode(ports[a], pins[a], GPIO_ModeIN_PD);
            DelayMs(5);
            for (a = 0; a < count; ++a)
            {
                paw_diag_set_mode(ports[a], pins[a], GPIO_ModeIN_PU);
                DelayUs(50);
                /* 断电时连着芯片的引脚会被内部 ESD 二极管钳位为低电平；悬空/虚焊则被上拉为高电平 */
                if (!paw_diag_read_pin(ports[a], pins[a])) esd |= (unsigned char)(1U << a);
                paw_diag_set_mode(ports[a], pins[a], GPIO_ModeIN_PD);
            }
            paw_pin_write(PAW3805EK_PWR_PORT, PAW3805EK_PWR_PIN, 1);
            DelayMs(10);
            out[12] = esd;
        }
#endif

        /* 恢复总线安全空闲态 */
        paw_pin_write(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, 1);
        paw_diag_set_mode(PAW3805EK_NCS_PORT, PAW3805EK_NCS_PIN, GPIO_ModeOut_PP_5mA);
        paw_pin_write(PAW3805EK_SCLK_PORT, PAW3805EK_SCLK_PIN, 1);
        paw_diag_set_mode(PAW3805EK_SCLK_PORT, PAW3805EK_SCLK_PIN, GPIO_ModeOut_PP_5mA);
        paw_diag_set_mode(PAW3805EK_SDIO_PORT, PAW3805EK_SDIO_PIN, GPIO_ModeIN_Floating);
#ifdef PAW3805EK_MFIO_PIN
        paw_pin_write(PAW3805EK_MFIO_PORT, PAW3805EK_MFIO_PIN, 0);
        paw_diag_set_mode(PAW3805EK_MFIO_PORT, PAW3805EK_MFIO_PIN, GPIO_ModeOut_PP_5mA);
#endif
    }

    out[13] = R8_GLOB_CFG_INFO;
    out[14] = (unsigned char)(R16_PIN_ANALOG_IE & 0xFF);
    out[15] = (unsigned char)((R16_PIN_ANALOG_IE >> 8) & 0xFF);
    out[16] = (unsigned char)((PAW3805EK_NCS_PORT << 7) | (PAW3805EK_NCS_PIN & 0x1F));
    out[17] = (unsigned char)((PAW3805EK_SCLK_PORT << 7) | (PAW3805EK_SCLK_PIN & 0x1F));
    out[18] = (unsigned char)((PAW3805EK_SDIO_PORT << 7) | (PAW3805EK_SDIO_PIN & 0x1F));
#ifdef PAW3805EK_MFIO_PIN
    out[19] = (unsigned char)((PAW3805EK_MFIO_PORT << 7) | (PAW3805EK_MFIO_PIN & 0x1F));
#else
    out[19] = 0xFF;
#endif
#endif
}


void PAW3805EK_Tune(unsigned char op, unsigned char arg1, unsigned char arg2, unsigned char out[20])
{
    unsigned char i;
    for (i = 0; i < 20; ++i) out[i] = 0;
    out[0] = 0x88;
    out[1] = (unsigned char)paw_state;
#if PAW3805EK_CONFIGURED
    if (op == 1)
    {
        paw_write(0x09, 0x5a);
        paw_write(0x51, (unsigned char)(arg1 & 0x1f));
        paw_write(0x09, 0x00);
    }
    else if (op == 2)
    {
        paw_write(0x09, 0x5a);
        paw_write(0x0d, (unsigned char)(arg1 & 0x7f));
        paw_write(0x0e, (unsigned char)(arg2 & 0x7f));
        paw_write(0x09, 0x00);
    }
    out[2] = paw_read(0x13); /* IQ (Image Quality, 0..255) */
    out[3] = paw_read(0x15); /* Shutter (0..255) */
    out[4] = paw_read(0x61); /* Frame_Avg (0..255) */
    out[5] = paw_read(0x0d); /* CPI_X */
    out[6] = paw_read(0x0e); /* CPI_Y */
    out[7] = paw_read(0x51); /* LED_Current */
    out[8] = paw_read(0x02); /* Motion_Status */
    out[9] = paw_read(0x00); /* ID1 */
    out[10] = paw_read(0x01); /* ID2 */
#endif
}

unsigned char PAW3805EK_ReadMotion(signed short *dx, signed short *dy)
{
    if (dx) *dx = 0;
    if (dy) *dy = 0;
    if (!dx || !dy || dx == dy) return 0;
#if PAW3805EK_CONFIGURED
    if (paw_state == PAW3805EK_READY && (paw_read(0x02) & 0x80))
    {
        unsigned char xl = paw_read(0x03);
        unsigned char yl = paw_read(0x04);
        unsigned char xh = paw_read(0x11);
        unsigned char yh = paw_read(0x12);
        unsigned long x = ((unsigned long)xh << 8) | xl;
        unsigned long y = ((unsigned long)yh << 8) | yl;
        /* 显式扩展符号，避免无符号到有符号窄化的实现相关结果。 */
        *dx = (signed short)(x & 0x8000 ? (signed long)x - 65536L : (signed long)x);
        *dy = (signed short)(y & 0x8000 ? (signed long)y - 65536L : (signed long)y);
        return 1;
    }
#endif
    return 0;
}

unsigned char PAW3805EK_PowerDown(void)
{
#if PAW3805EK_CONFIGURED
    if (paw_state == PAW3805EK_READY)
    {
        paw_write(0x06, paw_read(0x06) | 0x08);
        paw_state = PAW3805EK_POWERED_DOWN;
        return 1;
    }
#endif
    return 0;
}

/**
 * Cuts PAW3805EK power cleanly with zero back-powering through ESD diodes.
 *
 * Stops active TMOS sensor timers, clears SPI0, pulls PA8/11/13/14/15 low via
 * internal pull-downs, and drives PB4 low to drop sensor current to 0uA.
 *
 * @pre PAW3805EK_Init() has registered paw_task on a CH591D board.
 * @post Sensor rail is 0V and paw_state equals PAW3805EK_POWERED_DOWN.
 */
void PAW3805EK_HardPowerOff(void)
{
#if defined(BOARD_CH591D)
    tmos_stop_task(paw_task, PAW_EVENT_PROBE);
    tmos_stop_task(paw_task, PAW_EVENT_VERIFY);
    tmos_clear_event(paw_task, PAW_EVENT_PROBE | PAW_EVENT_VERIFY);

    /* Sequence: ground all signal lines before dropping VDD to prevent ESD diode back-power. */
    R8_SPI0_CTRL_MOD = RB_SPI_ALL_CLEAR;
    GPIOA_ModeCfg(GPIO_Pin_8 | GPIO_Pin_11 | GPIO_Pin_13 | GPIO_Pin_14 | GPIO_Pin_15, GPIO_ModeIN_PD);

    paw_pin_write(PAW3805EK_PWR_PORT, PAW3805EK_PWR_PIN, 0);
    paw_diag_set_mode(PAW3805EK_PWR_PORT, PAW3805EK_PWR_PIN, GPIO_ModeOut_PP_5mA);
    paw_state = PAW3805EK_POWERED_DOWN;
#endif
}
