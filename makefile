# =============================================================================
# WinyunqMouse 多芯片 Makefile (支持 CH591D 极简 Release / CH59x / CH58x / CH57x)
# 用法:
#   make ch591d-release                             -> CH591D + PAW3805EK 极简发布版 (默认)
#   make SensorModel=PAW3212DB ch591d-release       -> CH591D + PAW3212DB/PAW3220DB 极简发布版
#   make BoardVersion=CH58x                         -> CH58x 开发版 (保留原双区 OTA 配置)
#   make clean                                      -> 清理构建目录
# =============================================================================

TARGET = Winyunq
ToolPath = 'D:\WCH\RISC-V Embedded GCC\bin\'
BUILD_DIR = bin

# 默认目标芯片：CH591D (可命令行覆盖 BoardVersion=CH58x / CH59x / CH57x)
BoardVersion ?= CH591D

# 芯片系列映射 (CH591D 共用 CH59x SDK 与 BLE 协议栈；注意 QFN20 与 CH592D 引脚不同)
ifeq ($(BoardVersion),CH591D)
SDK_FAMILY = CH59x
ENABLE_OTA ?= 0
else
SDK_FAMILY = $(BoardVersion)
ENABLE_OTA ?= 1
endif

# 基础低功耗与射频配置 (不定义 DEBUG 即关闭 UART 日志)
ConfigureFlag = -DCLK_OSC32K=2 -DHAL_SLEEP=1 -DBLE_TX_POWER=LL_TX_POWEER_0_DBM

# CH591D 专属硬件外设与精简宏：硬件 SPI0 + 电池 ADC (PA12/AIN2) + DCDC + 无 LED
ifeq ($(BoardVersion),CH591D)
ConfigureFlag += -DBOARD_CH591D=1 -DDCDC_ENABLE=1 -DWINYUNQ_NO_LED=1 \
                 -DPAW3805EK_USE_HW_SPI0=1 -DENABLE_BATTERY_SERVICE=1
endif

ifeq ($(UsbDebug),1)
ConfigureFlag += -DWINYUNQ_USB_DEBUG=1 -UHAL_SLEEP -DHAL_SLEEP=0
endif

# 注意：main.c 使用 #ifdef UsingOTA，仅当 ENABLE_OTA=1 时才定义该宏
ifeq ($(ENABLE_OTA),1)
OTA_FLAG = -DUsingOTA=1
else
OTA_FLAG =
endif

# 模块化光学传感器选择: PAW3805EK (默认) | PAW3212DB | PAW3220DB
SensorModel ?= PAW3805EK
ifeq ($(SensorModel),PAW3212DB)
ConfigureFlag += -DSENSOR_PAW3212DB=1
EXCLUDED_SENSOR_SRC = src/PAW3805EK.c
else ifeq ($(SensorModel),PAW3220DB)
ConfigureFlag += -DSENSOR_PAW3212DB=1 -DSENSOR_PAW3220DB=1
EXCLUDED_SENSOR_SRC = src/PAW3805EK.c
else
ConfigureFlag += -DSENSOR_PAW3805EK=1
EXCLUDED_SENSOR_SRC = src/PAW3212DB.c
endif

