/**
 * @file PAW3805EK.h
 * @brief 裸芯片 PAW3805EK-CJV1 的最小三线 SPI/TMOS 驱动接口。
 * @details 初始化、复位等待和有限重试交给 TMOS；每次采样最多读取
 * 一组位移。MOT 下降沿通知 TMOS 立即读取；可选 MFIO 控制输入连接后保持低电平。
 * 不使用 Quick Burst 或未核实的 CPI 写入。
 * 本接口不管理外部供电，也不代表完成了硬件时序或功耗验证。
 */
#ifndef WINYUNQ_PAW3805EK_H
#define WINYUNQ_PAW3805EK_H

#include "PAW3805EKConfig.h"

/** @brief 驱动状态；未配置或未识别时不产生有效位移。 */
typedef enum
{
    PAW3805EK_UNCONFIGURED,  /**< 尚未确认 GPIO 连线，完全不访问 GPIO。 */
    PAW3805EK_STARTING,      /**< 等待 TMOS 探测或复位后复查。 */
    PAW3805EK_READY,         /**< 双 ID、16 位模式和休眠配置回读通过，可以采样。 */
    PAW3805EK_NOT_FOUND,     /**< 产品 ID 不匹配，有限重试已结束。 */
    PAW3805EK_POWERED_DOWN,  /**< 已发送有依据的传感器掉电命令。 */
    PAW3805EK_ERROR         /**< TMOS 分配失败或初始化寄存器回读不匹配。 */
} PAW3805EK_State;

/**
 * @brief 初始化或重新探测传感器，不等待传感器就绪。
 * @details 必须在 BLE/TMOS 初始化后、协作式任务上下文调用。
 * 重复调用重用同一个 TMOS 任务。未配置时不注册任务、不操作 GPIO。
 */
void PAW3805EK_Init(void);

/** @brief 返回当前初始化/识别状态，不进行总线访问。 */
PAW3805EK_State PAW3805EK_GetState(void);

/** @brief 返回最后一次实际探测值（高字节 ID2、低字节 ID1），不进行总线访问。 */
unsigned short PAW3805EK_GetProductID(void);
#ifdef WINYUNQ_USB_DEBUG
/** @brief TMOS 中读取指定寄存器并保留该读帧；返回地址、值、交易前/后 GPIO 电平。 */
void PAW3805EK_DebugReadRegister(unsigned char address, unsigned char values[4]);
/** @brief 复制本次初始化的实际 SPI 读写、等待和 GPIO 检查点；后续诊断不会覆盖。 */
void PAW3805EK_GetInitReport(unsigned char report[64]);
unsigned short PAW3805EK_GetInitProgress(void);
/** @brief 由 TMOS 诊断任务读取 ID、模式、配置、写保护和 MFIO；不可在中断调用。 */
void PAW3805EK_ReadDebugRegisters(unsigned char values[6]);
/** @brief 各引脚浮空/弱上拉/弱下拉的 16 次高电平计数，以及两种偏置下的双 ID；TMOS 调用。 */
void PAW3805EK_DebugGPIO(unsigned char values[19]);
/** @brief 返回诊断读寄存器的 16 个 SPI 位回读及地址/数据；不访问总线。 */
void PAW3805EK_GetSPITrace(unsigned char values[18]);
/** @brief 获取 TMR0 时间戳和 GPIO 回读，9 点/页；只复制缓存，不触碰总线。 */
void PAW3805EK_GetWavePage(unsigned char page, unsigned char report[64]);
/** @brief 用 TMR0 测量 SDK 延时及不记录 GPIO 波形的两次 ID 读取。 */
void PAW3805EK_DebugTiming(void);
#endif

/**
 * @brief 最多获取一组 16 位原始位移，运行时间有界。
 * @param[out] dx X 轴二补码位移；无数据或失败时为 0。
 * @param[out] dy Y 轴二补码位移；无数据或失败时为 0。
 * @return 1 表示读取到一组有效数据，0 表示无数据、未就绪或参数无效。
 * @note 不应用轴旋转/翻转或 HID 截断；这些属于鼠标应用层。
 * 不可从中断调用，也不可与其他总线访问并发使用。
 */
unsigned char PAW3805EK_ReadMotion(signed short *dx, signed short *dy);

/**
 * @brief 已识别且就绪时请求传感器掉电，不控制电源 GPIO。
 * @return 1 表示命令已发出，0 表示当前状态不允许发送。
 * @note SPI 无应答位，返回值不是芯片已进入低功耗状态的测量证明。
 * 恢复采样时调用 PAW3805EK_Init() 重新识别/复位。
 */
unsigned char PAW3805EK_PowerDown(void);
/**
 * Cuts PAW3805EK power cleanly with zero back-powering through ESD diodes.
 *
 * @pre Called from cooperative TMOS task context on a configured CH591D board.
 * @post Active probe/verify timers are stopped, SPI0 is cleared, PA8/11/13/14/15
 *       are driven to input pull-down (0V), PB4 is driven low (0uA), and
 *       paw_state equals PAW3805EK_POWERED_DOWN.
 */
void PAW3805EK_HardPowerOff(void);

/** @brief 通过 BLE OTA 通道返回 20 字节硬件探针报告（ID、偏置对照、短路/桥接、可选断电ESD虚焊检测）。 */
void PAW3805EK_BleDiag(unsigned char out[20]);
/** @brief 实时读取 IQ/Shutter/Frame_Avg 或在线修改 LED 电流与 CPI。 */
void PAW3805EK_Tune(unsigned char op, unsigned char arg1, unsigned char arg2, unsigned char out[20]);

#endif
