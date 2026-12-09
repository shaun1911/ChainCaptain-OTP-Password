# Chain Captain · OTP + 密码库 + 蓝牙键盘

在 M5Stack **Chain Captain（C160，ESP32-S3）** 上实现的一组实用功能：

- **TOTP 口令**：屏幕显示动态验证码 + 倒计时，最多 8 个账号，按键切换
- **密码库**：本地保存账号/密码，按键或桌面工具触发输入
- **蓝牙键盘**：设备变成 BLE HID 键盘，把口令/密码直接"打"进电脑，电脑端免装软件
- **设备端管理界面**：`BLUETOOTH` app 里切换广播、解除配对、查看状态
- **桌面管理工具**：PySide6 写的单文件 exe，负责录入、对时、触发输入

> 这套实现的出发点是：USB-C 口要留给刷机和串口控制台（ESP32-S3 的 USB-Serial/JTAG 与 USB-OTG
> 共用 D+/D-），所以输入走蓝牙，USB 一点不动。

## 目录结构

```
docs/
  esp32-ble-dev.md          ESP32 BLE 开发经验（踩坑记录，独立可复用）
  chain-captain/            产品笔记 / 引脚 / 功耗 / 环境 / OTP / 密码功能文档
firmware/
  sdkconfig.defaults        BLE + NimBLE 相关配置
  main/
    otp/                    TOTP 计算、NVS 存储、串口协议
    pwd/                    密码库（NVS JSON）
    blehid/                 BLE HID 键盘（NimBLE + esp_hid）
    apps/app_otp/           OTP 界面
    apps/app_pwd/           密码库界面
    apps/app_bt/            蓝牙管理界面
    assets/                 app 图标（RGB565）
    main.cpp                入口：装 app、串口任务、BLE 初始化时机
    CMakeLists.txt
tools/
  otp-tool/                 桌面工具源码（PySide6）+ 打包脚本
```

