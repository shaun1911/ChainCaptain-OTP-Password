# ESP32 蓝牙（BLE）开发经验

> 来自 Chain Captain（ESP32-S3 + ESP-IDF 5.5.5）上实现 **BLE HID 键盘**的全过程。
> 不绑定具体产品，凡是"让 ESP32 当 BLE 外设、被电脑识别并输入内容"的项目都能直接套用。
> 记录的重点是**踩过的坑**：每条都写清症状、根因、修法和验证方式。

---

## 0. 先做决策：用 BLE 还是 USB？

| 场景 | 结论 |
|---|---|
| 设备要当键盘/鼠标，且 USB 口还要留着刷机、看日志 | **BLE HID**。USB-Serial/JTAG 与 USB-OTG 共用 D+/D-，同时只能一个工作；换成 USB HID 会把控制台顶掉 |
| 必须能在 BIOS / UEFI / BitLocker 预启动 PIN 里输入 | **只能用 USB HID**。蓝牙栈要等操作系统起来，这是物理边界，不是实现问题 |
| 需要低延迟、稳定、不配对 | USB HID；BLE 的配对、单连接、射频共存都要接受 |
| 只有经典蓝牙（BR/EDR）的老主机 | ESP32-S3 **不支持**经典蓝牙，只有 BLE |

---

## 1. 组件与配置

ESP-IDF 自带 `esp_hid` 组件，它把 HID over GATT 的 GATT 数据库、报告收发、配对事件都封好了，
我们只需要：初始化 NimBLE → 注册 HID 设备 → 广播 → 发报告。

`sdkconfig.defaults` 必须打开这些（缺一个就会以很难懂的方式失败）：

```ini
CONFIG_BT_ENABLED=y
CONFIG_BT_NIMBLE_ENABLED=y
CONFIG_BT_NIMBLE_ROLE_PERIPHERAL=y
CONFIG_BT_NIMBLE_HID_SERVICE=y      # ← 少了它 nimble_hidd.c 整个被编译掉
CONFIG_BT_NIMBLE_SECURITY_ENABLE=y
CONFIG_BT_NIMBLE_SM_SC=y
CONFIG_BT_NIMBLE_NVS_PERSIST=y      # 绑定信息存 NVS，重启后自动重连

# 内存：BT 控制器抢 DMA 可用内部 RAM，屏幕/摄像头这类外设会被饿死
CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y   # NimBLE 主机缓冲走 PSRAM
CONFIG_BT_CTRL_BLE_MAX_ACT=3                 # 太小会 0x207，见 3.3
CONFIG_BT_CTRL_BLE_STATIC_ACL_TX_BUF_NB=0
CONFIG_BT_NIMBLE_MAX_CONNECTIONS=1           # 做键盘就 1，省内存也好理解
CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU=64
```

`main/CMakeLists.txt` 里加 `bt` 和 `esp_hid`：

```cmake
idf_component_register(SRCS ... REQUIRES ArduinoJson bt esp_hid mbedtls ...)
```

---

## 2. 最小可用骨架

顺序很关键：**先 `nimble_port_init()`，再 `esp_hidd_dev_init()` 建 GATT，最后才跑主机任务**。

