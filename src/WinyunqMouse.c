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
#define OpticalMotMask (1UL << PAW3805EK_MOT_PIN)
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
static MouseState CurrentMouseState = MouseStateSyncDrop;

/**
 * @brief 鼠标状态转移矩阵：行表示当前状态，列表示本周期发生的离散事件。
 * @details 将所有可能发生的运行态切换收敛为 O(1) 查表，消除多标志位组合产生非法状态的可能。
 */
static const MouseState MouseTransitionTable[MouseStateCount][MouseEventCount] = {
  /*                    Quiet           TxDone          TxMore            TxBusy                  LinkReset          */
  /* SyncDrop     */ {  MouseStateIdle, MouseStateIdle, MouseStateActive, MouseStateBackpressure, MouseStateSyncDrop },
  /* Idle         */ {  MouseStateIdle, MouseStateIdle, MouseStateActive, MouseStateBackpressure, MouseStateSyncDrop },
  /* Active       */ {  MouseStateIdle, MouseStateIdle, MouseStateActive, MouseStateBackpressure, MouseStateSyncDrop },
  /* Backpressure */ {  MouseStateIdle, MouseStateIdle, MouseStateActive, MouseStateBackpressure, MouseStateSyncDrop },
};

#ifdef BOARD_CH591D
static uint32_t OpticalLastActivityTick;

/**
 * @brief 切断 CH591D 光学传感器电源并进入 Shutdown 深睡，直至左键 PB7 下降沿复位唤醒。
 * @pre 当前处于电池供电模式（USBMouseReady() == 0）且空闲时长已达 CH591D_DEEP_SLEEP_TICKS。
 * @post 传感器供电轨 PB4 归零且 SPI 线钳位下拉（0 uA），PB7 下降沿唤醒已使能，MCU 停机等待唤醒。
 */
static void EnterDeepSleepCH591D(void)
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
  return !GPIOA_ReadPortPin(OpticalMotMask);
#else
  return !GPIOB_ReadPortPin(OpticalMotMask);
#endif
#else
  return 0;
#endif
}

/**
 * @brief 按 8 位有符号 HID 描述符上限（-127..127）切分单帧位移。
 * @param Pending 当前轴尚未被传输层确认的总位移。
 * @return 本帧装入 HID 报告的位移分量，余量留待下一 tick 排空。
 */
static signed short OpticalSliceFrame(signed long Pending)
{
  if (Pending > 127) return 127;
  if (Pending < -127) return -127;
  return (signed short)Pending;
}

/**
 * @brief 读取光学位移、应用安装方向映射并填充 MouseData 的 X/Y/Z 字节。
 * @details 在 MouseStateSyncDrop 态下执行一次读清以丢弃休眠/断连期间的旧硬件位移；
 * help 模式下直接归零位移通道，保证退出 help 时不爆发积压跳标。
 * @post MouseData.details.x/y/z 与 OpticalReportX/Y 已同步为本帧待发值。
 */
