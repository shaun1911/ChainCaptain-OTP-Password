# Chain Captain 管脚映射

> 来源：官方文档「管脚映射」章节（`_raw/main-zh.txt` 第 143–410 行）。
> 所有 `Gnn` 均为 ESP32-S3 GPIO 编号；`PYGnn` 为 M5IOE1 扩展口编号。

## 1. 直连 ESP32-S3 的器件

### LCD（JD9853A，SPI，240×240）

| 信号 | GPIO |
|---|---|
| SCK | G15 |
| MOSI | G16 |
| CS | G45 |
| RS (DC) | G46 |
| RST | **M5IOE1 PYG1**（`IOEG1_TFT_RST`） |
| 背光 | **M5IOE1 PYG11**（`IOEG11_TFT_BL_EN`，PWM 调光） |
| 面板供电 | **M5IOE1 PYG12**（`IOEG12_TFT_L3B_EN` → `TFT_3V3_L3B`） |

### 音频（ES8311 `0x18` + AW8737A）

| 信号 | GPIO | 说明 |
|---|---|---|
| I²C SCL / SDA | G2 / G3 | 共享内部 I²C 总线 |
| I²S SCLK | G38 | |
| I²S ASDOUT | G39 | |
| I²S MCLK | G40 | |
| I²S LRCK | G41 | |
| I²S DSDIN | G42 | |
| 功放使能 | G21 | `G21_SPK_L3B_EN` → AW8737A `SHDN` |
| 编解码器/麦克风供电 | **M5IOE1 PYG5**（`IOEG5_CODER_L3B_EN` → `CODER_3V3_L3B`） |

### 按键

| 按键 | GPIO | 功能 |
|---|---|---|
| KEYA | G1 | OK |
| KEYB | G4 | PREV |
| KEYC | G5 | NEXT |

### IMU / RTC（共用内部 I²C）

| 器件 | 地址 | 信号 |
|---|---|---|
| BMI270 | `0x68` | SCL G2 / SDA G3；INT1 → M5PM1 **G4** |
| RX8130CE | `0x32` | SCL G2 / SDA G3；`/IRQ` → M5PM1 **G2**；由 `3V3_L0` 常供电 |

### 红外

| 信号 | GPIO |
|---|---|
| IR_RX（XL-IRM0038D） | G47 |
| IR_TX（MHS153IRCT） | G48 |
| 收发电路供电 | **M5IOE1 PYG2**（`IOEG2_IR_L3B_EN` → `IR_3V3_L3B`） |

### RGB LED

由 M5IOE1 三路 PWM 驱动（**不是** ESP32 的 RMT LED）：

| 颜色 | M5IOE1 口 |
|---|---|
| 绿 | PYG8（`IOEG8_G_LED`） |
| 蓝 | PYG9（`IOEG9_B_LED`） |
| 红 | PYG10（`IOEG10_R_LED`） |

## 2. 外部接口

### PORT.A（Grove，HY2.0-4P）

| 线色 | 定义 |
|---|---|
| 黑 | GND |
| 红 | 5V（由 M5PM1 G0 `PMG0_GROVE5V_EN` 控制方向） |
| 黄 | G6（UART2_TX，可作通用 IO） |
| 白 | G7（UART2_RX，可作通用 IO） |

### PORT.CHAIN（HY2.0-4P）

| 线色 | 定义 |
|---|---|
| 黑 | GND |
| 红 | 5V（由 M5PM1 G3 `PMG3_CHAIN5V_EN` 控制） |
| 黄 | G18（UART1_TX） |
| 白 | G17（UART1_RX） |

### Ext.Port（2.54mm 15P）

| PIN | 功能 | PIN | 功能 |
|---|---|---|---|
| 1 | GND | 9 | G43 |
| 2 | 5VOUT | 10 | G44 |
| 3 | G13 | 11 | G0_BOOT |
| 4 | G12 | 12 | CHIP_EN |
| 5 | G11 | 13 | 3V3_L2 |
| 6 | G10 | 14 | VBAT |
| 7 | G9 | 15 | 5VIN |
| 8 | G8 | | |

> 15P 的 5V 输出由 M5IOE1 **PYG6**（`IOEG6_HEADER5V_EN`）开关。
> 升压 `BOOST_5V`（Grove / Chain / Header 的 5V 支路来源）由 M5IOE1 **PYG4**（`IOEG4_BOOST_L3B_EN`）
> 控制 SY7088DGC 产生。

## 3. M5PM1（`0x6E`，I²C G2/G3）

### GPIO

| 脚 | 功能 | 说明 |
|---|---|---|
| G0 | `PMG0_GROVE5V_EN` | 高=输出 5V，低=关闭并允许外部 5V 灌入 |
| G1 | `PMG1_IRQOUT` | 中断输出 → ESP32-S3 **G14** |
| G2 | `PMG2_RTC_INT` | 输入：RX8130CE 的 RTC 中断 |
| G3 | `PMG3_CHAIN5V_EN` | Chain 口 5V 方向控制 |
| G4 | `PMG4_IMU_INT` | 输入：BMI270 INT1 |

### 电源总闸

| 别名 | 宏 | 作用 |
|---|---|---|
| `DCDC3V3_EN_PP` | `PM_3V3_L2_EN` | 输出 `3V3_L2`：ESP32-S3、M5IOE1、系统外设、按键上拉 |
| `LDO3V3_EN_PP` | `PM_3V3_L1_EN` | 输出 `3V3_L1`：IMU 等低功耗唤醒域 |
| `CHG_EN_PP` | `PM_CHG_EN` | LGS4056HDA 充电使能 |

## 4. M5IOE1（`0x4F`，I²C G2/G3）

> 地址由 `IOEG7 (ADDR_SET)` 经 10K 下拉固定为 `0x4F`，因此代码里用 `M5IOE1_DEFAULT_ADDR_2`。

| 口 | 功能 | 宏 |
|---|---|---|
| PYG1 | 屏幕复位 | `IOEG1_TFT_RST` |
| PYG2 | 红外收发供电 | `IOEG2_IR_L3B_EN` |
| PYG3 | 读充电状态 | `IOEG3_CHG_STA` |
| PYG4 | 升压使能（BOOST_5V） | `IOEG4_BOOST_L3B_EN` |
| PYG5 | 编解码器+麦克风供电 | `IOEG5_CODER_L3B_EN` |
| PYG6 | Ext.Port 5V 开关 | `IOEG6_HEADER5V_EN` |
| PYG8 / 9 / 10 | RGB LED 的 G / B / R | `IOEG8/9/10_*_LED` |
| PYG11 | 屏幕背光（PWM，经 Q7） | `IOEG11_TFT_BL_EN` |
| PYG12 | 屏幕供电 `TFT_3V3_L3B` | `IOEG12_TFT_L3B_EN` |

## 5. M5Unified 里的引脚名

Arduino 侧不要硬编码，走 M5Unified 的枚举：

```cpp
Wire1.setPins(M5.getPin(m5::pin_name_t::in_i2c_sda),   // G3
              M5.getPin(m5::pin_name_t::in_i2c_scl));  // G2
```

`in_` 前缀 = 板载内部总线；外部 Grove/Chain 总线在 M5Unified 里是 `ex_` 系列。
