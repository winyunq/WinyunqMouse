/**
 * @file WinyunqMouse.c
 * @brief 按键采集、光学位移分帧与基于显式状态转移矩阵的 HID 上报调度。
 * @details 光学路径下所有上报节奏与链路恢复均由 MouseTransitionTable[state][event] 唯一驱动，
 * 不维护多组分散布尔标志，也不对内部调用做防御性回滚校验。
 * @see @ref WinyunqArchitecture
 */
#define __WINYUNQMOUSE_C

#include "WinyunqMouse.h"
#include "WinyunqConfigure.h"
#if UsingPAW3805EK
#include "OpticalSensor.h"
#include "PAW3805EKConfig.h"
#include "hidmouse.h"
#if PAW3805EK_CONFIGURED
#define OPTICAL_MOT_MASK (1UL << PAW3805EK_MOT_PIN)
#endif
#else
#include "WinyunqMouseHallDriver.h"
#endif
#include "WinyunqLED.h"
#include "WinyunqBatteryService.h"
#ifdef UsingUSB
#include "USBMouse.h"
#endif

/** @brief 兼容 CH579 缺失 Edge_ShortDelay 定义的唤醒延时常量。 */
#define Edge_ShortDelay 1

extern uint8 BLEHIDReport(uint8 id, uint8 type, uint8 len, uint8 *pData);

uint8 Sleep;
/** @brief 上一次已被传输层接受的按键字节；重连哨兵 0xFF 迫使首次通信必同步按键状态。 */
uint8 LastClick;
uint32 UsingSleepTime = 0;

#if UsingPAW3805EK
/** @brief 尚未被传输层确认的累计位移，避免 12/16 位传感器原始位移被 8 位 HID 帧截断丢失。 */
static signed long OpticalPendingX, OpticalPendingY;
/** @brief 本次已装入 MouseData 的单帧 8 位位移，传输确认后再从待发余量中扣除。 */
static signed short OpticalReportX, OpticalReportY;
/** @brief 当前鼠标运行状态，由 MouseTransitionTable 严格推进。 */
static MouseState_t MouseState = MOUSE_STATE_SYNC_DROP;

/**
 * @brief 鼠标状态转移矩阵：行表示当前状态，列表示本周期发生的离散事件。
 * @details 将所有可能发生的运行态切换收敛为 O(1) 查表，消除多标志位组合产生非法状态的可能。
 */
static const MouseState_t MouseTransitionTable[MOUSE_STATE_COUNT][MOUSE_EV_COUNT] = {
  /*                    QUIET              TX_DONE           TX_MORE            TX_BUSY                   LINK_RESET            */
  /* SYNC_DROP    */ {  MOUSE_STATE_IDLE,  MOUSE_STATE_IDLE, MOUSE_STATE_ACTIVE, MOUSE_STATE_BACKPRESSURE, MOUSE_STATE_SYNC_DROP },
  /* IDLE         */ {  MOUSE_STATE_IDLE,  MOUSE_STATE_IDLE, MOUSE_STATE_ACTIVE, MOUSE_STATE_BACKPRESSURE, MOUSE_STATE_SYNC_DROP },
  /* ACTIVE       */ {  MOUSE_STATE_IDLE,  MOUSE_STATE_IDLE, MOUSE_STATE_ACTIVE, MOUSE_STATE_BACKPRESSURE, MOUSE_STATE_SYNC_DROP },
  /* BACKPRESSURE */ {  MOUSE_STATE_IDLE,  MOUSE_STATE_IDLE, MOUSE_STATE_ACTIVE, MOUSE_STATE_BACKPRESSURE, MOUSE_STATE_SYNC_DROP },
};

#ifdef BOARD_CH591D
static uint32_t OpticalLastActivityTick;

/**
 * @brief 切断 CH591D 光学传感器电源并进入 Shutdown 深睡，直至左键 PB7 下降沿复位唤醒。
 * @pre 当前处于电池供电模式（USBMouseReady() == 0）且空闲时长已达 CH591D_DEEP_SLEEP_TICKS。
 * @post 传感器供电轨 PB4 归零且 SPI 线钳位下拉（0 uA），PB7 下降沿唤醒已使能，MCU 停机等待唤醒。
 */