```cpp
static esp_hidd_dev_t *s_dev = nullptr;
static std::uint8_t s_own_addr_type;
static struct ble_gap_event_listener s_gap_listener = {};
static std::uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;

// 标准 Boot Keyboard 报告描述符：8 字节输入报告（修饰键、保留、6 个键码）
static const std::uint8_t ReportMap[] = {
    0x05,0x01, 0x09,0x06, 0xA1,0x01, 0x05,0x07, 0x19,0xE0, 0x29,0xE7,
    0x15,0x00, 0x25,0x01, 0x75,0x01, 0x95,0x08, 0x81,0x02,
    0x95,0x01, 0x75,0x08, 0x81,0x01,
    0x95,0x05, 0x75,0x01, 0x05,0x08, 0x19,0x01, 0x29,0x05, 0x91,0x02,
    0x95,0x01, 0x75,0x03, 0x91,0x01,
    0x95,0x06, 0x75,0x08, 0x15,0x00, 0x25,0x65, 0x05,0x07, 0x19,0x00, 0x29,0x65, 0x81,0x00,
    0xC0,
};
static esp_hid_raw_report_map_t s_report_maps[] = {
    { const_cast<std::uint8_t*>(ReportMap), sizeof(ReportMap) },
};

static void startAdvertising()
{
    ble_svc_gap_device_name_set("My Keyboard");

    ble_hs_id_infer_auto(0, &s_own_addr_type);
    const ble_uuid16_t hid_service = BLE_UUID16_INIT(0x1812);

    ble_hs_adv_fields fields = {};
    fields.flags               = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.appearance          = 0x03C1;            // HID Keyboard
    fields.appearance_is_present = 1;
    fields.uuids16             = &hid_service;      // 注意是数组首地址，不是指针数组
    fields.num_uuids16         = 1;
    fields.uuids16_is_complete = 1;
    fields.name                = (const std::uint8_t*)"My Keyboard";  // 不填 Windows 显示"未知设备"
    fields.name_len            = 11;
    fields.name_is_complete    = 1;
    ble_gap_adv_set_fields(&fields);

    ble_gap_adv_params params = {};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    ble_gap_adv_start(s_own_addr_type, nullptr, BLE_HS_FOREVER, &params, nullptr, nullptr);
}

int gapListener(struct ble_gap_event *event, void *arg);

static void onSync()
{
    ble_gap_event_listener_register(&s_gap_listener, gapListener, nullptr);
    startAdvertising();
}

bool ble_init()
{
    nimble_port_init();

    ble_hs_cfg.reset_cb = [](int r) { ESP_LOGE("BLE", "host reset %d", r); };
    ble_hs_cfg.sync_cb  = onSync;

    // Just Works + 绑定：没有屏幕键盘的 HID 设备只能这样，主机要求加密链路才收报告
    ble_hs_cfg.sm_io_cap         = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding        = 1;
    ble_hs_cfg.sm_mitm           = 0;
    ble_hs_cfg.sm_sc             = 1;
    ble_hs_cfg.sm_our_key_dist   = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    esp_hid_device_config_t config = {};
    config.vendor_id         = 0x02E5;
    config.product_id        = 0x0001;
    config.version           = 0x0100;
    config.device_name       = "My Keyboard";
    config.manufacturer_name = "Acme";
    config.serial_number     = "KB-001";
    config.report_maps       = s_report_maps;
    config.report_maps_len   = 1;

    if (esp_hidd_dev_init(&config, ESP_HID_TRANSPORT_BLE, hidEventHandler, &s_dev) != ESP_OK) {
        return false;
    }

    // 电池服务：不设值 Windows 会提示"电量不足"，见 3.2
    esp_hidd_dev_battery_set(s_dev, batteryPercent());

    nimble_port_freertos_init(hostTask);   // hostTask 里 nimble_port_run()
    return true;
}
```

发一个按键（按下 → 释放，各 15–25ms）：

```cpp
std::uint8_t report[8]  = {0};    // [0]=修饰键, [1]=保留, [2..7]=键码
std::uint8_t release[8] = {0};

report[0] = shift ? 0x02 : 0x00;
report[2] = keycode;              // 'a' = 0x04 … 'z' = 0x1D
esp_hidd_dev_input_set(s_dev, 0, 0, report, sizeof(report));
vTaskDelay(pdMS_TO_TICKS(15));
esp_hidd_dev_input_set(s_dev, 0, 0, release, sizeof(release));
vTaskDelay(pdMS_TO_TICKS(20));
```

> 注意：`esp_hidd_dev_input_set` 只是"发出去"。主机是否真的写进输入框，只有在真实焦点窗口里才能验证。

---

## 3. 踩过的坑（按症状查）

### 3.1 链接期 `undefined reference to esp_ble_hidd_dev_init`

**症状**：`esp_hid` 编译通过，链接报找不到 `esp_ble_hidd_dev_init`；
`build/.../nimble_hidd.c.obj` 只有 3KB（基本是空的）。