static void MoveByOptical(void)
{
  signed short SampleX = 0, SampleY = 0;
  signed long AxisX, AxisY, SwapTemp;
  unsigned char DropThisRead = (CurrentMouseState == MouseStateSyncDrop);
  unsigned char MotionValid = 0;

  if (DropThisRead || OpticalMotionAsserted())
  {
    MotionValid = OpticalSensor_ReadMotion(&SampleX, &SampleY);
  }

  if (DropThisRead || MouseConfigure.details.help)
  {
    OpticalPendingX = 0;
    OpticalPendingY = 0;
  }
  else if (MotionValid)
  {
    AxisX = SampleX;
    AxisY = SampleY;
#if PAW3805EK_SWAP_XY
    SwapTemp = AxisX; AxisX = AxisY; AxisY = SwapTemp;
#endif
#if PAW3805EK_INVERT_X
    AxisX = -AxisX;
#endif
#if PAW3805EK_INVERT_Y
    AxisY = -AxisY;
#endif
    if (MouseConfigure.details.trackball)
    {
      SwapTemp = AxisX; AxisX = AxisY; AxisY = -SwapTemp;
    }
    OpticalPendingX += AxisX;
    OpticalPendingY += AxisY;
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
 * 光学模式下将状态机初始化为 MouseStateSyncDrop，避免上电瞬态位移触发误移动。
 */
void MouseInit(void)
{
  MouseData.data = 0;
#if UsingPAW3805EK
  OpticalPendingX = OpticalPendingY = 0;
  OpticalReportX = OpticalReportY = 0;
  CurrentMouseState = MouseStateSyncDrop;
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
  GPIOA_ModeCfg(OpticalMotMask, GPIO_ModeIN_PU);
  GPIOA_ITModeCfg(OpticalMotMask, GPIO_ITMode_FallEdge);
  PFIC_EnableIRQ(GPIO_A_IRQn);
#else
  GPIOB_ModeCfg(OpticalMotMask, GPIO_ModeIN_PU);
  GPIOB_ITModeCfg(OpticalMotMask, GPIO_ITMode_FallEdge);
#endif
#endif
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
  if (GPIOA_ReadITFlagBit(OpticalMotMask))
  {
    GPIOA_ClearITFlagBit(OpticalMotMask);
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
  unsigned char HasUpdate = 0;
#if PAW3805EK_CONFIGURED && PAW3805EK_MOT_PORT == 1
  if (GPIOB_ReadITFlagBit(OpticalMotMask))
  {
    GPIOB_ClearITFlagBit(OpticalMotMask);
    HasUpdate = 1;
  }
#endif
  if (GPIOB_ReadITFlagBit(LeftTouch))
  {
    GPIOB_ClearITFlagBit(LeftTouch);
    GPIOB_ITModeCfg(LeftTouch, GPIOB_ReadPortPin(LeftTouch) ? GPIO_ITMode_FallEdge : GPIO_ITMode_RiseEdge);
    HasUpdate = 1;
  }
  if (HasUpdate) HidEmu_MotionInterrupt();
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
  int DeltaX = RightTime - LeftTime;
  int DeltaY = DownTime - UPTime;
  LeftTime = RightTime = 0;
  UPTime = DownTime = 0;

  SpeedTime = NowMoveLeftRightTime - LastMoveLeftRightTime;
  if (SpeedTime < WinyunqMouseMoveSpeedListTime) DeltaX *= MouseConfigure.details.speed;
  SpeedTime = NowMoveUPDownTime - LastMoveUPDownTime;
  if (SpeedTime < WinyunqMouseMoveSpeedListTime) DeltaY *= MouseConfigure.details.speed;

  if (!MouseConfigure.details.help)
  {
    if (MouseConfigure.details.trackball)
    {
      MouseData.details.x = DeltaY;
      MouseData.details.y = -DeltaX;
    }
    else
    {
      MouseData.details.x = DeltaX;
      MouseData.details.y = -DeltaY;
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
  for (int Index = 0; Index < MoveDelayBufferSize; Index++) MoveDataBufferUPDOwn[Index] += Forward;
}

/**
 * @brief 将水平方向霍尔脉冲写入时域滑动窗口。
 * @param Forward 本次水平脉冲差值。
 */
__attribute__((always_inline)) inline void MoveBySpeedLeftAndRight(uint8 Forward)
{
  for (int Index = 0; Index < MoveDelayBufferSize; Index++) MoveDataBufferLeftRight[Index] += Forward;
}

/**
 * @brief 霍尔时域平滑算法：通过 8 槽滑动平均抑制单脉冲抖动并放大连续高速转动。
 */
void MoveBySpeedDelay(void)
{
  int DeltaX = RightTime - LeftTime;
  int DeltaY = DownTime - UPTime;
  LeftTime = RightTime = 0;
  UPTime = DownTime = 0;
  MoveBySpeedUPAndDown(DeltaX);
  MoveBySpeedLeftAndRight(DeltaY);
  DeltaX = DeltaY = 0;
  for (int Index = 0; Index < MoveDelayBufferSize; Index++) DeltaY += MoveDataBufferUPDOwn[Index];
  MoveDataBufferUPDOwn[MoveDataPoint] = 0;
  DeltaY /= MoveDelayBufferSize;
  for (int Index = 0; Index < MoveDelayBufferSize; Index++) DeltaX += MoveDataBufferLeftRight[Index];
  MoveDataBufferLeftRight[MoveDataPoint] = 0;
  DeltaX /= MoveDelayBufferSize;
  MouseData.details.x = DeltaX;
  MouseData.details.y = DeltaY;
  MoveDataPoint++;
  if (MoveDataPoint == MoveDelayBufferSize) MoveDataPoint = 0;
}

#ifndef UsingUPDowmHallEdge
/**
 * @brief 霍尔直接计数算法：将脉冲差值直接乘以 speed 倍率写入报告。
 */
void MoveByLocation(void)
{
  int DeltaX = RightTime - LeftTime;
  int DeltaY = DownTime - UPTime;
  LeftTime = RightTime = 0;
  UPTime = DownTime = 0;
  if (!MouseConfigure.details.help)
  {
    if (MouseConfigure.details.trackball)
    {
      MouseData.details.x = DeltaY;
      MouseData.details.y = -DeltaX;
    }
    else
    {
      MouseData.details.x = -DeltaX;
      MouseData.details.y = -DeltaY;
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
 * @brief 清空链路切换前的待发位移，并通过状态转移矩阵切入 MouseStateSyncDrop。
 */
void MouseResetMotion(void)
{
#if UsingPAW3805EK
  OpticalPendingX = OpticalPendingY = 0;
  OpticalReportX = OpticalReportY = 0;
  CurrentMouseState = MouseTransitionTable[CurrentMouseState][MouseEventLinkReset];
#endif
  LastClick = 0xff;
}

/**
 * @brief 按当前状态直接返回下一次 TMOS 上报调度周期。
 * @return Active=1 tick；Backpressure=report+7；Idle/SyncDrop=160 ticks。
 */
unsigned short MouseReportInterval(void)
{
#if UsingPAW3805EK
  switch (CurrentMouseState)
  {
    case MouseStateActive:
      return 1;
    case MouseStateBackpressure:
      return MouseConfigure.details.report + 7;
    case MouseStateSyncDrop:
    case MouseStateIdle:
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
MouseState MouseGetState(void)
{
#if UsingPAW3805EK
  return CurrentMouseState;
#else
  return MouseStateIdle;
#endif
}

/**
 * @brief 鼠标主上报周期：采样按键与位移，发送 HID 帧并按状态转移矩阵推进下一状态。
 * @details 传输成功时扣除已发位移并根据余量/MOT 进入 Active 或 Idle；
 * 传输队列暂满时进入 Backpressure 保留余量重试；BLE 返回 bleNotReady 时触发 LinkReset。
 */
void MouseEvent(void)
{
  GetTouchSituation();
#if UsingPAW3805EK
  MoveByOptical();
  if ((MouseData.buffer[0] == LastClick) && (MouseData.buffer[1] == 0) && (MouseData.buffer[2] == 0))
  {
    CurrentMouseState = MouseTransitionTable[CurrentMouseState][MouseEventQuiet];
#if defined(BOARD_CH591D) && defined(UsingBLE)
    if (OpticalLastActivityTick == 0) OpticalLastActivityTick = TMOS_GetSystemClock();
    if (!USBMouseReady() && (uint32_t)(TMOS_GetSystemClock() - OpticalLastActivityTick) >= CH591D_DEEP_SLEEP_TICKS)
    {
      EnterDeepSleepCH591D();
    }
#endif
  }
  else
  {
    unsigned char TxStatus = 1;
    MouseTransitionEvent TransitionEvent = MouseEventTxBusy;
#ifdef BOARD_CH591D
    OpticalLastActivityTick = TMOS_GetSystemClock();
#endif
#ifdef UsingUSB
    if (USBMouseReady())
    {
      TxStatus = USBHIDReport(MouseData.buffer, 4);
    }
    else
#endif
    {
#ifdef UsingBLE
      TxStatus = BLEHIDReport(0, 1, 4, MouseData.buffer);
#endif
    }

    if (TxStatus == 0)
    {
      OpticalCommitAccepted();
      TransitionEvent = (OpticalPendingX != 0 || OpticalPendingY != 0 || OpticalMotionAsserted())
                            ? MouseEventTxMore
                            : MouseEventTxDone;
    }
#ifdef UsingBLE
    else if (TxStatus == bleNotReady)
    {
      OpticalPendingX = OpticalPendingY = 0;
      OpticalReportX = OpticalReportY = 0;
      LastClick = 0xff;
      TransitionEvent = MouseEventLinkReset;
    }
#endif
    CurrentMouseState = MouseTransitionTable[CurrentMouseState][TransitionEvent];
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