static void CH591D_EnterDeepSleep(void)
{
  OpticalSensor_HardPowerOff();
  while (!GPIOB_ReadPortPin(LeftTouch))
  {
    DelayMs(10);
  }
  GPIOB_ModeCfg(LeftTouch, GPIO_ModeIN_PU);
  GPIOB_ITModeCfg(LeftTouch, GPIO_ITMode_FallEdge);
  GPIOB_ClearITFlagBit(LeftTouch);
  PFIC_EnableIRQ(GPIO_B_IRQn);
  PWR_PeriphWakeUpCfg(ENABLE, RB_SLP_GPIO_WAKE, Long_Delay);
  LowPower_Shutdown(0);
}
#endif

/**
 * @brief 读取光学传感器 MOTION 引脚是否处于有效低电平。
 * @return 非零表示传感器内部仍有未读位移，零表示空闲。
 */
static unsigned char OpticalMotionAsserted(void)
{
#if PAW3805EK_CONFIGURED
#if PAW3805EK_MOT_PORT == 0
  return !GPIOA_ReadPortPin(OPTICAL_MOT_MASK);
#else
  return !GPIOB_ReadPortPin(OPTICAL_MOT_MASK);
#endif
#else
  return 0;
#endif
}

/**
 * @brief 按 8 位有符号 HID 描述符上限（-127..127）切分单帧位移。
 * @param pending 当前轴尚未被传输层确认的总位移。
 * @return 本帧装入 HID 报告的位移分量，余量留待下一 tick 排空。
 */
static signed short OpticalSliceFrame(signed long pending)
{
  if (pending > 127) return 127;
  if (pending < -127) return -127;
  return (signed short)pending;
}

/**
 * @brief 读取光学位移、应用安装方向映射并填充 MouseData 的 X/Y/Z 字节。
 * @details 在 MOUSE_STATE_SYNC_DROP 态下执行一次读清以丢弃休眠/断连期间的旧硬件位移；
 * help 模式下直接归零位移通道，保证退出 help 时不爆发积压跳标。
 * @post MouseData.details.x/y/z 与 OpticalReportX/Y 已同步为本帧待发值。
 */
static void MoveByOptical(void)
{
  signed short sampleX = 0, sampleY = 0;
  signed long x, y, temporary;
  unsigned char dropThisRead = (MouseState == MOUSE_STATE_SYNC_DROP);
  unsigned char valid = 0;

  if (dropThisRead || OpticalMotionAsserted())
  {
    valid = OpticalSensor_ReadMotion(&sampleX, &sampleY);
  }

  if (dropThisRead || MouseConfigure.details.help)
  {
    OpticalPendingX = 0;
    OpticalPendingY = 0;
  }
  else if (valid)
  {
    x = sampleX;
    y = sampleY;
#if PAW3805EK_SWAP_XY
    temporary = x; x = y; y = temporary;
#endif
#if PAW3805EK_INVERT_X
    x = -x;
#endif
#if PAW3805EK_INVERT_Y
    y = -y;
#endif
    if (MouseConfigure.details.trackball)
    {
      temporary = x; x = y; y = -temporary;
    }
    OpticalPendingX += x;
    OpticalPendingY += y;
  }

  OpticalReportX = OpticalSliceFrame(OpticalPendingX);
  OpticalReportY = OpticalSliceFrame(OpticalPendingY);
  MouseData.details.x = (uint8)(signed char)OpticalReportX;
  MouseData.details.y = (uint8)(signed char)OpticalReportY;
  MouseData.details.z = 0;
}

/**
 * @brief 传输层确认本帧后扣除已发送位移并更新按键快照。
 * @post OpticalPendingX/Y 减去本次发送分量，LastClick 更新为本帧按键字节。
 */
static void OpticalCommitAccepted(void)
{
  OpticalPendingX -= OpticalReportX;
  OpticalPendingY -= OpticalReportY;
  LastClick = MouseData.buffer[0];
}
#else
uint32_t LastMoveUPDownTime, NowMoveUPDownTime, LastMoveLeftRightTime, NowMoveLeftRightTime;
#ifdef UsingUPDowmHallEdge
extern uint32_t MoveUPDownInterruptFrom;
extern uint32_t UPDownTime;
extern uint8_t NowUPDownGroupInterruptForward;
extern uint32_t MoveLeftRightInterruptFrom;
extern uint32_t LeftRightTime;
extern uint8_t NowLeftRightGroupInterruptForward;
#endif
int32 UPTime, DownTime, LeftTime, RightTime;
#endif

