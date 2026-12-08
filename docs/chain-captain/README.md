# Chain Captain（C160）开发速查

> 来源：<https://docs.m5stack.com/zh_CN/chain/Chain_Captain> 及同站 Arduino/ESP-IDF 子页。
> 原始抓取正文存于 [`_raw/`](_raw/)（含各外设 API 页全文），本文件是提炼后的结论。

## 1. 它是什么

**Chain 系列的可编程主控（Master）**，SKU `C160`。不是 Stack-chan 那类"机器人本体"，而是一只带 1.54" 彩屏的
**手持控制终端**：彩屏 + 3 键 + 红外收发 + IMU + RTC + 蓝牙/2.4G Wi-Fi，另外带一条 **Chain 总线**可挂
最多若干 Chain 子模块（RGB 灯、按键、舵机、测距……）。

典型场景：便携控制终端、智能家居中控、桌面交互面板、数据采集终端、红外遥控。

与仓库里已有的 `stackchan`（CoreS3 主控 + 舵机本体）是**两条独立的产品线**，只共用 ESP32-S3 与
M5Unified/M5GFX 生态。

## 2. 硬件要点

| 项 | 参数 |
|---|---|
| SoC | ESP32-S3R8，Xtensa LX7 双核 @240MHz |
| Flash / PSRAM | 16MB / 8MB（OPI，80MHz） |
| 无线 | 2.4GHz Wi-Fi + **BLE 5.0**（无经典蓝牙） |
| 屏幕 | 1.54" LCD 240×240（JD9853A，SPI） |
| IMU | BMI270（I²C `0x68`） |
| RTC | RX8130CE（I²C `0x32`），由常开电源 `3V3_L0` 供电 |
| 音频 | ES8311 编解码器（`0x18`）+ 模拟 MEMS 麦 + AW8737A 功放 + 1W@8Ω 喇叭 |
| 红外 | XL-IRM0038D 接收 / MHS153IRCT 发射，2m 正对 |
| 按键 | KEYA(OK) / KEYB(PREV) / KEYC(NEXT) + 1 电源键 |
| 指示灯 | 红=充电、绿=工作/下载模式，2 颗可编程 RGB（三路 PWM） |
| 电源管理 | Stamp Timer Power2：**M5PM1** `0x6E` + IO 扩展 **M5IOE1** `0x4F` |
| 电池 / 充电 | 3.7V 800mAh / LGS4056HDA 300mA |
| 接口 | USB-C、Chain(HY2.0-4P)、Grove(HY2.0-4P)、Ext.Port(1.54mm 15P) |
| 功耗 | 待机 4.2V@14.39µA，满载 4.2V@301.71mA |
| 尺寸 / 重量 | 56×40×17mm / 43.9g |

## 3. 三条开发路径与版本硬约束

| 路径 | 适合 | 版本要求（官方文档原文） |
|---|---|---|
| **Arduino** | 快速验证外设、小工具 | M5Stack 板管理 **≥ 3.3.10-a**，开发板选 `M5ChainCaptain`；M5Unified **≥ 0.3.0**、M5GFX **≥ 0.3.0** |
| **ESP-IDF** | 出厂固件这一类完整产品（LVGL 9 + 多 app） | **ESP-IDF 5.5.5**（`userdemo/main/idf_component.yml` 写死 `>=5.5.5,<6.0.0`） |
| **UiFlow2** | 图形化 / 教学 | <https://uiflow2.m5stack.com/> + 对应 UiFlow2 固件 |

> ⚠️ **最容易踩的坑**：本机 `stackchan/firmware` 用的是 **ESP-IDF 6.1.1**，
> 而 Chain Captain 出厂固件要求 **< 6.0.0**。两者必须用两套 IDF 共存，别共用一个终端环境。
> 本机已按此隔离：`tools/v5.5.5/esp-idf` + `C:\Espressif`（详见 [ENV.md](ENV.md)）。

## 4. 出厂固件是最好的参考实现

仓库：<https://github.com/m5stack/M5Chain-Captain-UserDemo>（本地 `chain-captain/userdemo`）

```
userdemo/
├─ CMakeLists.txt          工程名 ChainCaptain-UserDemo，PROJECT_VER V0.2
├─ partitions.csv          nvs 24K / phy 4K / factory 5.5MB @0x10000 / storage FAT 2.4MB @0x590000
├─ sdkconfig.defaults      IDF 5.5 配置：esp32s3、OCT PSRAM 80M、LVGL 9、mbedtls 走 PSRAM
├─ repos.json              外部组件清单（mooncake / smooth_ui_toolkit / M5GFX / ArduinoJson / lvgl / esp-wifi-connect）
├─ fetch_repos.py          按 repo 拉取
└─ main/
   ├─ hal/                 按外设拆分的 HAL —— 写新 app 直接复用
   │  hal_audio / hal_button / hal_chain / hal_display / hal_ezdata / hal_fs
   │  hal_imu / hal_ir / hal_power / hal_recorder / hal_rgb / hal_rtc / hal_settings / hal_wifi
   ├─ apps/                app_launcher + chain_iot / imu_bubble_level / ir_copy
   │                       / pomodoro_timer / recorder / settings
   └─ simu/                桌面模拟器：复用 main/apps + main/assets，LVGL + SDL2 + libzmq
```

