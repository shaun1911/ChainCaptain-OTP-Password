# Chain Captain 开发环境（本机 .）

本机现在有**两条独立的产品线、两套 ESP-IDF 版本**，互不影响：

| 产品 | 工程 | ESP-IDF | 工具链目录 | 环境脚本 |
|---|---|---|---|---|
| Stack-chan（CoreS3 机器人） | `stackchan\firmware` | **6.1.1** | `%USERPROFILE%\.espressif` | `tools\idf-env.ps1` |
| Chain Captain（C160 主控） | `chain-captain\*` | **5.5.5** | `C:\Espressif\tools` | `tools\chain-env.ps1` |

> **两条线不要共用一个终端。** Chain Captain 固件在 `userdemo/main/idf_component.yml`
> 里写死了 `idf: ">=5.5.5,<6.0.0"`，用 6.1.1 编不过；反过来 stackchan 也不能用 5.5.5。
> 各自开一个新终端、加载各自的 env 脚本即可。

## 1. 目录

```
.\
├─ tools\
│  ├─ bin\eim.exe              ESP-IDF Installation Manager（多版本管理）
│  ├─ bin\arduino-cli.exe      Arduino 命令行
│  ├─ v5.5.5\esp-idf\          ESP-IDF v5.5.5 源码（eim 装的，带 .git）
│  ├─ eim_idf.json             eim 的版本登记表
│  ├─ chain-env.ps1            ← Chain Captain 载入 IDF 5.5.5
│  ├─ chain-build.ps1          ← 编译 chain-captain 工程
│  ├─ chain-flash.ps1          ← 烧录 + 串口
│  ├─ arduino.ps1              ← arduino-cli 的编译/上传封装
│  ├─ idf-env.ps1 / build.ps1 / flash.ps1   （Stack-chan，6.1.1，原样保留）
│  └─ esp-idf-6.1.1\           （Stack-chan 的 IDF，原样保留）
├─ chain-captain\
│  ├─ userdemo\                官方出厂固件（参考实现，main/hal + main/apps + simu）
│  ├─ powerdemo\               官方功耗测试工程（tests\<case>\ 每个都是独立 IDF 工程）
│  └─ libs\                    Arduino 驱动库源码（M5Chain/M5PM1/M5IOE1/M5Unified/M5GFX）
└─ docs\chain-captain\
   ├─ README.md                产品/软件栈/资源速查
   ├─ PINMAP.md                全部管脚
   ├─ POWER.md                 分级供电与唤醒
   ├─ ENV.md                   本文件
   └─ _raw\                    官方文档页的原始抓取（html + 抽出的 txt）
```

## 2. 安装步骤（可复现）

### 2.1 ESP-IDF v5.5.5

**结论：eim 适合"从零安装"，但不要用它重装一个已存在的目录。**
本次实际走通的是「eim 只用于下载解压工具链 + 手工 git clone」的混合路线，理由见 §6 的坑。

已装好的状态（无需重做）：

| 项 | 值 |
|---|---|
| IDF 源码 | `.\tools\v5.5.5\esp-idf`（git clone，含子模块，0.45GB） |
| **工具链根目录** | **`C:\Espressif`**（即 `IDF_TOOLS_PATH`，工具在 `<根>\tools\`，缓存包在 `<根>\dist\`） |
| Python venv | `C:\Espressif\python_env\idf5.5_py3.13_env` |
| 已装工具 | xtensa-esp-elf `esp-14.2.0_20260121`、riscv32-esp-elf 同版本、xtensa-esp-elf-gdb `17.1_20260402`、esp32ulp-elf、esp-rom-elfs、cmake 3.30.2、ninja 1.12.1、ccache 4.12.1、idf-exe 1.0.3、dfu-util 0.11、openocd-esp32 |

复现步骤：

```powershell
# 1) 源码（比 eim 的自愈逻辑更可控；16 分钟 / 0.45GB）
git clone --depth 1 --branch v5.5.5 --recurse-submodules --shallow-submodules `
  https://github.com/espressif/esp-idf.git .\tools\v5.5.5\esp-idf

# 2) 工具链 + venv（务必用根目录 C:\Espressif，不是 C:\Espressif\tools！）
$env:IDF_PATH='.\tools\v5.5.5\esp-idf'
$env:IDF_TOOLS_PATH='C:\Espressif'
$env:PYTHONUTF8='1'
cd .\tools\v5.5.5\esp-idf
.\install.ps1 esp32s3
```