/**
 * @brief 加载 EEPROM 运行配置并初始化按键、传感器与 LED 外设。
 * @details EEPROM 末字节不为 17 时写入出厂默认配置，确保首次烧录即可使用；
 * 光学模式下将状态机初始化为 MOUSE_STATE_SYNC_DROP，避免上电瞬态位移触发误移动。
 */
void MouseInit(void)
{
  MouseData.data = 0;
#if UsingPAW3805EK
  OpticalPendingX = OpticalPendingY = 0;
  OpticalReportX = OpticalReportY = 0;
  MouseState = MOUSE_STATE_SYNC_DROP;
  LastClick = 0xff;
#else
  UPTime = DownTime = LeftTime = RightTime = 0;
#endif
  EEPROM_READ(0, MouseConfigure.data, MouseConfigureSize);
  if (MouseConfigure.data[MouseConfigureSize - 1] != 17)
  {
    MouseConfigure.details.right = 0;
    MouseConfigure.details.trackball = 0;
    MouseConfigure.details.help = 0;
    MouseConfigure.details.LEDOn = 0;
    MouseConfigure.details.speed = 3;
    MouseConfigure.details.report = 17;
    MouseConfigure.details.sleep = 3;
    MouseConfigure.data[MouseConfigureSize - 1] = 17;
    EEPROM_WRITE(0, MouseConfigure.data, MouseConfigureSize);
  }
  GPIOB_ModeCfg(LeftTouch, GPIO_ModeIN_PU);
#if UsingPAW3805EK
  OpticalSensor_Init();
#if PAW3805EK_CONFIGURED
#if PAW3805EK_MOT_PORT == 0
  GPIOA_ModeCfg(OPTICAL_MOT_MASK, GPIO_ModeIN_PU);
  GPIOA_ITModeCfg(OPTICAL_MOT_MASK, GPIO_ITMode_FallEdge);
  PFIC_EnableIRQ(GPIO_A_IRQn);
#else
  GPIOB_ModeCfg(OPTICAL_MOT_MASK, GPIO_ModeIN_PU);
  GPIOB_ITModeCfg(OPTICAL_MOT_MASK, GPIO_ITMode_FallEdge);
#endif
#endif
  /* 按下与松开双边沿翻转触发，保证低频空闲态下点击零延迟唤醒 TMOS。 */
  GPIOB_ITModeCfg(LeftTouch, GPIOB_ReadPortPin(LeftTouch) ? GPIO_ITMode_FallEdge : GPIO_ITMode_RiseEdge);
  PFIC_EnableIRQ(GPIO_B_IRQn);
#if defined(HAL_SLEEP) && (HAL_SLEEP == TRUE)
  PWR_PeriphWakeUpCfg(ENABLE, RB_SLP_GPIO_WAKE, Long_Delay);
#endif
#else
  GPIOA_ModeCfg(MoveUPDown, GPIO_ModeIN_Floating);
  R16_PA_INT_MODE |= MoveUPDown;
  R32_PA_CLR |= MoveUPDown;
  R32_PA_OUT |= MoveUPDown;
  R16_PA_INT_IF = MoveUPDown;
  R16_PA_INT_EN |= MoveUPDown;
  PFIC_EnableIRQ(GPIO_A_IRQn);

  GPIOB_ModeCfg(MoveLeftRight, GPIO_ModeIN_Floating);
  R16_PB_INT_MODE |= MoveLeftRight;
  R32_PB_CLR |= MoveLeftRight;
  R32_PB_OUT |= MoveLeftRight;
  R16_PB_INT_IF = MoveLeftRight;
  R16_PB_INT_EN |= MoveLeftRight;
  PFIC_EnableIRQ(GPIO_B_IRQn);

  GPIOA_ModeCfg(trackballpower, GPIO_ModeOut_PP_20mA);
  if (MouseConfigure.details.help)
    GPIOA_ResetBits(trackballpower);
  else
    GPIOA_SetBits(trackballpower);
#endif
  InitLED();
}

#if UsingPAW3805EK
#if PAW3805EK_CONFIGURED && PAW3805EK_MOT_PORT == 0
/**
 * @brief GPIOA 中断服务程序：响应 PA 组光学传感器 MOT 下降沿并立即唤醒 TMOS 上报。
 */
__attribute__((interrupt("WCH-Interrupt-fast")))
__attribute__((section(".highcode"))) void GPIOA_IRQHandler(void)
{
  if (GPIOA_ReadITFlagBit(OPTICAL_MOT_MASK))
  {
    GPIOA_ClearITFlagBit(OPTICAL_MOT_MASK);
    HidEmu_MotionInterrupt();
  }
}
#endif

