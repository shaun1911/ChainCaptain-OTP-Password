# OTP / 密码 管理工具（PySide6）

配合 `chain-captain/userdemo` 里的 `app_otp`、`app_pwd`、`app_bt` 使用：给 Chain Captain 对时、
管理 TOTP 账号和密码库、控制蓝牙配对，并通过蓝牙键盘把口令/密码打进电脑。

## PIN 锁（设备上也能解锁）

- 第一次启动让你设一个 **4–12 位 PIN**；之后每次打开、或空闲 10 分钟（`idle_seconds`）都要输入。
- 不输 PIN 直接关窗口，且锁定瞬间已清空口令大字、账号与密码列表。
- 解锁时会向设备下发 `PWD SETPIN <PIN>` + `PWD UNLOCK`：**一个 PIN 两边通用**。
- 设备端不接电脑也能解锁：`PASSWORDS` 锁定页用 `B`/`C` 调数字、`A` 确认，4 位自动校验；
  连错 5 次冷却 30 秒。
- 设备在**蓝牙断开**或**5 分钟没打字**时会自己重新上锁。
- PIN 存 `%APPDATA%\ChainCaptainTool\settings.json`，PBKDF2-HMAC-SHA256（120k 次迭代 + 随机盐），
  不存明文；忘了删文件重设即可（设备里的密码不受影响）。

## 串口占用（无变更不轮询）

- **不轮询**。断线靠串口读错误检测（拔线即上报），倒计时和口令都在本地时钟上跑。
- 唯一保留的是**60 秒对账一次**（`STATUS_POLL_MS`），用来发现"设备端自己改了什么"
  ——比如在设备上按 B/C 换了账号，或另一处工具增删了条目。固件不主动推送，这是唯一途径。
- 口令**本地计算**：会话里有密钥副本时，200ms 重绘不产生任何命令；没有副本时才在每个
  时间周期向设备要一次 `OTP CODE`（2 秒节流），跨周期期间显示等待而不是旧口令。
- 窗口**重新激活**、增删改、对时、切换账号 → 立刻同步一次（4 条命令），不等对账。
- 结果：稳定运行时约 **1 条/分钟**（原来是 60 条/分钟）。

## 直接用 exe（推荐）

```
F:\M5Stack\tools\otp-serial-tool\dist\ChainCaptainTool.exe  --port COM4
```

单文件、免安装、不需要 Python。桌面快捷方式 **Chain Captain OTP** 就指向它（带 `--port COM4`，
启动后自动连接）。约 43 MB，启动解包需要 2–4 秒。

重新打包：

```powershell
cd F:\M5Stack\tools\otp-serial-tool
.\build-exe.ps1            # 只打包
.\build-exe.ps1 -Open      # 打包并启动
```

## 从源码跑（开发用）

```powershell
python -m pip install pyserial PySide6
python F:\M5Stack\tools\otp-serial-tool\otp_tool.py --port COM4
```

（本机已装 PySide6 6.11.1 / pyserial 3.5。）

1. 选串口 → 点“连接”。连接后工具每秒发一次 `OTP STATUS`，并拉取账号列表。
2. **先对时**：点“同步电脑时间 (UTC)”。TOTP 依赖准确的 UTC 时间，没对时的话口令一定是错的
   （设备上会显示 `TIME NOT SYNCED`）。
3. **添加账号**：输入框支持两种粘法——
   - 裸 Base32：`3fzrporhtbu6ff5n`（带不带空格分组都可以），会存成“未命名”
   - 整条 **`otpauth://totp/...` URI**：解析出 secret / digits / period / algorithm / issuer / account，
     输入框下面回显 `识别为 otpauth：JumpServer / bzhou5 · 6 位 / 30s / SHA1`

   点“添加账号”写入设备。支持 `digits=6/7/8`、`period=15..300`、`algorithm=SHA1/SHA256`；
   `otpauth://hotp/...` 和超范围参数会在本地就被拦下，不会写进设备。
4. **切账号**：列表里选一行点“设为当前”；也可以**直接在设备上按 `B`/`C`**，
   工具的列表高亮会跟着设备走。
5. **删除**：列表里选一行点“删除”，后面的索引会自动前移。
6. 看“当前口令”：大号数字是设备算的，下面一行是**本机用同一密钥算的**，
   显示 `✓ 一致` 说明两边对齐。
   > `OTP LIST` 不回传密钥，所以只有**本次会话里加过**的账号能做本地校验，
   > 其它会提示“本次会话没有这个账号的密钥副本”。
7. “在设备上显示”会让设备把 OTP 界面切到前台（`OTP SHOW`）。

## 设备端协议

所有回复以 `#OTP ` 开头，能和普通日志混在同一个串口里而不打架。协议版本 `proto=2`。

| 命令 | 回复 |
|---|---|
| `OTP PING` | `OK PONG proto=2` |
| `OTP STATUS` | `OK STATUS proto=2 key=0/1 count=2 index=0 issuer=… account=… digits= period= algo= tset= rtc= epoch= code= remain= clock= secret_bytes=` |
| `OTP CODE` | `OK CODE code=123456 remain=20 epoch=… index=0` |
| `OTP LIST` | `OK LIST count=2 sel=0` + `OK ITEMS items=0:JumpServer\|bzhou5\|6\|30\|sha1;1:…` |
| `OTP ADD <base32> [issuer=..] [account=..] [digits=] [period=] [algo=]` | `OK ADD index=2 count=3 sel=0` |
| `OTP DEL <index>` | `OK DEL count=2 sel=0` |
| `OTP SELECT <index>` | `OK SELECT count=3 sel=1` |
| `OTP TIME <epoch>` | `OK TIME epoch=… tset=1` |
| `OTP KEY <base32> [params…]` | `OK KEY count=1 sel=0 …`（快捷方式：清空列表只留一个） |
| `OTP CLEAR` | `OK CLEAR count=0 sel=0` |
| `OTP SHOW` | `OK SHOW`（把 OTP 界面切到前台） |
| `OTP HELP` | 命令列表 |

`issuer` / `account` 是**百分号编码**（`quote(safe='')`），所以名字里可以有空格、中文、`|;:`。
错误回复统一 `ERR <CODE> <detail>`，例如 `ERR ADD token list is full (max 8)`。

> 命令行上限 512 字节，长命令**不需要**分块发送——固件按字节组行，能扛住 USB 包拆分
> （早期用 `fgets()` 时会被半行截断，已修）。

## 自测

```powershell
# 协议层：单令牌 + 多令牌（ADD/DEL/SELECT/LIST、迁移、上限、中文名）
python F:\M5Stack\tools\otp_e2e_test.py COM4
python F:\M5Stack\tools\otp_token_test.py COM4

# 工具本身（离屏跑 Qt，真实连设备）：多账号增删切换 + 本地校验
$env:QT_QPA_PLATFORM='offscreen'; python F:\M5Stack\tools\otp_tool_e2e.py
```

> 这些测试会改写设备里的账号列表（`otp_tool_e2e.py` 最后留下 JumpServer + Big Corp 两条），
> 跑完用工具重新整理成你需要的账号即可。

## 注意

- 设备使用 ESP32-S3 原生 USB（USB-Serial/JTAG），固件已把控制台切到该口，
  所以**同一个 COM 口既能烧录也能发命令**。日志也会出现在这里，属正常。
- 密钥在设备 NVS 里是明文（JSON 里存 Base32）。设备丢了等于账号泄露，敏感场景请开 NVS 加密。
- 设备屏幕没有中文字库：issuer/account 里的中文会显示成乱码，建议用英文命名
  （工具的列表里正常显示中文）。