**固件是增量**：`firmware/main/` 只包含本项目的模块，需要叠加在
[M5Chain-Captain-UserDemo](https://github.com/m5stack/M5Chain-Captain-UserDemo) 的 `main/` 之上
（后者提供 HAL、launcher、mooncake 等）。目录结构保持一致，直接覆盖同名文件即可。

## 固件

依赖 **ESP-IDF 5.5.5**（`userdemo/main/idf_component.yml` 要求 `>=5.5.5,<6.0.0`）。

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p COM4 flash monitor
```

关键 `sdkconfig` 项（`firmware/sdkconfig.defaults` 里已给）：

```ini
CONFIG_BT_ENABLED=y
CONFIG_BT_NIMBLE_ENABLED=y
CONFIG_BT_NIMBLE_HID_SERVICE=y      # 少了它 esp_hid 的 NimBLE 实现整个被编译掉
CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y
CONFIG_BT_CTRL_BLE_MAX_ACT=3
CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1
```

BLE 初始化被刻意放在**首帧渲染之后**：蓝牙控制器会抢 DMA 可用的内部 RAM，
太早初始化会让屏幕的 SPI DMA 拿到空指针并崩溃（详见 `docs/esp32-ble-dev.md` §3.4）。

### 设备操作

| app | 按键 |
|---|---|
| OTP | `A` 把当前口令打进电脑（未配对时翻页看详情）、`B`/`C` 切账号、`Home` 退出 |
| PASSWORDS | `A` 输入当前条目、`B`/`C` 切换、`Home` 退出 |
| BLUETOOTH | `A` 执行、`B`/`C` 选择；`pairing mode` 换主机、开/关广播、查看状态 |
| 解锁 | 密码库锁定时先输 PIN：`B`/`C` 调数字、`A` 确认，4 位自动校验；连错 5 次冷却 30 秒 |

`pairing mode` 会断开当前电脑、记住它的地址并在 120 秒内拒绝它重连，这样另一台电脑才能搜到设备
（BLE 外设在已连接时不会广播）。

## 串口协议

控制台走 USB-Serial/JTAG（115200 8N1），回复带前缀 `#OTP ` / `#PWD ` / `#BLE `。
注意是 USB-Serial/JTAG 而不是 UART 引脚，`idf.py monitor` 直接可用。

```
OTP  PING | STATUS | CODE | TYPE | LIST | SHOW | HELP
OTP  TIME <epoch>
OTP  ADD <base32> [issuer=][account=][digits=][period=][algo=]
OTP  DEL <i> | SELECT <i> | CLEAR
PWD  LIST | SHOW | CLEAR
PWD  ADD name= user= pass= mode=login|pass
PWD  DEL <i> | SELECT <i> | TYPE [i]
BLE  STATUS | START | STOP | CLEAR | PAIR | SHOW
BLE  KBD TYPE <text>
```

- 字段值按 URL 编码，所以名称/密码里可以有空格、中文、`&`、`|`。
- `OTP ADD` 的密钥是 Base32（也接受整条 `otpauth://totp/...`，由桌面工具解析后下发）。
- `OTP` 保留了一组早期别名（`SETKEY` / `SECRET` / `CLEARKEY` / `SETTIME` / `REMOVE`），
  供脚本兼容，新代码用上表里的写法。
- 上限：TOTP 账号 **8 个**，密码条目 **16 个**（NVS 字符串 4000 字节限制）。
- `OTP TYPE` / `PWD TYPE` 需要蓝牙已连接；未配对返回 `ERR TYPE no BLE host connected`。

## 界面

桌面工具的三个典型状态（深色卡片式：口令主卡、TOTP/密码分栏、蓝牙状态、通讯日志）：

| 未连接 | 已连接 · 6 位口令 | 8 位 / 60 秒账号 |
|---|---|---|
| ![未连接](tools/otp-tool/screenshots/01-disconnected.png) | ![已连接](tools/otp-tool/screenshots/02-otp.png) | ![8 位](tools/otp-tool/screenshots/03-eight-digit.png) |

设备端界面（PASSWORDS / BLUETOOTH）见 [docs/chain-captain/PASSWORD.md](docs/chain-captain/PASSWORD.md)。

## 桌面工具

```
tools/otp-tool/dist/ChainCaptainTool.exe --port COM4
```

或用源码：

```bash
pip install pyserial PySide6
python tools/otp-tool/otp_tool.py --port COM4
```

重新打包：`tools/otp-tool/build-exe.ps1`（PyInstaller，输出约 43 MB 单文件）。

功能：对时、TOTP 账号增删改查、密码条目管理、蓝牙状态/解除配对/广播开关、
把选中的口令或密码通过蓝牙输入到当前焦点窗口。

## 文档

| 文档 | 内容 |
|---|---|
| [docs/esp32-ble-dev.md](docs/esp32-ble-dev.md) | **ESP32 BLE 开发经验**：esp_hid + NimBLE 骨架、配置、10 类坑（症状→根因→修法）、调试手段、检查清单 |
| [docs/chain-captain/OTP.md](docs/chain-captain/OTP.md) | OTP 功能：界面、存储、协议、`otpauth://` 导入 |
| [docs/chain-captain/PASSWORD.md](docs/chain-captain/PASSWORD.md) | 密码库 + 蓝牙键盘：架构、配对模式、踩坑 |
| [docs/chain-captain/README.md](docs/chain-captain/README.md) | 硬件规格、开发路径、Chain 总线速查 |
| [docs/chain-captain/PINMAP.md](docs/chain-captain/PINMAP.md) | 全部引脚（GPIO / M5PM1 / M5IOE1） |
| [docs/chain-captain/ENV.md](docs/chain-captain/ENV.md) | 环境安装与日常命令 |

## 已知限制

- **BLE 单连接**：一次只能连一台电脑；换机要先 `pairing mode`。
- **无法在 BIOS / UEFI / BitLocker 预启动阶段输入**——蓝牙栈要等操作系统起来。
- **键位是 US 布局**：AZERTY 等布局的数字行需要 Shift，可能打出别的符号。
- **密码在 NVS 里是明文**（JSON）。有一层**会话锁**防日常误用（设备断开/空闲自动上锁，工具 PIN 闸门），但锁挡不住能读 flash 的人；要防那一层需要加密存储。
- **屏幕无中文字库**：设备端条目名建议用英文，中文会显示成 `?`（桌面工具里正常）。
- 固件不含厂商 HAL / 组件，见上文"固件是增量"。

## 许可

MIT，见 [LICENSE](LICENSE)。