**根因**：`components/esp_hid/src/nimble_hidd.c` 整个文件被
`#if CONFIG_BT_NIMBLE_HID_SERVICE` 包着，这个 NimBLE 选项没开 → 文件编译成空壳。

**修法**：`CONFIG_BT_NIMBLE_HID_SERVICE=y`。  
**排查口诀**：链接缺符号 + 目标文件异常小 = 先看那个 .c 的最外层 `#if`。

### 3.2 电脑提示"电量不足"（明明满电）

**症状**：配对上就弹低电量；Windows 蓝牙设备里显示 0%。

**根因**：`esp_hid` 会自动为 HID 设备注册 **Bluetooth Battery Service（BAS, 0x180F）**，
但电量值需要应用自己填，默认 0%。主机连上就读 0%。

**修法**：初始化后设一次，并且**连接事件里再设一次**（主机连上立刻读）：

```cpp
esp_hidd_dev_battery_set(s_dev, level);   // 0..100
```

电量通常按电压估：`(mv - 3300) * 100 / (4200 - 3300)`；插着 USB 充电时读数偏高，属于正常。

### 3.3 广播启动失败，HCI `0x207 BLE_ERR_MEM_CAPACITY`

**症状**：日志 `GAP procedure initiated: advertise` 之后紧跟
`ogf=0x08, ocf=0x000a, hci_err=0x207 : BLE_ERR_MEM_CAPACITY`，设备不广播。

**根因**：`CONFIG_BT_CTRL_BLE_MAX_ACT` 太小。广播实例本身也算一个 activity，设成 1 就没余量。

**修法**：设 3（或更高）。这条错误码的含义就是"控制器没有空余 activity/buffer"，不是真的内存不足。

### 3.4 加蓝牙后屏幕首帧崩溃（`addDMAQueue` 空指针）

**症状**：`Guru Meditation Error ... StoreProhibited`，`addr2line` 指到
`lgfx::v1::Bus_SPI::addDMAQueue`（或任何依赖 DMA 缓冲的外设），调用栈来自第一次渲染。

**根因**：BT 控制器从**内部 DMA-capable RAM** 分配一大块缓冲。屏幕每帧都要 DMA 内存，
拿不到就拿到空指针（M5GFX 之类库不一定判空）。此时总空闲堆可能还有很多，但**DMA 那部分**已经没了。

**修法**（三件事一起做）：

1. **把 BLE 初始化挪到首帧渲染之后**（UI 第一帧跑完再 init BLE）
2. `CONFIG_BT_NIMBLE_MEM_ALLOC_MODE_EXTERNAL=y`（主机缓冲走 PSRAM）
3. 收紧控制器：`MAX_CONNECTIONS=1`、`BT_CTRL_BLE_STATIC_ACL_TX_BUF_NB=0`、MTU 64

**度量方法**（别猜，打印出来）：

```cpp
heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
heap_caps_get_free_size(MALLOC_CAP_DMA);
```

实测：82KB/74KB → 36KB/28KB（内部/DMA），屏幕恢复正常。

### 3.5 电脑搜不到设备

三个层次，按顺序查：

| 检查 | 方法 |
|---|---|
| 设备在广播吗 | 应用日志 `advertising ... rc=0`；主机侧用 bleak/`bluetoothctl` 扫，看有没有 HID 服务 `0x1812` |
| 广告包里有没有名字 | 没有 `fields.name` 时 Windows 列表显示"未知设备"，容易以为没扫到 |
| **设备是不是已经连着别人** | BLE 外设**连着的时候控制器不再广播**——第二台主机连"看到"都做不到。这是最常见的"搜不到" |

### 3.6 单连接导致的"换主机"难题

**问题**：`MAX_CONNECTIONS=1`，设备连着 A 电脑时，B 电脑永远搜不到；而且 A 会不停自动重连。

**可靠做法（配对窗口）**：

1. 记住当前连接的对端地址（在 GAP `CONNECT` 事件里取）
2. 断开当前链路
3. 开一个 N 秒窗口，期间该地址每次重连都被 `ble_gap_terminate()` 踢掉
4. 窗口内让新主机完成配对；窗口结束后旧绑定仍然可用

代码骨架：