# 源文件 (编译期剔除未选中的传感器驱动，保持 Flash 极简)
C_SOURCES += $(filter-out $(EXCLUDED_SENSOR_SRC),$(wildcard src/*.c))
C_SOURCES += $(wildcard src/Profile/*.c)
C_SOURCES += $(wildcard libs/$(SDK_FAMILY)/HAL/*.c)
C_SOURCES += $(wildcard libs/$(SDK_FAMILY)/StdPeriphDriver/*.c)

# 头文件路径
C_INCLUDES = \
-Isrc/include \
-Isrc/Profile/include \
-Ilibs/$(SDK_FAMILY)/HAL/include \
-Ilibs/$(SDK_FAMILY)/LIB \
-Ilibs/$(SDK_FAMILY)/RVMSIS \
-Ilibs/$(SDK_FAMILY)/StdPeriphDriver/inc

# 全局强制包含头文件 (CH591D 优先加载板级硬件映射，覆盖旧开发板引脚)
ifeq ($(BoardVersion),CH591D)
CONFIGURES = -include src/include/BoardConfig_CH591D.h -include src/include/Configure.h
else
CONFIGURES = -include src/include/Configure.h
endif

# 按芯片系列选择启动文件、链接脚本与协议栈库
ifeq ($(SDK_FAMILY),CH57x)
ASM_SOURCES = libs/$(SDK_FAMILY)/Startup/startup_CH573.S
LDSCRIPT    = libs/$(SDK_FAMILY)/Ld/Link.ld
LIBS        = -lISP573 -l:LIBCH57xBLE.a
LIBDIR      = -Llibs/$(SDK_FAMILY)/LIB -Llibs/$(SDK_FAMILY)/StdPeriphDriver
endif

ifeq ($(SDK_FAMILY),CH58x)
ASM_SOURCES = libs/$(SDK_FAMILY)/Startup/startup_CH583.S
LDSCRIPT    = libs/$(SDK_FAMILY)/Ld/Link.ld
LIBS        = -lISP583 -l:LIBCH58xBLE.a
LIBDIR      = -Llibs/$(SDK_FAMILY)/LIB -Llibs/$(SDK_FAMILY)/StdPeriphDriver
endif

ifeq ($(SDK_FAMILY),CH59x)
ASM_SOURCES = \
libs/$(SDK_FAMILY)/Startup/startup_CH592.S \
libs/$(SDK_FAMILY)/LIB/ble_task_scheduler.S
LDSCRIPT    = libs/$(SDK_FAMILY)/Ld/Link.ld
LIBS        = -lISP592 -l:LIBCH59xBLE.a
LIBDIR      = -Llibs/$(SDK_FAMILY)/LIB -Llibs/$(SDK_FAMILY)/StdPeriphDriver
endif

# 仅在 ENABLE_OTA=1 时引入双区 OTA 源码与 OTA 链接脚本
ifeq ($(ENABLE_OTA),1)
C_SOURCES  += $(wildcard libs/OTA/*.c)
C_INCLUDES += -Ilibs/OTA/include
LDSCRIPT    = libs/OTA/OTALink/$(SDK_FAMILY)OTA.ld
endif

# 工具链
PREFIX ?= $(ToolPath)riscv-none-embed-
CC  = $(PREFIX)gcc
CP  = $(PREFIX)objcopy
SZ  = $(PREFIX)size

COMMON_ARCH = -march=rv32imac -mabi=ilp32 -mcmodel=medany -msmall-data-limit=8 \
              -mno-save-restore -fmessage-length=0 -fsigned-char \
              -ffunction-sections -fdata-sections -fno-common

# 默认构建标志 (开发期保留 -g 方便调试)
OPT_FLAGS ?= -Os -g
CFLAGS  = $(COMMON_ARCH) $(OPT_FLAGS) $(ConfigureFlag) $(OTA_FLAG) -Wall $(C_INCLUDES)
ASFLAGS = $(COMMON_ARCH) $(OPT_FLAGS) -x assembler
CFLAGS  += -MMD -MP -MF"$(@:%.o=%.d)" -MT"$(@)" -c -o "$@" "$<"
ASFLAGS += -MMD -MP -MF"$(@:%.o=%.d)" -MT"$(@)" -c -o "$@" "$<"

LDFLAGS = $(COMMON_ARCH) $(OPT_FLAGS) -T $(LDSCRIPT) -nostartfiles \
          -Xlinker --gc-sections $(LIBDIR) -Xlinker --print-memory-usage \
          -Wl,-Map=$(BUILD_DIR)/$(TARGET).map --specs=nano.specs --specs=nosys.specs \
          -o $(BUILD_DIR)/$(TARGET).elf

# 极简 Release 链接参数：-Os + LTO + 无调试符号 + 移除未使用段
LDFLAGS_MINIMAL = $(COMMON_ARCH) -Os -flto -DNDEBUG -T $(LDSCRIPT) -nostartfiles \
                  -Xlinker --gc-sections -Wl,--strip-all $(LIBDIR) \
                  -Xlinker --print-memory-usage -Wl,-Map=$(BUILD_DIR)/$(TARGET)_CH591D.map \
                  --specs=nano.specs --specs=nosys.specs

all: $(TARGET).elf

OBJECTS = $(addprefix $(BUILD_DIR)/,$(notdir $(C_SOURCES:.c=.o)))
vpath %.c $(sort $(dir $(C_SOURCES)))

OBJECTS += $(addprefix $(BUILD_DIR)/,$(notdir $(ASM_SOURCES:.S=.o)))
vpath %.S $(sort $(dir $(ASM_SOURCES)))

$(BUILD_DIR):
	mkdir -p $@

$(BUILD_DIR)/%.o: %.c makefile | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(CONFIGURES)

$(BUILD_DIR)/%.o: %.S makefile | $(BUILD_DIR)
	$(CC) $(ASFLAGS)

$(TARGET).elf: $(OBJECTS) makefile
	$(CC) $(LDFLAGS) $(OBJECTS) $(LIBS)
	$(SZ) $(BUILD_DIR)/$(TARGET).elf
	$(CP) -O ihex $(BUILD_DIR)/$(TARGET).elf $(TARGET).hex

# CH591D 极简发布目标：单区 192KB 直刷 (按住左键 PB7 插 USB 即可 WCHISPTool 烧录)
.PHONY: ch591d-release release debug clean
ch591d-release:
	$(MAKE) clean
	mkdir -p $(BUILD_DIR)
	$(CC) $(C_SOURCES) $(CONFIGURES) $(ASM_SOURCES) $(C_INCLUDES) $(LIBS) \
		$(LDFLAGS_MINIMAL) $(ConfigureFlag) \
		-o $(BUILD_DIR)/$(TARGET)_CH591D.elf
	$(SZ) $(BUILD_DIR)/$(TARGET)_CH591D.elf
	$(CP) -O ihex $(BUILD_DIR)/$(TARGET)_CH591D.elf $(TARGET)_CH591D_Release.hex
	$(CP) -O binary $(BUILD_DIR)/$(TARGET)_CH591D.elf $(TARGET)_CH591D_Release.bin

release:
	$(MAKE) clean
	mkdir -p $(BUILD_DIR)
	$(CC) $(C_SOURCES) $(CONFIGURES) $(ASM_SOURCES) $(C_INCLUDES) $(LIBS) \
		$(LDFLAGS_MINIMAL) $(ConfigureFlag) $(OTA_FLAG) -o $(BUILD_DIR)/$(TARGET).elf
	$(SZ) $(BUILD_DIR)/$(TARGET).elf
	$(CP) -O ihex $(BUILD_DIR)/$(TARGET).elf $(TARGET).hex

debug:
	$(MAKE) clean
	mkdir -p $(BUILD_DIR)
	$(CC) $(C_SOURCES) $(CONFIGURES) $(ASM_SOURCES) $(C_INCLUDES) $(LIBS) \
		$(COMMON_ARCH) -O1 -g -T $(LDSCRIPT) -nostartfiles -Xlinker --gc-sections \
		$(LIBDIR) --specs=nano.specs --specs=nosys.specs $(ConfigureFlag) $(OTA_FLAG) \
		-o $(BUILD_DIR)/$(TARGET).elf
	$(CP) -O ihex $(BUILD_DIR)/$(TARGET).elf $(TARGET).hex

clean:
	rm -rf $(BUILD_DIR)

-include $(OBJECTS:.o=.d)
