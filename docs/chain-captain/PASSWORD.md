# 密码管理（Chain Captain）

在 Chain Captain 上加了一个**密码库**：条目存在设备 NVS 里，通过 **BLE 键盘**（HID over GATT）
直接"打"进电脑——电脑那边不需要装任何软件。配套桌面工具负责录入和管理条目。

> 状态：BLE 键盘已验证可广播、可被 Windows 识别为 HID 键盘；密码库的增删改查 + 打字触发已通过
> 端到端测试；**设备端 app（PASSWORDS）已加入启动器**，可脱离电脑按 `A` 打字。

## 1.1 设备上怎么用

启动器里选 **PASSWORDS**（挂锁图标）→ 列表显示条目（名称 / 用户名 / 打字方式）：

| 按键 | 动作 |
|---|---|
| `B` / `C` | 上一条 / 下一条（选择会写 NVS，下次打开停在同一条） |
| `A` | 把当前条目打成键盘输入（未配对时屏幕提示 `NOT PAIRED`） |
| `Home` | 退出 |

屏幕底部一行显示 `BT: connected` / `BT: not paired`；打字时上方出现 `TYPING password`
或 `TYPING user + password`，2.5 秒后自动消失。条目名建议用英文——GFX 字库没有中文，
中文会被显示成 `?`（工具里显示正常）。

## 1. 为什么是蓝牙，不是 USB

USB-C 口在 ESP32-S3 上由 **USB-Serial/JTAG 与 USB-OTG 共用同一对 D+/D- 引脚，同一时刻只能一个工作**。
现有固件把控制台放在 USB-Serial/JTAG 上（COM4 刷机 + OTP 工具都靠它），换成 USB HID 会把这条路顶掉，
而且实测 `tinyusb_driver_install()` 直接返回 `ESP_ERR_INVALID_STATE`（PHY 被占）。

走蓝牙的收益：

- **USB 完全不动**：刷机、充电、COM4 控制台、OTP 工具全部保持原状
- 机身不用插任何东西，外观零改动
- IDF 自带 `esp_hid`（NimBLE 版 HID 服务），不需要外部组件

代价：首次要配对一次；**BIOS/UEFI、BitLocker 预启动 PIN 这类阶段打不了字**（蓝牙栈要等操作系统起来）。

## 2. 用法

### 配对（只做一次）

Windows：**设置 → 蓝牙和设备 → 添加设备 → 蓝牙 → 选 `Chain Captain`**。
之后开机自动重连。设备 MAC 是 `AA:BB:CC:DD:EE:01`（比 USB 的 MAC 大 2，正常）。

### 录入条目

```powershell
python .\tools\otp-serial-tool\otp_tool.py --port COM4
```

在「密码」区填 **名称 / 用户名 / 密码**，选打字方式：

| 方式 | 实际输入内容 |
|---|---|
| 登录表单 | `用户名` + `Tab` + `密码` + `回车` |
| 仅密码 | 只输入密码（不回车） |

点「添加条目」下发到设备；列表里可以「设为当前」「删除」。
光标定位到电脑上的输入框后点「在电脑上输入」，设备就会把该条目的内容打进当前焦点窗口。

## 3. 串口协议（走原来的 COM4 控制台）

回复前缀 `#PWD `，与 `#OTP `、`#BLE ` 共存。字段值都是 **URL 编码**（所以名字/密码里可以有空格、
中文、`&`、`|`）。