```cpp
case BLE_GAP_EVENT_CONNECT:
    s_conn_handle = event->connect.conn_handle;
    if (currentPeer(s_conn_handle, peer)) {
        s_last_peer = peer; s_last_peer_valid = true;
        if (s_block_peer && inPairingWindow() && ble_addr_cmp(&peer, &s_blocked_peer) == 0) {
            ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        }
    }
    break;
```

如果旧主机就在旁边反复抢，最省事的还是**先把它蓝牙关掉**再配对。

### 3.7 连接状态每秒跳好几次（陈旧绑定循环）

**症状**：`connected` / `advertising` 每秒切换多次，连接只活 50–60ms：

```
host connected
battery level reported: 91%
host disconnected, advertising again     ← 55ms 后就断了
```

**根因**：设备端绑定被清（`bonds=0`），但主机还存着旧 LTK。主机连上要求加密，
设备没有密钥 → 拒绝 → 主机断开重试 → 无限循环。

**修法**：

- 根治：主机侧"删除设备"后重新配对；或设备端重新执行配对流程。配对成功后设备侧 `bonds` 应为 1
- 固件缓解：**连接风暴熔断**——5 秒内连接 ≥4 次就 `ble_gap_adv_stop()` 暂停 10 秒

> 只做"拒绝重新开始广播"没用，因为**当时已经在广播**，必须真的 `ble_gap_adv_stop()`。

### 3.8 定时/窗口判断永远不生效（uint32 比较陷阱）

**症状**：`if (now < deadline)` 形式的逻辑静默失效，配对窗口、超时熔断全都不起作用。

**根因**：`millis()` 返回 `uint32_t`，`now - deadline` 在 `deadline > now` 时下溢成大正数，
再转 `int64_t` 仍是正数 → 判断恒为假。

**修法**：用**有符号 32 位**差值判断：

```cpp
static bool before(std::uint32_t now, std::uint32_t deadline)
{
    return static_cast<std::int32_t>(now - deadline) < 0;
}
```

### 3.9 拿不到连接句柄，日志刷 `GAP conn_find: connection not found`

**症状**：`ble_gap_conn_find(0, &desc)` 一直失败，日志被刷满；断开/踢人逻辑不可靠。

**根因**：`esp_hid` 的连接事件里**没有暴露 conn_handle**；连接句柄也不保证从 0 开始。

**修法**：自己注册 `ble_gap_event_listener`，在 `BLE_GAP_EVENT_CONNECT` / `DISCONNECT`
里保存 `event->connect.conn_handle`，后续 terminate/查询都用它。

### 3.10 设备每隔约 60 秒重启一次（任务栈溢出）

**症状**：稳定连接下，每隔一段时间（实测正好 60 秒）重启一次：

```
***ERROR*** A stack overflow in task ble_batt has been detected.
Backtrace: 0x40385aed:0x3fcc3c80 ...
Rebooting...
rst:0xc (RTC_SW_CPU_RST)
```

**根因**：自己起的后台任务栈给小了。这个任务只是"定时上报电量"，看着轻量，但调用链是

```
publishBatteryLevel() → esp_hidd_dev_battery_set() → ble_svc_bas_battery_level_set()
                      → ble_gatts_notify_custom() → NimBLE 主机内部
```

NimBLE 的 notify 路径比肉眼估计深得多，**3 KB 会溢出**。只有周期任务真正跑到那一步时才炸，
所以表现为"隔一分钟重启一次"，很容易误判成蓝牙射频或电源问题。

**修法**：凡是会调用 `esp_hidd_*` / NimBLE API 的自建任务，栈给 **≥6 KB**：

```cpp
xTaskCreate(batteryTask, "ble_batt", 6144, nullptr, 2, nullptr);   // 不是 3072
```

**排查口诀**：重启周期 ≈ 某个定时任务的周期时，先怀疑那个任务的栈，而不是射频。
`esp_hs`/NimBLE 相关任务（host、notify、配对回调）一律按 6–8 KB 预留。

### 3.11 其它小坑

