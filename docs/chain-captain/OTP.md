# OTP 口令显示（Chain Captain 新 app）

在 Chain Captain 上加了一个 **TOTP 口令显示** app：屏幕显示动态口令 + 剩余秒数进度条，
**最多存 8 个账号**，按键切换；通过 USB 串口对时、增删账号，配套一个 PySide6 上位机工具。

> 状态：已在 COM4 实机验证（编译、烧录、协议、开机、开屏、多令牌切换、口令与 RFC 6238 标准向量一致）。

## 1. 怎么用

```powershell
# 上位机（本机已装 PySide6 / pyserial）
python .\tools\otp-serial-tool\otp_tool.py --port COM4
```

1. **连接** → 工具每秒轮询设备状态，并拉取账号列表。
2. **同步电脑时间** → 把 PC 的 UTC 时间写进 RX8130 RTC。*没对时的话口令一定是错的*，
   屏幕上会显示 `TIME NOT SYNCED` 横幅。
3. **添加账号** → 粘贴 **Base32 明文**（`JBSWY3DPEHPK3PXP`、带空格分组也行），
   或者整条 **`otpauth://` URI**（见 §4.1），点「添加账号」，存进 NVS。
   设备最多 8 个。
4. **切账号** → 工具列表里选一行点「设为当前」，或者**直接在设备上按 `B`/`C`**。
5. **看口令** → 大号数字是设备算的，下面一行是本机用同一密钥算的，`✓ 一致` 即对齐。
6. **在设备上显示** → 让设备把 OTP 界面切到前台（`OTP SHOW`）。

设备上：`B` / `C` 上一个 / 下一个账号，`A` 在「口令页 / 详情页」之间切换，`Home` 退回启动器。
切账号只在 RAM 里改，**退出 app 时才写 NVS**，所以反复按 B/C 不会磨损 flash。

## 2. 设备界面

| 页面 | 内容 |
|---|---|
| 口令页（默认） | 左上角 **issuer**、右上角 `2/3 A:det`、大号 `123 456`（8 位则 `1234 5678`）、剩余秒数进度条（≤5s 变琥珀色）、`6位 / 30s`、账号名、`HH:MM:SS` 时钟 |
| 详情页 | token `2/3`、issuer、account、位数/周期、算法、密钥字节数、对时状态、时钟，底部 `B/C: token  A: code  Home: exit` |
| 无密钥 | `NO KEY` + `add a token with otp_tool over USB` |
| 未对时 | 底部琥珀横幅 `TIME NOT SYNCED - run otp_tool` |

> 屏幕用 M5GFX 内置字体，**没有中文字库**，所以界面文案是英文——和出厂其它 app 一致
> （自带字库只有 Noto Sans 的西文子集，用于 LVGL，不适用于 GFX 画布）。
> issuer/account 会自动按像素宽度截断加省略号，长名字不会溢出。

## 3. 架构

```
                    ┌──────────────────────── main/otp/ ────────────────────────┐
  host (pyserial)   │                                                           │
  ────────────────► │  otp_console.cpp  ──ADD/DEL/SELECT/LIST/TIME/SHOW──►       │
   #OTP ... ◄────── │  (FreeRTOS task,  stdin/stdout = USB Serial/JTAG)         │
                    │        │                         │                        │
                    │        ▼                         ▼                        │
                    │  otp_store.cpp  ──► NVS "otp"/"db" (JSON 令牌列表)         │
                    │  (令牌列表 + 选中项 + 时间基准) ──► HAL RTC                 │
                    │        │                                                  │
                    │        ▼                                                  │
                    │  otp_totp.cpp  (RFC 4648 Base32 + RFC 4226/6238 HMAC)     │
                    └────────┬──────────────────────────────────────────────────┘
                             │ otp::snapshot()  (线程安全快照)
                             ▼
              main/apps/app_otp/  ──GFX 画布──►  240×240 屏幕
              (mooncake AppAbility + KeyManager)
```