| 命令 | 回复 |
|---|---|
| `PWD LIST` | `OK LIST count=2 sel=0` + `OK ITEMS items=0:GitHub\|alice\|login;1:Mail\|bob\|pass` |
| `PWD ADD name=.. user=.. pass=.. mode=login\|pass` | `OK ADD index=2 count=3` |
| `PWD DEL <index>` | `OK DEL count=2 sel=0` |
| `PWD SELECT <index>` | `OK SELECT sel=1 count=3` |
| `PWD TYPE [index]` | `OK TYPE index=0 queued=18` |
| `PWD CLEAR` | `OK CLEAR count=0` |
| `BLE STATUS` | `OK STATUS connected=1 typing=0 adv=1 bonds=1` |
| `BLE STOP` / `BLE START` | 停止 / 开始广播（控制是否可被发现） |
| `BLE CLEAR` | 解除所有绑定并重新广播（Windows 留着旧配对时用） |
| `KBD TYPE <text>` | 直接让键盘打一段文本（调试用） |

## 3.1 连接管理在哪儿

### 设备上：启动器 → **BLUETOOTH**

屏幕显示 `state: connected / advertising / off` 和 `paired PCs: N`，三个动作（`A` 执行、`B/C` 选）：

| 动作 | 作用 |
|---|---|
| `pairing mode (new PC)` | 断开当前电脑、记住它并在 120 秒内拒绝它重连，让新电脑能搜到 |
| `advertising: toggle` | 停止 / 开始广播（连接中会提示改用配对模式） |
| `show status` | 把当前 bonds/adv 数字打到提示行 |

### 桌面工具里

密码区的状态行 + 「解除配对」「开始/停止广播」两个按钮，作用和上面的菜单项一样。

### 绑定一台新电脑

1. 设备：**BLUETOOTH → `pairing mode (new PC)` → A**
2. 电脑：设置 → 蓝牙和设备 → 添加设备 → 蓝牙 → 选 `Chain Captain`（120 秒内完成）
3. 配对完成后设备上 `state` 变 `connected`

**为什么需要"配对模式"**：固件只支持 1 条 BLE 连接，而连着的时候控制器**根本不再广播**，
所以第二台电脑连"看到"它都做不到。配对模式会掉开当前连接、记住旧电脑的地址，并在 120 秒
窗口内**每次它想连回来就踢掉**（Windows 会自动重连已配对设备，把新电脑的窗口抢走）。
窗口结束时旧绑定仍然保留，旧电脑随时可以再连回来。

如果旧电脑就在旁边持续干扰（Windows 反复重试），最省事的办法是**先把它的蓝牙关掉**，
等新电脑配对完成再打开。串口等价命令：`BLE PAIR`。

> 串口侧等价命令：`BLE STATUS` / `BLE START` / `BLE STOP` / `BLE CLEAR` /
> `BLE SHOW`（把蓝牙 app 切到前台）。

错误：`ERR TYPE no BLE host connected`（没配对）、`ERR ADD vault is full (max 16)`、
`ERR TYPE index out of range`。

`PWD LIST` **不回传密码**，只回名称/用户名/打字方式——密码只在设备里，需要时会直接打进电脑。

## 4. 架构

```
桌面工具 ──USB CDC──► otp_console 任务 ──PWD ADD/DEL/SELECT/TYPE──► pwd_store
                              │                                        │ NVS "pwd"/"db" (JSON)
                              └──BLE STATUS/KBD TYPE──► ble_hid ◄─────┘ 取条目
                                                          │
                                            BLE HID (NimBLE + esp_hid)
                                                          ▼
                                              电脑（已配对的蓝牙键盘）
```

存储布局（NVS 命名空间 `pwd`，键 `db`）：

```json
{"v":1,"sel":0,"items":[
  {"n":"GitHub","u":"alice","p":"example-pass-1","m":1},
  {"n":"Mail","u":"bob","p":"example-pass-2","m":0}
]}
```

上限 16 条（NVS 字符串 4000 字节）。

## 5. 实现里踩的两个坑

**① 蓝牙把 M5GFX 的 DMA 内存吃掉了。** 第一次加 BLE 后启动就 panic，解调用栈是
`lgfx::v1::Bus_SPI::addDMAQueue` 里写空指针——屏幕每帧要做 SPI DMA，蓝牙控制器把
DMA-capable 内部 RAM 抢光，M5GFX 拿到 NULL 没有判空。修法：