大工具包（xtensa 394.7MB / riscv32 673.2MB）**建议先自己下载到 `<根>\dist\` 并校验 sha256**，
`install.ps1` 会校验并跳过下载。取 URL/sha256 的权威来源：
`https://raw.githubusercontent.com/espressif/esp-idf/v5.5.5/tools/tools.json`（字段 `win64.url` / `win64.sha256` / `win64.size`）。

### 2.2 Arduino 侧

```powershell
$ac = '.\tools\bin\arduino-cli.exe'
# 1) arduino-cli（与已装的 Arduino IDE 2.3.6 共用 %LOCALAPPDATA%\Arduino15）
curl.exe -L -o $env:TEMP\ac.zip https://github.com/arduino/arduino-cli/releases/download/v1.6.0/arduino-cli_1.6.0_Windows_64bit.zip
Expand-Archive $env:TEMP\ac.zip -DestinationPath .\tools\bin -Force

# 2) 注册 M5Stack 板卡索引（官方要求 >= 3.3.10-a，索引里最新 3.3.10 已含 M5ChainCaptain）
& $ac config init --overwrite
& $ac config add board_manager.additional_urls `
  https://static-cdn.m5stack.com/resource/arduino/package_m5stack_index.json
& $ac core update-index
& $ac core install m5stack:esp32@3.3.10

# 3) 驱动库（文档要求 M5Unified / M5GFX >= 0.3.0）
& $ac lib install 'M5Unified@0.3.1' 'M5GFX@0.3.1' 'M5Chain@1.0.10' 'M5PM1@1.0.7' 'M5IOE1@1.0.9'
```

> **省时间的关键**：`m5stack:esp32@3.3.10` 要的 xtensa/riscv 工具链与 ESP-IDF 5.5.5 是**同一批文件**。
> 把已校验的 zip 直接放进 Arduino 的 staging 目录，arduino-cli 会校验后跳过下载：
>
> ```powershell
> $stg = "$env:LOCALAPPDATA\Arduino15\staging\packages"
> Copy-Item 'C:\Espressif\dist\xtensa-esp-elf-14.2.0_20260121-x86_64-w64-mingw32.zip' $stg
> Copy-Item 'C:\Espressif\dist\riscv32-esp-elf-14.2.0_20260121-x86_64-w64-mingw32.zip' $stg
> ```
>
> 这一招省掉 1GB 下载。剩下的 `esp32-libs-*`（每颗芯片一份，共约 300MB）没法复用，只能下。

### 2.3 userdemo 的外部组件

```powershell
cd .\chain-captain\userdemo
python fetch_repos.py      # 按 repos.json 克隆并打补丁
```

> `fetch_repos.py` 是**完整 clone**（不浅克隆），lvgl / M5GFX 历史很大，本机网络下会长时间卡住。
> 已改用手工浅克隆，等价且快得多：
>
> ```powershell
> $u = '.\chain-captain\userdemo'
> git clone --depth 1 --branch 0.2.28 https://github.com/m5stack/M5GFX.git $u\components\M5GFX
> git -C $u\components\M5GFX apply $u\patches\M5GFX-lvgl-font.patch
> git clone --depth 1 --branch v7.4.3 https://github.com/bblanchon/ArduinoJson.git $u\components\ArduinoJson
> git clone --depth 1 --branch v9.5.0 https://github.com/lvgl/lvgl.git $u\components\lvgl
> git clone https://github.com/78/esp-wifi-connect.git $u\components\esp-wifi-connect
> git -C $u\components\esp-wifi-connect checkout c24b97c194e6b4a1d7be0237b3c28980661cac1e
> git -C $u\components\esp-wifi-connect apply $u\patches\esp-wifi-connect-thread-safety.patch
> ```
>
> 两个补丁都必须打：`M5GFX-lvgl-font.patch`（LVGL 字体）和
> `esp-wifi-connect-thread-safety.patch`（线程安全）。

## 3. 日常命令

```powershell
# —— ESP-IDF 路线（Chain Captain）——
. .\tools\chain-env.ps1                     # 每个新终端先加载
.\tools\chain-build.ps1                     # 编译 userdemo
.\tools\chain-build.ps1 -Clean              # fullclean 后编
.\tools\chain-build.ps1 -Project .\chain-captain\powerdemo\tests\l3a_idle
.\tools\chain-flash.ps1 -Port COM3          # 烧录 + monitor