存储布局：NVS 命名空间 `otp`，键 `db` 存一个 JSON：

```json
{"v":2,"sel":0,"items":[
  {"is":"ExampleCorp","ac":"alice","se":"3FZRPORHTBU6FF5N","d":6,"p":30,"a":0},
  {"is":"GitHub","ac":"alice","se":"JBSWY3DPEHPK3PXP","d":6,"p":30,"a":0}
]}
```

`a` 是算法（0=SHA1 1=SHA256），密钥以 Base32 文本存放（长度可控、便于调试）。
旧版单密钥布局（`sec`/`len`/`dig`/`per`/`alg`）会在首次启动时**自动迁移**成一条令牌。

**为什么时间基准要单独做**：`otp::snapshot()` 每 250ms 被 UI 调用一次，如果每次都读 I2C RTC
会很浪费。所以 store 只在**初始化、对时、以及每 10 秒**读一次 RTC，中间用 `esp_timer`
毫秒数外推（`epoch = base_epoch + (millis - base_millis)/1000`），倒计时才平滑。

**为什么控制台必须是 USB-JTAG**：Chain Captain 的 USB-C 直连 ESP32-S3 原生 USB
（`USB\VID_303A`，USB-Serial/JTAG），而工程原配置是 UART0 主控制台 + USB-JTAG 副控制台
（副控制台只输出、不接收 stdin）。要让上位机发命令，得把 `sdkconfig.defaults` 里改成：

```ini
CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y
CONFIG_ESP_CONSOLE_SECONDARY_NONE=y
```

代价：日志也走 USB（和 UART0 时代一样刷屏）。所以**协议回复统一加 `#OTP ` 前缀**，
上位机只认这个前缀，日志全部丢到日志面板——两个通道共用一个串口但不打架。

**踩过的坑：不要用 `fgets()` 读这个控制台**。USB-Serial/JTAG 的 VFS 是非阻塞的，
`fgets()` 一旦发现接收缓冲暂时空了就会把**半行**当完整一行返回，长命令会被切成两条假命令
（现象：`OTP ADD ... issuer=ExampleCorp` 变成 `OTP ADD ... issuer=` + 另半行）。
现在按字节自己组行，`getchar() == EOF` 只当"暂时没数据"。长度上限 512 字节。

## 4. 串口协议

请求/回复都是一行，`\r\n` 结尾。协议版本 **proto=2**（加了令牌列表）。

| 命令 | 回复 | 说明 |
|---|---|---|
| `OTP PING` | `OK PONG proto=2` | 探活 + 协议版本 |
| `OTP STATUS` | `OK STATUS proto=2 key=1 count=2 index=0 issuer=ExampleCorp account=alice digits=6 period=30 algo=sha1 tset=1 rtc=1 epoch=… code=… remain=… clock=… secret_bytes=10` | 全量状态（当前选中项） |
| `OTP CODE` | `OK CODE code=818270 remain=20 epoch=… index=0` | 只取口令 |
| `OTP TYPE` | `OK TYPE code=818270 remain=20` | **用蓝牙键盘把当前口令打进电脑**（只打 6 位数字，不回车） |
| `OTP LIST` | `OK LIST count=2 sel=0` + `OK ITEMS items=0:ExampleCorp\|alice\|6\|30\|sha1;1:GitHub\|alice\|6\|30\|sha1` | 账号列表（两条回复，issuer/account 是百分号编码，**不含密钥**） |
| `OTP ADD <base32> [issuer=..] [account=..] [digits=N] [period=S] [algo=sha1\|sha256]` | `OK ADD index=2 count=3 sel=0` | 追加账号（名字需 URL 编码） |
| `OTP DEL <index>` | `OK DEL count=2 sel=0` | 删除，索引会重排 |
| `OTP SELECT <index>` | `OK SELECT count=3 sel=1` | 设为当前（写入 NVS） |
| `OTP TIME <epoch>` | `OK TIME epoch=… tset=1` | 设 UTC 时间（范围 2020–2100） |
| `OTP KEY <base32> [params…]` | `OK KEY count=1 sel=0 digits=6 period=30 algo=sha1` | 快捷方式：清空列表只留一个未命名令牌 |
| `OTP CLEAR` | `OK CLEAR count=0 sel=0` | 清空所有账号 |
| `OTP SHOW` | `OK SHOW` | 把 OTP 界面切到前台 |
| `OTP HELP` | 命令列表 | |