- `ble_hid::init()` 挪到**首帧渲染之后**（`main.cpp` 主循环里第一次 `update()` 之后）
- NimBLE 主机缓冲改走 PSRAM（`CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL`）
- 收紧控制器：连接数 1、无静态 ACL TX 缓冲、MTU 64
- 效果：内部 RAM 82KB → 36KB，DMA 74KB → 28KB，不再 panic

**② 广播被控制器拒绝，HCI `0x207 BLE_ERR_MEM_CAPACITY`。** 把 `BT_CTRL_BLE_MAX_ACT`
压到 1 太狠（广播实例也算一个 activity），放宽到 3 后 `rc=0` 正常广播。

**③ 电脑提示"电量不足"。** esp_hid 会为 HID 设备自动注册 **Bluetooth Battery Service
（BAS, UUID 0x180F）**，但默认值是 0%。Windows 连上后读到 0% 就弹低电量提示。修法：
在 `esp_hidd_dev_init` 之后、以及每次 `ESP_HIDD_CONNECT_EVENT` 时调用
`esp_hidd_dev_battery_set(dev, GetHAL().getBatteryLevel())`，再用一个 60 秒任务刷新。
日志会打 `battery level reported: 91%`，`BLE STATUS` 里也能看到 `batt=91`。
注意电量是按电压估的（3300mV=0%，4200mV=100%），插 USB 充电时会偏高。

**④ 连接状态疯狂跳动（连上 ~50ms 就断，无限循环）。** 典型的**陈旧绑定**：设备端
`BLE CLEAR` / 配对模式清掉了绑定（`bonds=0`），但电脑还存着旧的 LTK。于是每次连接
都要做加密握手，设备没有密钥直接拒绝 → 电脑立刻断开重试 → 状态在 `connected` /
`advertising` 之间每秒跳好几次。日志特征：

```
[BLE-HID] host connected
[BLE-HID] battery level reported: 91%
[BLE-HID] host disconnected, advertising again      ← 只活了约 55ms
```

修法（任选）：电脑里"删除设备"后重新配对；或设备 BLUETOOTH → `pairing mode` 再配一次。
配对成功后设备侧 `bonds` 应为 1。

固件侧还加了**连接风暴熔断**：5 秒内连接 ≥4 次就暂停广播 10 秒，给电脑时间放弃陈旧绑定
（实测把无限循环压成每 10 秒几次）。顺带修了两个自己的 bug：`ble_gap_conn_find` 用错句柄
导致刷 `connection not found`（改用 GAP 监听器拿真实句柄）；`uint32` 截止时间比较写成
`int64` 会下溢，导致配对窗口/熔断判断**永远为假**（必须用 `int32`）。

这两个都是"看起来无关、实际互相踩"的典型，改动位置和数值都写在上面的 Kconfig 里了。

## 6. 验证记录（2026-12-08，COM4）

```
蓝牙      扫描器实测：AA:BB:CC:DD:EE:01  rssi=-43  name='Chain Captain'  HID=True
          NimBLE "advertising as HID keyboard rc=0"
密码库    PWD CLEAR/ADD×2/LIST/SELECT/TYPE/DEL 全部正确
          "PWD TYPE" 未配对时返回 ERR TYPE no BLE host connected（不阻塞）
客户端    python tools/pwd_tool_e2e.py → PASSWORD E2E OK
          · 列表同步、表单添加（登录/仅密码两种）、设为当前、删除
          · 中文用户名「张三」经 URL 编码往返无损
          · 未配对时打字被拒并在日志里留 ERR
```

## 7. 已知限制

- **密码在 NVS 里是明文**（JSON）。设备丢了等于密码泄露。硬化方向：开 NVS 加密，
  或做设备 PIN 解锁 + 内存中解密（用户当前选择了"不加锁"，所以没做）。