| 症状 | 原因 / 修法 |
|---|---|
| 设备名在主机里变成"未知设备" | 广告包里没带 `fields.name`；或只在 GAP device name 里设了 |
| 断开后再也搜不到 | 忘了在 `DISCONNECT` 事件里重新 `ble_gap_adv_start()`（控制器连上时会自动停广播） |
| 报告发出去但没反应 | 链路没加密。HID 主机要求加密后才接受报告——确认 `sm_bonding=1` 且主机已完成配对 |
| 某些字符打不出来 | 键位表是 **US 布局**；AZERTY/德语等布局的数字行需要 Shift，会打出别的符号 |
| 打字丢字符 | 按下/释放之间间隔太短（<10ms）；用 15–25ms，并在字符串之间不要连续压同一个键 |
| 日志格式乱码 | IDF 的 `ESP_LOGx` 用 `%d`；如果项目里有 mclog 之类 fmt 风格封装，要用 `{}`，两者不能混 |
| 编译报 `std::atomic` 未定义 | 少 `#include <atomic>`；同样 `std::string` 要 `<string>`、`uint32_t` 要 `<cstdint>` |
| 定时任务跑一会儿就重启 | 任务栈太小，见 3.10 |

---

## 4. 调试手段（这次真正救命的几个）

1. **保住串口控制台**：BLE 不动 USB，所以 `idf.py monitor` 一直可用——能在真实运行中打日志、发命令。
   这是选 BLE 而不是 USB HID 的最大收益。
2. **用 PC 侧扫一遍**（验证真的在广播、真的带 HID 服务）：

   ```python
   # pip install bleak
   import asyncio
   from bleak import BleakScanner
   HID = "00001812-0000-1000-8000-00805f9b34fb"
   async def main():
       dev = await BleakScanner.find_device_by_filter(
           lambda d, adv: HID in [s.lower() for s in (adv.service_uuids or [])], timeout=10)
       print(dev)
   asyncio.run(main())
   ```

3. **状态自检命令**：串口上暴露 `状态查询`（连接/广播/绑定数/电量）比看日志快得多：

   ```
   #BLE OK STATUS connected=1 typing=0 adv=0 bonds=1 batt=91
   ```

4. **关键日志点**（缺一个就很难定位）：
   - host synced / advertising rc=
   - host connected / disconnected
   - battery level reported=
   - 熔断 / 拒绝对端 / 配对窗口开启

---

## 5. 新项目检查清单

- [ ] `CONFIG_BT_NIMBLE_HID_SERVICE=y`（以及其他 1 节的配置）
- [ ] `REQUIRES bt esp_hid`
- [ ] BLE 初始化放在**屏幕/摄像头等 DMA 外设首帧之后**
- [ ] 量过 `MALLOC_CAP_DMA` 余量（>20KB 才安心）
- [ ] 广告包带 `appearance` + `0x1812` + `name`
- [ ] 配对用 Just Works + bonding；连接后从 BAS 上报真实电量
- [ ] `DISCONNECT` 里重新广播
- [ ] 时间比较统一用 `int32_t` 差值
- [ ] 连接句柄来自 GAP 监听器，不要猜 0
- [ ] 准备"配对窗口/换主机"和"连接风暴熔断"两套逻辑
- [ ] 凡是会调 `esp_hidd_*` / NimBLE 的自建任务，栈 **≥6 KB**（见 3.10，3 KB 会周期性重启）
- [ ] 用户文档里写清：**无法在 BIOS/BitLocker 预启动阶段输入**、**单连接**、**US 布局**

---

## 6. 术语速查

| 名词 | 含义 |
|---|---|
| GATT / GAP | 属性表（服务+特征）/ 连接与广播流程 |
| 0x1812 | HID over GATT 服务 UUID |
| 0x180F | Battery Service UUID（电量） |
| 0x2A4D | HID Report 特征（报告收发走它） |
| Report Map | 描述"这 8 个字节各是什么"的描述符 |
| BAS | Battery Service（电量服务） |
| HCI `0x207` | 控制器报"容量不足"（activity/buffer 用尽） |
| 绑定 / bonding | 双方持久保存密钥，之后可自动重连并加密 |
| Just Works | 无显示无键盘设备的配对方式，无 MITM 保护 |