错误：`ERR ADD token list is full (max 8)`、`ERR ADD invalid Base32 secret`、
`ERR ARG digits must be 6..8`、`ERR DEL index out of range`、`ERR UNKNOWN <cmd>`、
`ERR NO_KEY`、`ERR NO_TIME`。

`SHOW` 只置一个 `std::atomic<bool>`，由**主循环**在 UI 线程里调 `GetMooncake().openApp()`——
不能在串口任务里直接开 app，会和 mooncake 的 UI 更新竞争。

> 命令行上限 512 字节。长命令**不需要**分块发送——固件按字节组行，能扛住 USB 包拆分。

### 4.1 otpauth:// URI 导入

上位机负责解析 URI，固件只收参数，所以协议本身不认 URL。支持范围：

```text
otpauth://totp/ExampleCorp:alice?secret=JBSWY3DPEHPK3PXP&issuer=ExampleCorp&digits=6&period=30
                 │        │                  │                        │                │
                 totp     issuer:account     secret(Base32)           显示用            参数
```

| 字段 | 支持情况 |
|---|---|
| `secret` | 必填，Base32（大小写不敏感，忽略空格/`-`/`=`） |
| `digits` | **6 / 7 / 8**，缺省 6；8 位时屏幕按 `1019 3379` 分组、字号自动降一档 |
| `period` | **15–300 秒**，缺省 30 |
| `algorithm` | **SHA1 / SHA256**，缺省 SHA1 |
| `issuer` / label | 写进设备（`issuer` + `account`），屏幕左上角显示 issuer、底部显示 account |
| `otpauth://hotp/...` | 拒绝（计数器型，设备不支持） |

超出范围的值在工具侧就会拦下并说明原因（例如 `不支持的位数 10（设备支持 6..8）`），
不会把设备写坏。工具还会在输入框下面回显"识别为 otpauth：ExampleCorp / alice · 6 位 / 30s / SHA1"。

## 5. 改了哪些文件

新增（865 行左右）：

| 文件 | 作用 |
|---|---|
| `main/otp/otp_totp.{h,cpp}` | Base32 编解码、HOTP/TOTP（mbedtls HMAC-SHA1/SHA256） |
| `main/otp/otp_store.{h,cpp}` | 令牌列表（JSON + NVS）、旧布局迁移、时间基准、线程安全快照 |
| `main/otp/otp_console.{h,cpp}` | 串口命令任务（ADD/DEL/SELECT/LIST/…）+ `SHOW` 标志 + 按字节组行 |
| `main/apps/app_otp/app_otp.{h,cpp}` | mooncake app（生命周期 + B/C 切账号 + A 翻页） |
| `main/apps/app_otp/view/view.{h,cpp}` | GFX 画布绘制（口令页 / 详情页 / issuer 截断 / 告警） |
| `main/assets/images/apps/otp.png` | 100×100 图标源 |
| `main/assets/res_c/image_app_otp.c` | 图标 RGB565 数据（手写生成，格式与 generate_assets.py 一致） |

修改：

| 文件 | 改动 |
|---|---|
| `main/main.cpp` | `otp::init()` + `otp::startConsole()` + 安装 app + 主循环消费 `SHOW` |
| `main/apps/apps.h` | include `app_otp.h` |
| `main/CMakeLists.txt` | GLOB 加 `otp/*.cpp`；REQUIRES 加 `mbedtls`（JSON 用的是工程里已有的 `ArduinoJson`） |
| `main/assets/assets.h` / `assets.cmake` / `manifest.json` | 注册 `image_app_otp` |
| `sdkconfig.defaults` | 控制台切到 USB Serial/JTAG |