/**
 * @brief GPIOB 中断服务程序：响应左键边沿翻转（及 PB 组 MOT）并立即唤醒 TMOS 上报。
 */
__attribute__((interrupt("WCH-Interrupt-fast")))
__attribute__((section(".highcode"))) void GPIOB_IRQHandler(void)
{
  unsigned char update = 0;
#if PAW3805EK_CONFIGURED && PAW3805EK_MOT_PORT == 1
  if (GPIOB_ReadITFlagBit(OPTICAL_MOT_MASK))
  {
    GPIOB_ClearITFlagBit(OPTICAL_MOT_MASK);
    update = 1;
  }
#endif
  if (GPIOB_ReadITFlagBit(LeftTouch))
  {
    GPIOB_ClearITFlagBit(LeftTouch);
    GPIOB_ITModeCfg(LeftTouch, GPIOB_ReadPortPin(LeftTouch) ? GPIO_ITMode_FallEdge : GPIO_ITMode_RiseEdge);
    update = 1;
  }
  if (update) HidEmu_MotionInterrupt();
}
#endif

#if !UsingPAW3805EK && !defined(UsingUPDowmHallEdge)
/**
 * @brief 霍尔路径 GPIOA 中断：累计上下方向脉冲并记录时间戳。
 */
__attribute__((interrupt("WCH-Interrupt-fast")))
__attribute__((section(".highcode"))) void GPIOA_IRQHandler(void)
{
  if (GPIOA_ReadITFlagBit(MoveUP))
    UPTime++;
  else
    DownTime++;
  LastMoveUPDownTime = NowMoveUPDownTime;
  NowMoveUPDownTime = TMOS_GetSystemClock();
  GPIOA_ClearITFlagBit(-1);
}

/**
 * @brief 霍尔路径 GPIOB 中断：累计左右方向脉冲并记录时间戳。
 */
__attribute__((interrupt("WCH-Interrupt-fast")))
__attribute__((section(".highcode"))) void GPIOB_IRQHandler(void)
{
  if (GPIOB_ReadITFlagBit(MoveLeft))
    LeftTime++;
  else
    RightTime++;
  LastMoveLeftRightTime = NowMoveLeftRightTime;
  NowMoveLeftRightTime = TMOS_GetSystemClock();
  GPIOB_ClearITFlagBit(-1);
}
#endif

#if !UsingPAW3805EK
/**
 * @brief 霍尔路径关机休眠：上报电量、关闭霍尔供电并等待按键释放后进入 Shutdown。
 */
void GoSleep(void)
{
#if defined(UsingSleep) && (UsingSleep == 1)
  battNotifyLevel();
  if (MouseConfigure.details.sleep)
  {
    CloseLED();
    PFIC_DisableIRQ(GPIO_A_IRQn);
    GPIOA_ResetBits(trackballpower);
    PWR_PeriphWakeUpCfg(ENABLE, RB_SLP_GPIO_WAKE, Edge_ShortDelay);
    while (1)
    {
      if (GPIOB_ReadPortPin(GPIO_Pin_22))
      {
        DelayMs(50);
        if (GPIOB_ReadPortPin(GPIO_Pin_22)) break;
      }
    }
    PFIC_EnableIRQ(GPIO_B_IRQn);
    GPIOB_ITModeCfg(GPIO_Pin_22, GPIO_ITMode_FallEdge);
    LowPower_Shutdown(0);
  }
#endif
}
#endif

/**
 * @brief 采样低电平有效的 LeftTouch 引脚，并按 right 配置位映射为左键或右键。
 * @post 若按键按下，MouseData.details.situation.left 或 right 置 1。
 */
void GetTouchSituation(void)
{
  if (!GPIOB_ReadPortPin(LeftTouch))
  {
    if (MouseConfigure.details.right)
      MouseData.details.situation.right = 1;
    else
      MouseData.details.situation.left = 1;
  }
}

#if !UsingPAW3805EK
/**
 * @brief 霍尔速度放大算法：脉冲间隔小于阈值时按 speed 倍率放大位移。
 */
