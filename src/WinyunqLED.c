/**
 * @file WinyunqLED.c
 * @brief 鼠标状态指示 LED 控制与无灯硬件（WINYUNQ_NO_LED）空实现。
 * @details CH591D Rev 2.4 硬件无状态 LED，编译期通过 WINYUNQ_NO_LED 宏将接口折叠为空操作，
 * 避免无灯板卡继续启动 TMOS 闪烁定时器浪费唤醒功耗。
 */
#define __WINYUNQLED_C
#include "WinyunqLED.h"
#include "WinyunqMouse.h"
#include "WinyunqConfigure.h"

#define LEDLock     0x80
#define LightChange 0x40
#define LEDEvent    0b0000000000000010

uint8 LEDLevel = 25;
tmosTaskID ConnectPower;

#ifdef WINYUNQ_NO_LED
/**
 * @brief 无灯硬件下的默认 LED 恢复回调空实现。
 * @param task_id TMOS 任务 ID。
 * @param events TMOS 事件位图。
 * @return 恒返回 0，不留挂起事件。
 */
uint16 DefaultLED(uint8 task_id, uint16 events) { (void)task_id; (void)events; return 0; }

/**
 * @brief 无灯硬件下的等待连接闪烁回调空实现。
 * @param task_id TMOS 任务 ID。
 * @param events TMOS 事件位图。
 * @return 恒返回 0。
 */
uint16 WaitConnect(uint8 task_id, uint16 events) { (void)task_id; (void)events; return 0; }

/** @brief 无灯硬件下忽略蓝牙查找闪烁请求。 */
void FindConnectPower(void) {}

/**
 * @brief 无灯硬件下忽略 LED 定时锁定请求。
 * @param time 锁定时长（TMOS tick）。
 */
void LockLED(uint32 time) { (void)time; }

/** @brief 无灯硬件下跳过 LED GPIO/PWM 初始化。 */
void InitLED(void) {}
#else
/**
 * @brief 解除 LED 锁定并恢复为 MouseConfigure.details.LEDOn 指定的常亮或熄灭状态。
 * @param task_id TMOS 任务 ID。
 * @param events TMOS 事件位图。
 * @return 恒返回 0。
 */
uint16 DefaultLED(uint8 task_id, uint16 events)
{
  (void)task_id;
  (void)events;
  noConnect &= ~LEDLock;
  if (MouseConfigure.details.LEDOn) OpenLED();
  else CloseLED();
  return 0;
}

/**
 * @brief 未连接蓝牙期间周期性翻转 LED 电平；连接恢复后自动回到默认状态。
 * @param task_id TMOS 任务 ID。
 * @param events TMOS 事件位图。
 * @return 恒返回 0。
 */
uint16 WaitConnect(uint8 task_id, uint16 events)
{
  (void)task_id;
  (void)events;
#if UsingPAW3805EK
  if (!MouseConfigure.details.LEDOn)
  {
    if (!(noConnect & LEDLock)) CloseLED();
    return 0;
  }
#endif
  if (noConnect)
  {
    if (!(noConnect & LEDLock))
    {
#ifndef LEDPWMChannel
      GPIOA_InverseBits(LEDIndicator);
#endif
    }
#if !UsingPAW3805EK
    SearchSleepTime++;
    if (SearchSleepTime * 517 > WinyunqMouseSleepTime) GoSleep();
#endif
    tmos_start_task(ConnectPower, LEDEvent, WaitConnectIntervalLED);
  }
  else
  {
    DefaultLED(0, 0);
    SearchSleepTime = 0;
  }
  return 0;
}

/**
 * @brief 启动等待蓝牙连接的周期性 LED 闪烁，直至 noConnect 清零。
 */
void FindConnectPower(void)
{
  noConnect |= LightChange;
  SearchSleepTime = 0;
  tmos_start_task(ConnectPower, LEDEvent, Second(0.25));
}

/**
 * @brief 锁定当前 LED 状态并在指定时间后自动恢复默认显示。
 * @param time 锁定时长（TMOS tick）。
 */
void LockLED(uint32 time)
{
  noConnect |= LEDLock;
  tmos_start_task(TMOS_ProcessEventRegister(DefaultLED), LEDEvent, time);
}

extern uint16 PowerTask(uint8 task_id, uint16 events);

/**
 * @brief 初始化 LED 引脚（或 PWM 通道），上电常亮 3 秒并注册等待连接任务。
 */
void InitLED(void)
{
  GPIOA_ModeCfg(LEDIndicator, GPIO_ModeOut_PP_5mA);
#ifdef LEDPWMChannel
  PWMX_CLKCfg(8);
  PWMX_CycleCfg(PWMX_Cycle_256);
#endif
  OpenLED();
  LockLED(Second(3));
  ConnectPower = TMOS_ProcessEventRegister(WaitConnect);
}
#endif
