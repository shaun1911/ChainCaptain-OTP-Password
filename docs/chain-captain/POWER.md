# Chain Captain 供电分级与唤醒

> 来源：官方「M5PM1 & M5IOE1 Power Management」页全文（`_raw/ard-pm.txt`）+
> [PowerDemo](https://github.com/m5stack/M5Chain-Captain-PowerDemo)（本地 `chain-captain/powerdemo`）。
> 这一层是 Chain Captain 与普通 ESP32 开发板最大的差别，做低功耗/电池产品必须先读。

## 1. 五个电源级（L0 → L3B）

分级是**按外设和功耗划分的，不是串联结构**：L1 ~ L3B 的输入全部来自 `3V3_L0`，
彼此独立，可以单独开关。

| 级别 | 输出 | 供电对象 | 谁来开 |
|---|---|---|---|
| **L0** | `3V3_L0` | M5PM1 自身 + RX8130CE RTC | 电池常供，永不断（只要电池有电） |
| **L1** | `3V3_L1` | IMU（BMI270）、RTC、唤醒逻辑 | M5PM1 `LDO3V3_EN_PP`（`PM_3V3_L1_EN`） |
| **L2** | `3V3_L2` | ESP32-S3、**M5IOE1**、系统外设、按键上拉 | M5PM1 `DCDC3V3_EN_PP`（`PM_3V3_L2_EN`） |
| **L3A** | — | 不是独立电压，是 **ESP32-S3 运行时的 L2 状态** | — |
| **L3B** | 各外设轨 | 屏幕(`TFT_3V3_L3B`)、音频(`CODER_3V3_L3B`)、红外(`IR_3V3_L3B`)、升压 `BOOST_5V`、Header/Grove/Chain 5V | **M5IOE1 逐路**开关 |

关键推论：

- **L0/L1 下 M5IOE1 没有电**（它在 L2 域）。所以「想靠 IOE1 打开屏幕」这件事必须等 ESP32 起来。
  同理，LM 级关断时读不到 IOE1 的任何寄存器。
- 上电后 M5PM1 默认已打开 L1、L2 和充电使能（`DCDC3V3_EN_PP`/`LDO3V3_EN_PP`/`CHG_EN_PP`），
  随后 **M5Unified 初始化时才去打开 L3B**（屏幕、音频等）。裸写 IDF 工程要自己开。
- 想让 M5PM1 完全断电自己（比 ESP32 deep sleep 更深）→ `pm1.shutdown()`，
  默认落到 **L0**：只剩 PMIC + RTC。要保留唤醒源或状态，得先配置对应级别的保持与唤醒。

## 2. 唤醒链路

两条唤醒源都先经过 M5PM1，再决定是否给整机上电；也可以只把中断透传到 ESP32：

```
BMI270 INT1 ──► M5PM1 G4 ──┐
                          ├──► (PMIC 重新走 L0→L1→L2→L3A 上电序列，ESP32 从 setup() 重跑)
RX8130CE /IRQ ─► M5PM1 G2 ──┘
                          └──► M5PM1 G1 (IRQOUT) ──► ESP32-S3 G14  (仅中断，不重启)
```

- **只唤醒 ESP32**（保持 L2，ESP32 自己睡）：
  - light sleep：`M5.Power.lightSleep(us, false)`，返回后继续执行
  - deep sleep：`M5.Power.deepSleep(us, false)`，复位重启
  - 外部中断走 **GPIO14 `ext0`**（对应 M5PM1 G1 的下拉）
- **让 PMIC 给整机重新上电**（更省，L1/L0 级）：
  ```cpp
  pm1.gpioSetWakeEnable(M5PM1_GPIO_NUM_4, true);              // G4 = IMU
  pm1.gpioSetWakeEdge(M5PM1_GPIO_NUM_4, M5PM1_GPIO_WAKE_FALLING);
  // 或 G2 = RTC： gpioSetWakeEnable(M5PM1_GPIO_NUM_2, true)
  pm1.shutdown();                                             // 之后靠 G2/G4 唤醒并重启
  ```

> 用 RTC/IMU 唤醒过以后再用 M5PM1 定时器，必须先关掉这些唤醒使能并清标志：
> `gpioSetWakeEnable(M5PM1_GPIO_NUM_2/4, false)` + `clearWakeSource(0x7F)`，否则会被提前唤醒。

## 3. 常用 API（Arduino）

### M5PM1

```cpp
#include <M5PM1.h>
M5PM1 pm1;
M5.begin();                                              // 先让 L2 起来
pm1.begin(&M5.In_I2C, M5PM1_DEFAULT_ADDR, M5PM1_I2C_FREQ_100K);   // 0x6E

// GPIO
pm1.gpioSetMode(M5PM1_GPIO_NUM_4, M5PM1_GPIO_MODE_INPUT);
pm1.gpioSetPull(M5PM1_GPIO_NUM_4, M5PM1_GPIO_PULL_UP);
pm1.gpioSetMode(M5PM1_GPIO_NUM_1, M5PM1_GPIO_MODE_OUTPUT);
pm1.gpioSetDrive(M5PM1_GPIO_NUM_1, M5PM1_GPIO_DRIVE_PUSHPULL);
pm1.gpioSetFunc(M5PM1_GPIO_NUM_1, M5PM1_GPIO_FUNC_IRQ);

// 中断屏蔽（用某个中断前先把无关的关掉）
pm1.irqSetGpioMaskAll(M5PM1_IRQ_MASK_ENABLE);
pm1.irqSetGpioMask(M5PM1_IRQ_GPIO4, M5PM1_IRQ_MASK_DISABLE);

// 定时器动作
pm1.timerSet(5, M5PM1_TIM_ACTION_POWEROFF);   // 概念示意，具体见 M5PM1 库 examples
```

定时器动作枚举：`M5PM1_TIM_ACTION_STOP/FLAG/REBOOT/POWERON/POWEROFF`。

### M5IOE1

```cpp
#include <M5IOE1.h>
M5IOE1 ioe1;
ioe1.begin(&M5.In_I2C, M5IOE1_DEFAULT_ADDR_2, M5IOE1_I2C_FREQ_100K);  // 地址固定 0x4F

#define IOE_IR_EN   M5IOE1_PIN_2
#define IOE_CHG_STA M5IOE1_PIN_3
#define IOE_BOOST   M5IOE1_PIN_4
#define IOE_AUDIO   M5IOE1_PIN_5
#define IOE_HEADER5V M5IOE1_PIN_6
#define IOE_LED_G   M5IOE1_PIN_8
#define IOE_LED_B   M5IOE1_PIN_9
#define IOE_LED_R   M5IOE1_PIN_10
#define IOE_BL_EN   M5IOE1_PIN_11

ioe1.pinMode(IOE_IR_EN, OUTPUT);
ioe1.digitalWrite(IOE_IR_EN, HIGH);          // 打开红外电路供电
ioe1.setDriveMode(IOE_LED_R, M5IOE1_DRIVE_PUSHPULL);
ioe1.analogWrite(M5IOE1_PWM_CH3, 128);       // 背光 50%
```

### 5V 输出与反灌

- `M5.begin()` 默认 `cfg.output_power = true` → Grove / Chain 的 5V 默认打开。
- **如果从 Grove-A、Chain 或 15P 的 5V 脚外部供电**，必须关掉对应输出，否则反灌：
  - Grove / Chain：`M5.Power.setExtOutput(false, …)`
  - 15P Header：M5IOE1 `IO6`
  - 或直接 `cfg.output_power = false`
- 另：I2C 空闲自动休眠是 M5PM1 的省电特性，唤醒它需要一次通信，
  **唤醒那笔事务可能失败，下一次才成功** —— 代码要容忍首个 NACK。

## 4. 实测功耗（PowerDemo，约 60s 窗口均值）

| 场景 | 3.7V | 4.2V |
|---|---:|---:|
| L0 关机（PMIC 关，仅 RTC 域） | 9.81 µA | 9.66 µA |
| L1 待机 | 20.87 µA | 20.80 µA |
| L2 深睡（无唤醒源） | 94.36 µA | 91.43 µA |
| IMU 唤醒 L1（10 Hz） | 37.48 µA | 37.27 µA |
| IMU 唤醒 L1（3.78 Hz） | 21.02 µA | 20.54 µA |
| IMU 唤醒 L2（10 Hz） | 111.00 µA | 108.55 µA |
| RTC 闹铃唤醒 L1 | 21.35 µA | 21.12 µA |
| RTC 定时唤醒 L1 | 21.15 µA | 20.63 µA |
| RTC 闹铃唤醒 L2 | 663.63 µA | 663.87 µA |
| RTC 定时唤醒 L2 | 665.16 µA | 665.77 µA |
| 按键唤醒 L2 | 94.21 µA | 91.40 µA |
| L3A 空闲（240MHz，关 DFS，L3B 全关） | 35.85 mA | 32.31 mA |
| 仅显示（背光 100%，静态画面） | 99.67 mA | 99.36 mA |
| 背光 0% / 50% / 100% | 43.85 / 75.42 / 99.69 mA | 39.51 / 70.30 / 99.50 mA |
| 正常工作（背光 50% + 8Hz 刷新） | 75.12 mA | 70.76 mA |
| IMU 采样（100Hz，屏关） | 37.54 mA | 33.75 mA |
| 红外发射（38kHz，10Hz NEC） | 39.15 mA | 34.96 mA |
| Wi-Fi 连接（PS_NONE） | 109.64 mA | 99.78 mA |
| Wi-Fi light sleep（PS_MAX_MODEM） | 6.19 mA | 6.01 mA |
| 满负载（白屏 100% + 音调 + RGB + IMU） | 458.70 mA | 431.60 mA |

> 全部在 `CHG_EN = 0`（关充电使能）下测得；打开充电使能后 L0 电流约 +5 µA。
> 结论：**耗时主要在背光和 Wi-Fi**，深睡能压到 ~94µA，L1/RTC 域可以到 ~21µA。

## 5. 做低功耗产品时的决策顺序

1. 先问「要不要保持 L3B 外设通电」——屏幕/音频/红外/5V 都可以单独关。
2. 再问「ESP32 睡觉够不够」——不够就 `pm1.shutdown()` 落到 L0/L1，靠 RTC/IMU 唤醒重启。
3. 需要状态保持时，配置 M5PM1 相应级别的保持位，而不是硬挺着不睡。
4. 从外部 5V 供电的形态，务必关掉 5V 输出方向。