- **设备端界面已就绪**：`PASSWORDS`（列表 + `B`/`C` 切换 + `A` 打字 + 蓝牙状态）与
  `BLUETOOTH`（配对模式 / 广播开关 / 状态）都在启动器里，不接电脑也能操作。
- **屏幕没有中文字库**：条目名建议用英文，中文在设备上会显示成乱码（工具里正常）。
- **BLE 键盘到不了预启动阶段**（BIOS/BitLocker PIN）——这是蓝牙的固有边界。
- Wi-Fi 与蓝牙共用射频，重度 Wi-Fi 传输时按键可能会慢一点。
- 键位是 **US 布局**；AZERTY 等布局的数字行需要 Shift，可能打出别的符号。

## 8. 会话锁（防日常误用）

需求很具体：**不防丢、不防拆机，只防"放在桌上被别人拿起来按两下"**。所以这里不加密存储，
只做一把锁——锁着的时候设备不响应打字，工具不输入 PIN 就什么都看不到。

| 触发 | 行为 |
|---|---|
| 开机 | 密码库默认**锁定** |
| 蓝牙断开（拔线/电脑睡眠/走远） | 立刻锁定，内存里那点可打字状态清掉 |
| 5 分钟没有打字 | 自动锁定（`pwd::IdleLockMs`） |
| 工具启动 / 空闲 10 分钟 | 弹 PIN 框；不输就关窗口，列表和口令都已清空 |

命令：`PWD LOCK` / `PWD UNLOCK`（工具解锁后会自动下发 `PWD UNLOCK`）。锁定时：

- `PWD TYPE` 返回 `ERR TYPE vault locked - unlock in the desktop tool`
- `PWD LIST` 只回 `count=... locked=1`，**不回条目名**
- 设备屏幕底部显示 `VAULT LOCKED`，按 `A` 提示 `LOCKED - unlock in the tool`

PIN 存在电脑本地：`%APPDATA%\ChainCaptainTool\settings.json`，PBKDF2-HMAC-SHA256
（120k 次迭代 + 随机盐），只存哈希不存明文。**忘 PIN 就要删这个文件重新设**——设备里的密码不受影响。

### 设备上直接解锁

`PASSWORDS` 打开后如果锁定，屏幕就是 PIN 键盘：

```
LOCKED                          enter PIN
┌────┐ ┌────┐ ┌────┐ ┌────┐
│ 2  │ │ 4  │ │ 6  │ │ -  │     ← 当前位用 B/C 调，A 确认
└────┘ └────┘ └────┘ └────┘
          wrong PIN
A: confirm   B/C: change digit
Home: leave
```

- `B` / `C`：当前位 0–9 滚动；`A`：确认这一位并跳到下一位
- 第 4 位确认后自动校验：对 → 直接进列表；错 → 清空重来并提示 `wrong PIN`
- 连错 **5 次** → 冷却 **30 秒**（期间屏幕显示 `wait N s`）
- 设备里没设过 PIN → 显示 `NO PIN SET / set one in the desktop tool`

**一个 PIN，两边通用**：桌面工具第一次设 PIN 时会通过 `PWD SETPIN` 同步给设备
（连不上就等下次解锁时再同步）。之后在设备上按数字、或在电脑上输 PIN，都能解同一把锁。

> 串口也有 `PWD SETPIN <4-8位>` / `PWD PINSTATUS` / `PWD TRYPIN <pin>`：前两个方便配置与排查，
> `TRYPIN` 用于校验（同样吃 30 秒冷却）。注意**能接 USB 的人可以直接重设 PIN**——
> 这仍在"不防物理接触"的边界里，锁挡的是日常顺手乱按。

> 明确边界：这层锁挡的是"顺手用一下"的人。存储仍是 NVS 明文 JSON，能读 flash 的人照样读得到；
> 真要防那一层才需要加密（AES-GCM + 电脑持钥），当前按用户选择没有做。