1. **`main/hal/` 就是官方给出的抽象层**。做新功能优先在这层之上加 app，而不是重造驱动。
2. **`simu/` 能不上板调 UI**。它复用同一份 `main/apps`，桌面 CMake + SDL2 构建（Linux 示例为主）。

### 分区 / Wi-Fi 细节

- `sdkconfig.defaults` 只声明 **8MB** Flash（`CONFIG_ESPTOOLPY_FLASHSIZE_8MB=y`），分区表也止于 `0x800000`。
  实机是 16MB，**上方 8MB 未使用** → 未来扩 storage 或加 OTA 分区有余量。
- 存储分区是 FAT + wear leveling，512B 扇区（`CONFIG_FATFS_SECTOR_512`），刻意压在 FAT16 范围，
  够放 3 段 15 秒 22.05kHz 单声道 PCM。

## 5. Chain Bus 协议速查

```cpp
#include "M5Chain.h"
Chain M5Chain;
M5Chain.begin(&Serial1, 115200, 17 /*RX G17*/, 18 /*TX G18*/);  // Chain Captain 的 Chain 口 = UART1
uint16_t count = 0;
M5Chain.getDeviceNum(&count);          // 枚举数量
M5Chain.getDeviceList(&list);          // 每项含 id / device_type
M5Chain.setRGBLight(id, 100, &opr);    // 亮度 0-100
M5Chain.setRGBValue(id, 0, 1, rgb, 3, &opr);
```

> 文档示例用的是 **Chain DualKey** 的 `GPIO_NUM_5/6`（RXD/TXD）；**Chain Captain 要改成 G17/G18 + `Serial1`**，
> 别直接照抄示例。

## 6. 资源清单

| 类型 | 链接 |
|---|---|
| 产品文档 | <https://docs.m5stack.com/zh_CN/chain/Chain_Captain> |
| 原理图 PDF | `m5stack-doc.oss-cn-shenzhen.aliyuncs.com/1295/Chain_Captain_V0.6_SCH_PDF_20261104.pdf` |
| 尺寸图 / 结构文件 | `.../1295/Chain_Captain_model_size.pdf`；<https://github.com/m5stack/M5_Hardware/tree/master/Products/C160_Chain_Captain/Structures> |
| 出厂固件 | <https://github.com/m5stack/M5Chain-Captain-UserDemo> |
| 功耗测试工程 | <https://github.com/m5stack/M5Chain-Captain-PowerDemo> |
| 驱动库 | [M5Chain](https://github.com/m5stack/M5Chain) · [M5PM1](https://github.com/m5stack/M5PM1) · [M5IOE1](https://github.com/m5stack/M5IOE1) |
| 固件恢复 | WebBurner <https://burner.m5stack.com/V6EUZN>（出厂固件一键回滚） |

## 7. 自检草图（`examples/`）

| 草图 | 用途 |
|---|---|
| `smoke_test` | 一次点亮屏 / 3 键 / IMU / 电池读数，确认板子健康 |
| `chain_scan` | 枚举 Chain 总线上的子模块，打印 id 与类型 |

## 8. 已知坑（踩过再补）

| 现象 | 处理 |
|---|---|
| `idf.py` 编译报 IDF 版本不匹配 | 用了 6.1.1；Chain Captain 必须 5.5.5（见 ENV.md） |
| Grove/Chain/15P 外接 5V 供电时发热/反灌 | 必须关对应 5V 输出：`M5.Power.setExtOutput(false, …)`、M5IOE1 `IO6`；或 `cfg.output_power=false` |
| 在 L0/L1 下访问 M5IOE1 失败 | IO 扩展芯片由 `3V3_L2` 供电，L2 之前无电，必须先让 ESP32 起来 |
| 屏幕/音频/红外都不工作 | M5Unified 初始化才打开 L3B；裸 IDF 工程要自己开 M5IOE1 的 `IOEG5`/`IOEG12` 等 |
| Chain 枚举不到节点 | 检查桥接方向（箭头朝外）、主控用 G17/G18，且 Chain 5V 输出已开（M5PM1 G3） |
| 中文显示乱码/缺字 | M5GFX 内置只有 Montserrat 等西文字库，中文需自带 VLW 字库或走 LVGL |
| 加蓝牙后屏幕首帧崩溃（`Bus_SPI::addDMAQueue` 空指针） | 蓝牙控制器抢走 DMA 可用内部 RAM；BLE 初始化要放到首帧之后 + NimBLE 缓冲走 PSRAM（见 [PASSWORD.md](PASSWORD.md) §5） |

## 9. 已经做出来的东西

| 功能 | 说明 | 文档 |
|---|---|---|
| **OTP 口令显示** | 屏幕显示 TOTP 口令 + 倒计时；**最多 8 个账号，B/C 键切换**；串口增删改 + 对时；PySide6 上位机；支持 `otpauth://` URI 导入 | [OTP.md](OTP.md) |
| **密码管理** | 密码库 + BLE 键盘输入（配对一次，电脑端免装软件）；桌面工具录入管理 | [PASSWORD.md](PASSWORD.md) |
| 自检草图 | `examples/smoke_test`（屏/键/IMU/电池）、`examples/chain_scan`（Chain 节点枚举） | 本页 §7 |