# —— Arduino 路线 ——
.\tools\arduino.ps1 -ListPorts
.\tools\arduino.ps1 -Examples M5Unified     # 看例程在哪
.\tools\arduino.ps1 -Compile .\blink\blink.ino
.\tools\arduino.ps1 -Upload  .\blink\blink.ino -Port COM3

# —— 淡出 eim（不想用脚本时）——
.\tools\bin\eim.exe run "idf.py build" v5.5.5
.\tools\bin\eim.exe shell v5.5.5
```

## 4. 硬件连接与烧录

- 数据线插 USB-C；本机识别为 **COM3**（`USB 串行设备`）。
- 正常情况直接烧；上传失败时长按电源键到**侧边绿灯闪烁**（下载模式）再试。
- 单击电源开机 / 双击关机。
- Chain 口接节点时注意 **Chain Bridge 箭头从主控朝外**，且 Chain 5V 输出要开着（M5PM1 G3）。

## 5. 实测结果

> 2026-12-08 在本机跑通的记录。

**ESP-IDF 路线（已完整验证）**

```
$ idf.py --version
ESP-IDF v5.5.5

$ chain-build.ps1
...
Project build complete.
ChainCaptain-UserDemo.bin binary size 0x25d330 bytes.   <- 2.4 MB
Smallest app partition is 0x580000 bytes. 0x322cd0 bytes (57%) free.
```

- 首次配置 19.6s，增量编译 2.3 分钟（2092 个构建目标）。
- 只报了两条无害 warning：M5GFX `common.cpp` 未使用变量、`node_draw.cpp` 未使用函数。
- 组件全部解析到位：`ArduinoJson / M5GFX / esp-wifi-connect / lvgl / mooncake / mooncake_log /
  smooth_ui_toolkit` + managed_components `esp_codec_dev / esp_lvgl_port / bmi270 / m5ioe1 / m5pm1`。
- `idf.py --version` 若只打印 `v1.0.3`，那是 idf-exe 包装器版本；真实版本用
  `python <IDF_PATH>\tools\idf.py --version` 或直接看构建日志里的 `ESP-IDF v5.5.5`。

**Arduino 路线（已验证编译）**

```
$ arduino-cli board listall m5stack
Board Name     FQBN
M5ChainCaptain m5stack:esp32:m5stack_chain_captain      <- 注意 ID 不是显示名

$ arduino.ps1 -Compile ...\examples\smoke_test
Sketch uses 591923 bytes (45%) of program storage space. Maximum is 1310720 bytes.
Global variables use 26384 bytes (8%) of dynamic memory.