> 图标是手写的 C 数组，因为完整资产管线需要 `lv_font_conv`（未安装）。
> manifest 里已经登记了，将来装了转换器跑 `generate_assets.py` 会生成同样的符号，
> 来源脚本是 `.\tools\gen_otp_icon.py`。

## 6. 验证记录（2026-12-08，COM4）

```
编译   ChainCaptain-UserDemo.bin 0x26aa40 (2.53MB)，app 分区余量 56%
烧录   Wrote 2533952 bytes @0x10000，Hash of data verified

单令牌协议  python tools/otp_e2e_test.py COM4  →  ALL CHECKS PASSED
       · RFC 6238 向量 T=1700000010 → 732303（设备 = 本地）
       · 30s 窗口滚动后仍一致；非法 Base32 / 未知命令正确报错

多令牌协议  python tools/otp_token_test.py COM4  →  ALL CHECKS PASSED
       · 旧单密钥布局自动迁移成 1 条令牌
       · ADD 两条（ExampleCorp / GitHub）→ LIST 正确回显
       · SELECT 切换后 STATUS.issuer 与 CODE 都变了（567612 → 611654）
       · 中文 issuer（张三）经百分号编码往返无损
       · DEL 中间项后索引重排正确
       · 越界 / 非法 digits / 未知选项 / 非法 Base32 全部拒绝
       · 第 9 条被拒（token list is full），8 条全部持久化

上位机      python tools/otp_tool_e2e.py（离屏 Qt，真连设备）→  TOOL E2E OK
       · 连接、状态解析、对时（漂移 -1s）
       · 加两个账号后列表控件与设备同步；从工具 SELECT 后 issuer=GitHub
       · 设备码 = 本地码（ExampleCorp 414387 / GitHub 216941 / 8 位 27640987）
       · 8 位码界面分组 2764 0987；删除后列表回落为 2 条
       · otpauth://hotp 被拒绝且设备状态不变

开屏与切换  OTP SHOW → "[OTP] on open"；界面打开时连续 SELECT 1/0/1
       （含 8位/60s/SHA256 那条）无 panic/assert，随后 PING/STATUS 正常
```

## 7. 已知限制 / 后续

- **屏幕时钟显示的是设备时区**。设备默认 `TZ=UTC0`，所以对时后屏幕上的 `HH:MM:SS` 是 UTC，
  比北京时间早 8 小时。要显示本地时间，在设备 **设置 → 时间 → Time Zone** 里选
  `Asia/Shanghai (CST-8)` 即可。**口令本身不受影响**——TOTP 只用 UTC epoch，
  代码里 epoch 与 HAL DateTime 的互转都走 `mktime/localtime_r`，改时区是自洽的。

- **上限 8 个账号**：受 NVS 字符串（4000 字节）和屏幕列表可读性限制。
  要更多就把 `otp::MaxTokens` 和存储改成多键分片。
- **密钥在 NVS 是明文**（JSON 里存 Base32）。设备丢了等于所有账号泄露。
  要硬化可以开 NVS 加密（`CONFIG_NVS_ENCRYPTION` + 烧录分区密钥），
  或用 M5PM1 的 RTC 域做密钥封装。
- **工具不知道历史账号的密钥**：`LIST` 不回传 secret，所以只有本次会话里加过的账号
  能做"本地校验"，其它显示"本次会话没有这个账号的密钥副本"。设备上的码仍然是权威值。
- **时间靠手动对时**。RTC 每天会漂几秒；严苛场景建议加 Wi-Fi NTP 定时校准
  （工程里已有 esp-wifi-connect，接线即可），或每次插电脑时由工具自动对时。
- **未做 HOTP（计数器型）**，也没做二维码扫码导入（只能粘 URI 文本）。
- 屏幕没有中文，`display.show` 之类要中文得走 LVGL + 自带 Noto 字体。