void MoveBySpeed(void)
{
  int32 SpeedTime;
  int x = RightTime - LeftTime;
  int y = DownTime - UPTime;
  LeftTime = RightTime = 0;
  UPTime = DownTime = 0;

  SpeedTime = NowMoveLeftRightTime - LastMoveLeftRightTime;
  if (SpeedTime < WinyunqMouseMoveSpeedListTime) x *= MouseConfigure.details.speed;
  SpeedTime = NowMoveUPDownTime - LastMoveUPDownTime;
  if (SpeedTime < WinyunqMouseMoveSpeedListTime) y *= MouseConfigure.details.speed;

  if (!MouseConfigure.details.help)
  {
    if (MouseConfigure.details.trackball)
    {
      MouseData.details.x = y;
      MouseData.details.y = -x;
    }
    else
    {
      MouseData.details.x = x;
      MouseData.details.y = -y;
    }
    if (MouseData.details.x < 0) MouseData.details.situation.fleft = 1;
    if (MouseData.details.y < 0) MouseData.details.situation.fdown = 1;
  }
  MouseData.details.z = 0;
}

#define MoveDelayBufferSize 8
uint8 MoveDataBufferUPDOwn[MoveDelayBufferSize] = {0};
uint8 MoveDataBufferLeftRight[MoveDelayBufferSize] = {0};
uint8 MoveDataPoint = 0;

/**
 * @brief 将垂直方向霍尔脉冲写入时域滑动窗口。
 * @param Forward 本次垂直脉冲差值。
 */
__attribute__((always_inline)) inline void MoveBySpeedUPAndDown(uint8 Forward)
{
  for (int i = 0; i < MoveDelayBufferSize; i++) MoveDataBufferUPDOwn[i] += Forward;
}

/**
 * @brief 将水平方向霍尔脉冲写入时域滑动窗口。
 * @param Forward 本次水平脉冲差值。
 */
__attribute__((always_inline)) inline void MoveBySpeedLeftAndRight(uint8 Forward)
{
  for (int i = 0; i < MoveDelayBufferSize; i++) MoveDataBufferLeftRight[i] += Forward;
}

/**
 * @brief 霍尔时域平滑算法：通过 8 槽滑动平均抑制单脉冲抖动并放大连续高速转动。
 */
void MoveBySpeedDelay(void)
{
  int x = RightTime - LeftTime;
  int y = DownTime - UPTime;
  LeftTime = RightTime = 0;
  UPTime = DownTime = 0;
  MoveBySpeedUPAndDown(x);
  MoveBySpeedLeftAndRight(y);
  x = y = 0;
  for (int i = 0; i < MoveDelayBufferSize; i++) y += MoveDataBufferUPDOwn[i];
  MoveDataBufferUPDOwn[MoveDataPoint] = 0;
  y /= MoveDelayBufferSize;
  for (int i = 0; i < MoveDelayBufferSize; i++) x += MoveDataBufferLeftRight[i];
  MoveDataBufferLeftRight[MoveDataPoint] = 0;
  x /= MoveDelayBufferSize;
  MouseData.details.x = x;
  MouseData.details.y = y;
  MoveDataPoint++;
  if (MoveDataPoint == MoveDelayBufferSize) MoveDataPoint = 0;
}

#ifndef UsingUPDowmHallEdge
/**
 * @brief 霍尔直接计数算法：将脉冲差值直接乘以 speed 倍率写入报告。
 */
void MoveByLocation(void)
{
  int x = RightTime - LeftTime;
  int y = DownTime - UPTime;
  LeftTime = RightTime = 0;
  UPTime = DownTime = 0;
  if (!MouseConfigure.details.help)
  {
    if (MouseConfigure.details.trackball)
    {
      MouseData.details.x = y;
      MouseData.details.y = -x;
    }
    else
    {
      MouseData.details.x = -x;
      MouseData.details.y = -y;
    }
    if (MouseData.details.x < 0) MouseData.details.situation.fleft = 1;
    if (MouseData.details.y < 0) MouseData.details.situation.fdown = 1;
    MouseData.details.x *= MouseConfigure.details.speed;
    MouseData.details.y *= MouseConfigure.details.speed;
  }
  MouseData.details.z = 0;
}
#endif
#endif

/**
 * @brief 清空链路切换前的待发位移，并通过状态转移矩阵切入 MOUSE_STATE_SYNC_DROP。
 */
void MouseResetMotion(void)
{
#if UsingPAW3805EK
  OpticalPendingX = OpticalPendingY = 0;
  OpticalReportX = OpticalReportY = 0;
  MouseState = MouseTransitionTable[MouseState][MOUSE_EV_LINK_RESET];
#endif
  LastClick = 0xff;
}