$ arduino.ps1 -Compile ...\examples\chain_scan
Sketch uses 596471 bytes (45%) of program storage space. Maximum is 1310720 bytes.
```

- 板卡包：`m5stack:esp32 3.3.10`（另装了 xtensa-esp-elf-gdb / openocd / esptool 5.3.0 / mkspiffs / mklittlefs 与各芯片 libs）。
- 库：`M5Unified 0.3.1`、`M5GFX 0.3.1`、`M5Chain 1.0.10`、`M5PM1 1.0.7`、`M5IOE1 1.0.9`。
- ⚠️ **Arduino 默认分区方案 app 上限只有 1.31MB**，而 IDF 工程的分区表给了 5.5MB。
  做正式固件（带 LVGL/字库/音频）时要在 Tools 里换更大的 Partition Scheme，否则会超。
- 实机验证：`idf.py -p COM4 flash` 已多次验证可用（USB-Serial/JTAG，重启后自动重连）。
  注意本机还有别的 ESP32-S3（COM3 / COM5，VID 303A:1001），刷之前先确认端口对应哪块板。

## 6. 踩过的坑

| 现象 | 处理 |
|---|---|
| **`eim install` 把已有 IDF 目录清空**（只剩 `.git`，且 `git log` 报 no commits） | eim 的"prepare clone"会拒绝非空目录并反复重试，重试过程把工作树毁了，`.git` 也只留半个临时 pack。**教训：目录已存在时改用 `eim fix`，或干脆手工 git clone；绝不要对半成品目录重跑 `eim install`** |
| `IDF_TOOLS_PATH` 设成 `C:\Espressif\tools`，结果工具装到 `C:\Espressif\tools\tools\`、缓存到 `C:\Espressif\tools\dist\` | `IDF_TOOLS_PATH` 是**根目录**：应为 `C:\Espressif`（工具在 `<根>\tools`，缓存包在 `<根>\dist`） |
| 大工具包下载卡在 ~65–140 KB/s，动辄 1 小时 | 单连接被限速。用「分段 range 并发 + 末尾按偏移拼装」能到 300+ KB/s；或直接按 tools.json 的 sha256 校验后放进 `<根>\dist` 跳过下载 |
| curl 用 `--retry` 的重试把已下好的分片**截断成 0 字节** | `--retry` 会重新打开并 truncate 输出文件。要么去掉 `--retry`，要么改用 `-C -` 续传（追加语义），要么自己控制 range 与追加 |
| 同时开多个大下载，每个都掉到 ~10 KB/s | GitHub 单路过 TCP 更容易被限速；**串行**反而更快（克隆阶段实测 65 MB/min） |
| `fetch_repos.py` 长时间卡在 M5GFX/lvgl | 它是完整 clone。改用 `--depth 1 --branch <tag>` 浅克隆 + 手动 `git apply` 两个补丁（见 §2.3） |
| `eim list` 报错/exit 1 | 它只认自己 `--esp-idf-json-path` 下登记过的安装；6.1.1 是手工装的，不认识属正常 |
| Arduino 已装 `esp32@3.2.0` 仍编不了 Chain Captain | M5Stack 板卡在 `m5stack:esp32` 包里（另一个 packager），必须单独装 |
| 想复用 Stack-chan（6.1.1）的工具链 | 别。6.1.1 的 xtensa 是 gcc **15.2**、riscv 是 `esp-15.2.0_20251204`，而 5.5.5 要 gcc **14.2**、`esp-14.2.0_20260121`。版本不匹配时 export/链接都会出问题 |
| `.\tools\eim_idf.json` 里留了一条 `"status": "in_progress"` 的 v5.5.5 记录 | 那是 eim 中途被打断留下的。**不要对它跑 `eim fix` / `eim remove`**——`remove` 会删目录。现在这套安装完全由 `chain-env.ps1` 手工管理，eim 只当"下载器"用过 |

## 7. 还没验证的

- **实机烧录**：本机 COM3 有串口设备，但没确认是不是 Chain Captain，所以没敢刷（刷错板子风险高）。
  确认板子后再跑 `chain-flash.ps1 -Port COM3` 或 `arduino.ps1 -Upload ... -Port COM3`。
- **`simu/` 桌面模拟器**：需要 SDL2 + libzmq（Windows 上要 MSYS2/vcpkg），未搭。
