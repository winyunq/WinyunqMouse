/**
 * @file WinyunqMouse.h
 * @brief 鼠标核心状态机、4 字节 HID 上报联合体与主循环入口声明。
 */
#ifndef WINYUNQMOUSE_H
#define WINYUNQMOUSE_H
#include "CONFIG.h"
#include "HAL.h"

/**
 * @brief 光学鼠标运行状态，直接决定下一次 TMOS 上报周期与输入处理行为。
 */
typedef enum
{
  MOUSE_STATE_SYNC_DROP = 0, /**< 刚初始化或链路重建后丢弃首帧传感器积压位移，防止重连跳标。 */
  MOUSE_STATE_IDLE = 1,      /**< 静止维护态，保持 100 ms 低频心跳并在电池模式下计时进入深睡。 */
  MOUSE_STATE_ACTIVE = 2,    /**< 连续流式上报态，保持 1 tick 最小间隔排空位移与按键。 */
  MOUSE_STATE_BACKPRESSURE = 3, /**< 无线或 USB 发送队列满时的背压重试态，保留未发位移等待下周期重发。 */
  MOUSE_STATE_COUNT = 4
} MouseState_t;

/**
 * @brief 单次 MouseEvent() 执行后驱动状态转移矩阵的离散事件。
 */
typedef enum
{
  MOUSE_EV_QUIET = 0,      /**< 按键无变化且位移为零。 */
  MOUSE_EV_TX_DONE = 1,    /**< 本帧已由传输层接收，无剩余位移且 MOT 已释放。 */
  MOUSE_EV_TX_MORE = 2,    /**< 本帧已由传输层接收，但仍有待排空位移或 MOT 保持拉低。 */
  MOUSE_EV_TX_BUSY = 3,    /**< 传输层队列暂满，本帧未发完，需在背压周期后重试。 */
  MOUSE_EV_LINK_RESET = 4, /**< 蓝牙链路断开或未就绪，须清空待发位移并丢弃重连首帧。 */
  MOUSE_EV_COUNT = 5
} MouseTransitionEvent_t;

/**
 * @brief 组装当前按键与位移并通过 USB 或 BLE 发送一帧 4 字节 HID 报告。
 * @pre MouseInit() 已完成硬件与 EEPROM 配置加载；本函数仅在 TMOS 上报任务回调中调用。
 * @post 按状态转移矩阵更新内部状态，并在发送被接收后推进 LastClick 与待发位移余量。
 */
extern void MouseEvent(void);

/**
 * @brief 加载 EEPROM 运行配置并初始化按键、传感器与 LED 外设。
 * @pre 系统时钟、GPIO 与 TMOS 调度器已就绪。
 * @post 状态机置为 MOUSE_STATE_SYNC_DROP，光学传感器初始化任务已排入 TMOS，按键中断已使能。
 */
extern void MouseInit(void);

/**
 * @brief 霍尔路径下的低功耗关机入口。
 * @pre 仅在 UsingPAW3805EK == 0 且电池供电超时时由 MouseEvent() 或 WaitConnect() 调用。
 * @post 上报电量、关闭外设供电并挂起在 LowPower_Shutdown(0) 直至按键下降沿唤醒。
 */
extern void GoSleep(void);

/**
 * @brief 清空链路切换前积压的位移并将状态机切入 MOUSE_STATE_SYNC_DROP。
 * @post 下次读取传感器时只清硬件位移不移动光标；LastClick 置哨兵值以强制同步一次按键状态。
 */
extern void MouseResetMotion(void);

/**
 * @brief 返回当前状态对应的下一次 TMOS 调度周期（tick）。
 * @return ACTIVE 返回 1 tick；BACKPRESSURE 返回配置上报间隔 + 7；IDLE/SYNC_DROP 返回 160 ticks。
 */
extern unsigned short MouseReportInterval(void);

/**
 * @brief 读取当前鼠标状态机所处状态。
 * @return 当前 MouseState_t 枚举值。
 */
extern MouseState_t MouseGetState(void);

#ifndef __WINYUNQMOUSE_C
#define Extern extern
#else
#define Extern
#endif

/**
 * @brief 4 字节 HID 鼠标上报缓冲；与 BLE/USB 报告描述符严格按字节对齐。
 */
Extern union
{
  struct
  {
    volatile struct
    {
      boolean left : 1;  /**< bit0: 1 表示左键按下。 */
      boolean right : 1; /**< bit1: 1 表示右键按下。 */
      boolean mid : 1;   /**< bit2: 1 表示中键按下。 */
      boolean LEDOn : 1; /**< bit3: 保留位，兼容旧协议。 */
      boolean fleft : 1; /**< bit4: 霍尔路径 X 轴负向标志。 */
      boolean fdown : 1; /**< bit5: 霍尔路径 Y 轴负向标志。 */
      boolean x : 1;     /**< bit6: 霍尔路径 X 轴溢出标志。 */
      boolean y : 1;     /**< bit7: 霍尔路径 Y 轴溢出标志。 */
    } situation;         /**< 第 0 字节：按键与状态位。 */
    uint8 x;             /**< 第 1 字节：X 轴 8 位有符号相对位移（-127..127）。 */
    uint8 y;             /**< 第 2 字节：Y 轴 8 位有符号相对位移（-127..127）。 */
    uint8 z;             /**< 第 3 字节：滚轮相对位移。 */
  } details;
  uint8 buffer[4]; /**< 传给 BLEHIDReport / USBHIDReport 的 4 字节原始帧。 */
  int32 data;      /**< 32 位整字清零通道，避免逐字节复位开销。 */
} MouseData;

#undef Extern
#endif