/**
 * @brief 按当前状态直接返回下一次 TMOS 上报调度周期。
 * @return ACTIVE=1 tick；BACKPRESSURE=report+7；IDLE/SYNC_DROP=160 ticks。
 */
unsigned short MouseReportInterval(void)
{
#if UsingPAW3805EK
  switch (MouseState)
  {
    case MOUSE_STATE_ACTIVE:
      return 1;
    case MOUSE_STATE_BACKPRESSURE:
      return MouseConfigure.details.report + 7;
    case MOUSE_STATE_SYNC_DROP:
    case MOUSE_STATE_IDLE:
    default:
      return 160;
  }
#else
  return MouseConfigure.details.report + 7;
#endif
}

/**
 * @brief 返回当前光学鼠标状态机状态。
 */
MouseState_t MouseGetState(void)
{
#if UsingPAW3805EK
  return MouseState;
#else
  return MOUSE_STATE_IDLE;
#endif
}

/**
 * @brief 鼠标主上报周期：采样按键与位移，发送 HID 帧并按状态转移矩阵推进下一状态。
 * @details 传输成功时扣除已发位移并根据余量/MOT 进入 ACTIVE 或 IDLE；
 * 传输队列暂满时进入 BACKPRESSURE 保留余量重试；BLE 返回 bleNotReady 时触发 LINK_RESET。
 */
void MouseEvent(void)
{
  GetTouchSituation();
#if UsingPAW3805EK
  MoveByOptical();
  if ((MouseData.buffer[0] == LastClick) && (MouseData.buffer[1] == 0) && (MouseData.buffer[2] == 0))
  {
    MouseState = MouseTransitionTable[MouseState][MOUSE_EV_QUIET];
#if defined(BOARD_CH591D) && defined(UsingBLE)
    if (OpticalLastActivityTick == 0) OpticalLastActivityTick = TMOS_GetSystemClock();
    if (!USBMouseReady() && (uint32_t)(TMOS_GetSystemClock() - OpticalLastActivityTick) >= CH591D_DEEP_SLEEP_TICKS)
    {
      CH591D_EnterDeepSleep();
    }
#endif
  }
  else
  {
    unsigned char txStatus = 1;
    MouseTransitionEvent_t ev = MOUSE_EV_TX_BUSY;
#ifdef BOARD_CH591D
    OpticalLastActivityTick = TMOS_GetSystemClock();
#endif
#ifdef UsingUSB
    if (USBMouseReady())
    {
      txStatus = USBHIDReport(MouseData.buffer, 4);
    }
    else
#endif
    {
#ifdef UsingBLE
      txStatus = BLEHIDReport(0, 1, 4, MouseData.buffer);
#endif
    }

    if (txStatus == 0)
    {
      OpticalCommitAccepted();
      ev = (OpticalPendingX != 0 || OpticalPendingY != 0 || OpticalMotionAsserted())
               ? MOUSE_EV_TX_MORE
               : MOUSE_EV_TX_DONE;
    }
#ifdef UsingBLE
    else if (txStatus == bleNotReady)
    {
      OpticalPendingX = OpticalPendingY = 0;
      OpticalReportX = OpticalReportY = 0;
      LastClick = 0xff;
      ev = MOUSE_EV_LINK_RESET;
    }
#endif
    MouseState = MouseTransitionTable[MouseState][ev];
    UsingSleepTime = 0;
  }
#else
#if defined(UsingUSB)
  MoveByHallSpeedHalf();
#else
  MoveBySpeedDelay();
#endif
  if ((MouseData.buffer[0] == LastClick) && (MouseData.buffer[1] == 0) && (MouseData.buffer[2] == 0))
  {
    UsingSleepTime++;
    if (UsingSleepTime * MouseConfigure.details.report > WinyunqMouseSleepTime)
    {
#ifdef UsingBLE
      GoSleep();
#endif
    }
  }
  else
  {
#ifdef UsingUSB
    if (USBMouseReady())
      USBHIDReport(MouseData.buffer, 4);
    else
#endif
    {
#ifdef UsingBLE
      BLEHIDReport(0, 1, 4, MouseData.buffer);
#endif
    }
    UsingSleepTime = 0;
  }
  LastClick = MouseData.buffer[0];
#endif
  MouseData.data = 0;
}
