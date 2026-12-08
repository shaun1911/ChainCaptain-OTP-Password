/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include "ble_hid.h"

#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_hidd.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <hal/hal.h>
#include <host/ble_gap.h>
#include <host/ble_hs.h>
#include <host/ble_store.h>
#include <host/util/util.h>
#include <mooncake_log.h>
#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>

namespace ble_hid {

namespace {

constexpr char Tag[]         = "BLE-HID";
constexpr char ReplyPrefix[] = "#BLE ";

void startAdvertising();
constexpr std::size_t TypeQueueLength = 8;
constexpr std::uint32_t PressDelayMs    = 15;
constexpr std::uint32_t ReleaseDelayMs  = 20;

// Boot-keyboard report map: 8-byte input reports (modifiers, reserved, 6 key codes).
const std::uint8_t KeyboardReportMap[] = {
    0x05, 0x01,  // Usage Page (Generic Desktop)
    0x09, 0x06,  // Usage (Keyboard)
    0xA1, 0x01,  // Collection (Application)
    0x05, 0x07,  //   Usage Page (Key Codes)
    0x19, 0xE0,  //   Usage Minimum (224)
    0x29, 0xE7,  //   Usage Maximum (231)
    0x15, 0x00,  //   Logical Minimum (0)
    0x25, 0x01,  //   Logical Maximum (1)
    0x75, 0x01,  //   Report Size (1)
    0x95, 0x08,  //   Report Count (8)
    0x81, 0x02,  //   Input (Data, Variable, Absolute) - modifier bits
    0x95, 0x01,  //   Report Count (1)
    0x75, 0x08,  //   Report Size (8)
    0x81, 0x01,  //   Input (Constant) - reserved byte
    0x95, 0x05,  //   Report Count (5)
    0x75, 0x01,  //   Report Size (1)
    0x05, 0x08,  //   Usage Page (LEDs)
    0x19, 0x01,  //   Usage Minimum (1)
    0x29, 0x05,  //   Usage Maximum (5)
    0x91, 0x02,  //   Output (Data, Variable, Absolute) - LEDs
    0x95, 0x01,  //   Report Count (1)
    0x75, 0x03,  //   Report Size (3)
    0x91, 0x01,  //   Output (Constant) - padding
    0x95, 0x06,  //   Report Count (6)
    0x75, 0x08,  //   Report Size (8)
    0x15, 0x00,  //   Logical Minimum (0)
    0x25, 0x65,  //   Logical Maximum (101)
    0x05, 0x07,  //   Usage Page (Key Codes)
    0x19, 0x00,  //   Usage Minimum (0)
    0x29, 0x65,  //   Usage Maximum (101)
    0x81, 0x00,  //   Input (Data, Array) - the six key slots
    0xC0,        // End Collection
};

esp_hid_raw_report_map_t s_report_maps[] = {
    {const_cast<std::uint8_t*>(KeyboardReportMap), sizeof(KeyboardReportMap)},
};

esp_hidd_dev_t* s_dev      = nullptr;
QueueHandle_t s_type_queue = nullptr;
volatile bool s_typing     = false;
volatile bool s_connected  = false;
volatile bool s_advertising = false;
std::uint8_t s_own_addr_type;
std::atomic<bool> g_show_request{false};

// Pairing window: while active, the host that was connected when the window opened is
// kicked off every time it reconnects. Windows reconnects to bonded devices within a
// second or two, which would otherwise starve a second computer out of the single link.
constexpr std::uint32_t PairingWindowMs = 120000;
ble_addr_t s_blocked_peer              = {};
bool s_block_peer                      = false;
std::uint32_t s_pairing_until          = 0;
// Remembered on every connection: capturing it later (when the pairing window opens) is
// racy because the host may already have dropped the link.
ble_addr_t s_last_peer                 = {};
bool s_last_peer_valid                 = false;

// NimBLE does not report the connection handle through the esp_hid event, so listen to
// GAP directly. Probing ble_gap_conn_find(0..3) does not work: the handle is not
// guaranteed to start at 0 and it spams "connection not found" into the log.
struct ble_gap_event_listener s_gap_listener = {};
std::uint16_t s_conn_handle                  = BLE_HS_CONN_HANDLE_NONE;

// Connection storms: a host that keeps reconnecting because its stored bond is stale
// would otherwise loop forever at ~0.5 s per attempt.
constexpr int StormConnectLimit       = 4;
constexpr std::uint32_t StormWindowMs = 5000;
constexpr std::uint32_t StormPauseMs  = 10000;
std::uint32_t s_connect_times[StormConnectLimit] = {};
int s_connect_count                              = 0;
std::uint32_t s_pause_advertising_until          = 0;

void noteConnectionAttempt()
{
    const std::uint32_t now = GetHAL().millis();
    s_connect_times[s_connect_count % StormConnectLimit] = now;
    ++s_connect_count;

    if (s_connect_count < StormConnectLimit) {
        return;
    }
    const std::uint32_t oldest = s_connect_times[(s_connect_count - StormConnectLimit) % StormConnectLimit];
    if (now - oldest > StormWindowMs) {
        return;
    }

    // Give the host time to give up on its stale bond instead of hammering us. Stopping
    // the advertisement is the only thing that actually breaks the loop: merely refusing
    // to restart it leaves the current advertisement running.
    const bool already_paused = static_cast<std::int32_t>(now - s_pause_advertising_until) < 0;
    s_pause_advertising_until = now + StormPauseMs;
    if (!already_paused) {
        ble_gap_adv_stop();
        s_advertising = false;
        mclog::tagWarn(Tag, "connection storm, advertising paused for {} s (stale bond on the host?)",
                       static_cast<unsigned>(StormPauseMs / 1000));
    }
}

bool currentPeer(std::uint16_t handle, ble_addr_t& address)
{
    struct ble_gap_conn_desc desc = {};
    if (ble_gap_conn_find(handle, &desc) != 0) {
        return false;
    }
    // Prefer the identity address (stable across resets), fall back to the OTA one.
    address = desc.peer_id_addr.type != 0xFF ? desc.peer_id_addr : desc.peer_ota_addr;
    return true;
}

int gapListener(struct ble_gap_event* event, void* argument)
{
    (void)argument;
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status != 0) {
                break;
            }
            s_conn_handle = event->connect.conn_handle;
            noteConnectionAttempt();
            {
                ble_addr_t peer = {};
                if (currentPeer(s_conn_handle, peer)) {
                    s_last_peer       = peer;
                    s_last_peer_valid = true;
                    // Inside the pairing window, keep the displaced host out.
                    if (s_block_peer && static_cast<std::int32_t>(GetHAL().millis() - s_pairing_until) < 0 &&
                        ble_addr_cmp(&peer, &s_blocked_peer) == 0) {
                        mclog::tagWarn(Tag, "pairing window: rejecting the previous host");
                        ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                    } else if (s_block_peer) {
                        s_block_peer = false;  // a different host got in: window served its purpose
                    }
                }
            }
            break;
        case BLE_GAP_EVENT_DISCONNECT:
            s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
            break;
        default:
            break;
    }
    return 0;
}

void reply(const char* format, ...){
    std::printf("%s", ReplyPrefix);
    va_list arguments;
    va_start(arguments, format);
    std::vprintf(format, arguments);
    va_end(arguments);
    std::printf("\r\n");
    std::fflush(stdout);
}

// --- US layout key codes ---------------------------------------------------------

struct KeyStroke {
    std::uint8_t modifier = 0;
    std::uint8_t keycode  = 0;
};

bool mapCharacter(char character, KeyStroke& stroke)
{
    constexpr std::uint8_t LeftShift = 0x02;

    if (character >= 'a' && character <= 'z') {
        stroke = {0, static_cast<std::uint8_t>(0x04 + (character - 'a'))};
        return true;
    }
    if (character >= 'A' && character <= 'Z') {
        stroke = {LeftShift, static_cast<std::uint8_t>(0x04 + (character - 'A'))};
        return true;
    }
    if (character >= '1' && character <= '9') {
        stroke = {0, static_cast<std::uint8_t>(0x1e + (character - '1'))};
        return true;
    }
    if (character == '0') {
        stroke = {0, 0x27};
        return true;
    }

    switch (character) {
        case '\t': stroke = {0, 0x2b}; return true;
        case '\n':
        case '\r': stroke = {0, 0x28}; return true;
        case ' ': stroke = {0, 0x2c}; return true;
        case '!': stroke = {LeftShift, 0x1e}; return true;
        case '@': stroke = {LeftShift, 0x1f}; return true;
        case '#': stroke = {LeftShift, 0x20}; return true;
        case '$': stroke = {LeftShift, 0x21}; return true;
        case '%': stroke = {LeftShift, 0x22}; return true;
        case '^': stroke = {LeftShift, 0x23}; return true;
        case '&': stroke = {LeftShift, 0x24}; return true;
        case '*': stroke = {LeftShift, 0x25}; return true;
        case '(': stroke = {LeftShift, 0x26}; return true;
        case ')': stroke = {LeftShift, 0x27}; return true;
        case '-': stroke = {0, 0x2d}; return true;
        case '_': stroke = {LeftShift, 0x2d}; return true;
        case '=': stroke = {0, 0x2e}; return true;
        case '+': stroke = {LeftShift, 0x2e}; return true;
        case '[': stroke = {0, 0x2f}; return true;
        case '{': stroke = {LeftShift, 0x2f}; return true;
        case ']': stroke = {0, 0x30}; return true;
        case '}': stroke = {LeftShift, 0x30}; return true;
        case '\\': stroke = {0, 0x31}; return true;
        case '|': stroke = {LeftShift, 0x31}; return true;
        case ';': stroke = {0, 0x33}; return true;
        case ':': stroke = {LeftShift, 0x33}; return true;
        case '\'': stroke = {0, 0x34}; return true;
        case '"': stroke = {LeftShift, 0x34}; return true;
        case '`': stroke = {0, 0x35}; return true;
        case '~': stroke = {LeftShift, 0x35}; return true;
        case ',': stroke = {0, 0x36}; return true;
        case '<': stroke = {LeftShift, 0x36}; return true;
        case '.': stroke = {0, 0x37}; return true;
        case '>': stroke = {LeftShift, 0x37}; return true;
        case '/': stroke = {0, 0x38}; return true;
        case '?': stroke = {LeftShift, 0x38}; return true;
        default: return false;
    }
}

bool typeBlocking(const std::string& text)
{
    std::uint8_t report[8];
    std::uint8_t release[8] = {0};

    for (const char character : text) {
        KeyStroke stroke;
        if (!mapCharacter(character, stroke)) {
            mclog::tagError(Tag, "cannot type character 0x%02x", static_cast<unsigned>(character));
            return false;
        }
        std::memset(report, 0, sizeof(report));
        report[0] = stroke.modifier;
        report[2] = stroke.keycode;

        if (!s_dev || esp_hidd_dev_input_set(s_dev, 0, 0, report, sizeof(report)) != ESP_OK) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(PressDelayMs));
        if (esp_hidd_dev_input_set(s_dev, 0, 0, release, sizeof(release)) != ESP_OK) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(ReleaseDelayMs));
    }
    return true;
}

void typeTask(void*)
{
    char* text = nullptr;
    while (true) {
        if (xQueueReceive(s_type_queue, &text, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        s_typing = true;
        const bool typed = typeBlocking(std::string(text));
        s_typing = false;
        mclog::tagInfo(Tag, "typed {} bytes: {}", static_cast<unsigned>(std::strlen(text)), typed ? "ok" : "failed");
        std::free(text);
        text = nullptr;
    }
}

// esp_hid registers the Bluetooth Battery Service (0x180F) for HID devices. If nobody
// sets it, the host reads 0 % after connecting and Windows shows a "battery low" toast.
void publishBatteryLevel()
{
    if (s_dev == nullptr) {
        return;
    }
    int level = GetHAL().getBatteryLevel();
    if (level < 0) {
        level = 0;
    } else if (level > 100) {
        level = 100;
    }
    if (esp_hidd_dev_battery_set(s_dev, static_cast<std::uint8_t>(level)) == ESP_OK) {
        mclog::tagInfo(Tag, "battery level reported: {}%", level);
    } else {
        mclog::tagError(Tag, "failed to publish battery level");
    }
}

// Keeps the Battery Service fresh while connected and resumes advertising once a storm
// pause has elapsed.
void batteryTask(void*)
{
    int ticks = 0;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        ++ticks;
        if (s_connected && ticks % 60 == 0) {
            publishBatteryLevel();
        }
        if (!s_connected && !s_advertising &&
            static_cast<std::int32_t>(GetHAL().millis() - s_pause_advertising_until) >= 0) {
            startAdvertising();
        }
    }
}

void startAdvertising()
{
    // A host with a stale bond reconnects every few hundred milliseconds; pausing keeps
    // the connection state readable (and stops the on-screen status from flickering).
    if (static_cast<std::int32_t>(GetHAL().millis() - s_pause_advertising_until) < 0) {
        s_advertising = false;
        return;
    }

    ble_svc_gap_device_name_set("Chain Captain");

    ble_addr_t addr = {};
    if (ble_hs_id_infer_auto(0, &s_own_addr_type) != 0) {
        mclog::tagError(Tag, "cannot infer own address type");
        return;
    }
    (void)addr;

    const ble_uuid16_t hid_service = BLE_UUID16_INIT(0x1812);

    ble_hs_adv_fields fields = {};
    fields.flags             = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.appearance        = 0x03C1;  // HID Keyboard
    fields.appearance_is_present = 1;
    fields.uuids16           = &hid_service;
    fields.num_uuids16       = 1;
    fields.uuids16_is_complete = 1;
    // Without the name in the advertisement, Windows lists the device as "Unknown".
    fields.name                 = reinterpret_cast<const std::uint8_t*>("Chain Captain");
    fields.name_len             = std::strlen("Chain Captain");
    fields.name_is_complete     = 1;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        mclog::tagError(Tag, "adv fields failed rc={}", rc);
        return;
    }

    ble_gap_adv_params params = {};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(s_own_addr_type, nullptr, BLE_HS_FOREVER, &params, nullptr, nullptr);
    s_advertising = (rc == 0);
    mclog::tagInfo(Tag, "advertising as HID keyboard rc={}", rc);
}

void onSync()
{
    mclog::tagInfo(Tag, "nimble host synced");
    // Register after the host syncs: the listener needs a live host to deliver events.
    ble_gap_event_listener_register(&s_gap_listener, gapListener, nullptr);
    startAdvertising();
}

void onReset(int reason)
{
    mclog::tagError(Tag, "nimble host reset, reason={}", reason);
}

void hidEventHandler(void* handler_arg, esp_event_base_t base, std::int32_t id, void* event_data)
{
    (void)handler_arg;
    (void)base;
    const esp_hidd_event_t event = static_cast<esp_hidd_event_t>(id);
    const esp_hidd_event_data_t* data = static_cast<esp_hidd_event_data_t*>(event_data);

    switch (event) {
        case ESP_HIDD_START_EVENT:
            mclog::tagInfo(Tag, "HID device started");
            break;
        case ESP_HIDD_CONNECT_EVENT:
            s_connected   = true;
            s_advertising = false;  // the controller stops advertising while connected
            mclog::tagInfo(Tag, "host connected");
            // The host reads the Battery Service right after connecting; reporting 0 %
            // makes Windows pop "battery low", so publish the real level immediately.
            publishBatteryLevel();
            break;
        case ESP_HIDD_DISCONNECT_EVENT:
            s_connected = false;
            mclog::tagInfo(Tag, "host disconnected, advertising again");
            startAdvertising();
            break;        case ESP_HIDD_PROTOCOL_MODE_EVENT:
            mclog::tagInfo(Tag, "protocol mode %u", static_cast<unsigned>(data->protocol_mode.protocol_mode));
            break;
        case ESP_HIDD_CONTROL_EVENT:
            mclog::tagInfo(Tag, "control %u", static_cast<unsigned>(data->control.control));
            break;
        default:
            break;
    }
}

void hostTask(void*)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

}  // namespace

bool init()
{
    // Log the DMA-capable heap: the BT controller allocates from internal RAM and used
    // to starve M5GFX's SPI DMA queue, which crashed the first render.
    mclog::tagInfo(Tag, "heap before BLE: internal={} dma={}",
                   static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                   static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA)));

    nimble_port_init();

    // Just Works pairing with bonding: no display/keypad on this device, and HID hosts
    // require an encrypted link before they accept reports.
    ble_hs_cfg.reset_cb = onReset;
    ble_hs_cfg.sync_cb  = onSync;
    ble_hs_cfg.sm_io_cap        = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding       = 1;
    ble_hs_cfg.sm_mitm          = 0;
    ble_hs_cfg.sm_sc            = 1;
    ble_hs_cfg.sm_our_key_dist  = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    esp_hid_device_config_t config = {};
    config.vendor_id         = 0x02E5;  // Espressif; any value works for HID over GATT
    config.product_id        = 0x0001;
    config.version           = 0x0100;
    config.device_name       = "Chain Captain";
    config.manufacturer_name = "M5Stack";
    config.serial_number     = "CC-BLE-0001";
    config.report_maps       = s_report_maps;
    config.report_maps_len   = sizeof(s_report_maps) / sizeof(s_report_maps[0]);

    const esp_err_t result = esp_hidd_dev_init(&config, ESP_HID_TRANSPORT_BLE, hidEventHandler, &s_dev);
    if (result != ESP_OK) {
        mclog::tagError(Tag, "esp_hidd_dev_init failed: %d", static_cast<int>(result));
        return false;
    }

    s_type_queue = xQueueCreate(TypeQueueLength, sizeof(char*));
    if (s_type_queue == nullptr) {
        mclog::tagError(Tag, "queue allocation failed");
        return false;
    }
    xTaskCreate(typeTask, "ble_type", 4096, nullptr, 4, nullptr);

    nimble_port_freertos_init(hostTask);
    // Publish the real battery level before the host can read the Battery Service.
    publishBatteryLevel();
    // 6 KB: publishBatteryLevel() -> esp_hidd_dev_battery_set() -> NimBLE notify is deep.
    // 3 KB overflowed after ~60 s (when the periodic publish fired) and rebooted the board.
    xTaskCreate(batteryTask, "ble_batt", 6144, nullptr, 2, nullptr);
    mclog::tagInfo(Tag, "BLE HID keyboard initialising");
    mclog::tagInfo(Tag, "heap after BLE: internal={} dma={}",
                   static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                   static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA)));
    return true;
}

bool isConnected()
{
    return s_connected;
}

bool typeAsync(const std::string& text, std::string& error)
{
    if (text.empty()) {
        error = "nothing to type";
        return false;
    }
    if (!s_connected) {
        error = "no BLE host connected";
        return false;
    }
    for (const char character : text) {
        KeyStroke stroke;
        if (!mapCharacter(character, stroke)) {
            error = "unsupported character";
            return false;
        }
    }

    char* copy = static_cast<char*>(std::malloc(text.size() + 1));
    if (copy == nullptr) {
        error = "out of memory";
        return false;
    }
    std::memcpy(copy, text.c_str(), text.size() + 1);
    if (xQueueSend(s_type_queue, &copy, pdMS_TO_TICKS(50)) != pdTRUE) {
        std::free(copy);
        error = "typing queue full";
        return false;
    }
    return true;
}

bool isTyping()
{
    return s_typing || (s_type_queue != nullptr && uxQueueMessagesWaiting(s_type_queue) > 0);
}

Status status()
{
    Status result;
    result.connected   = s_connected;
    result.advertising = s_advertising;
    result.typing      = isTyping();
    result.battery     = GetHAL().getBatteryLevel();
    ble_store_util_count(BLE_STORE_OBJ_TYPE_PEER_SEC, &result.bonds);
    return result;
}

bool beginAdvertising()
{
    startAdvertising();
    return s_advertising;
}

bool endAdvertising()
{
    ble_gap_adv_stop();
    s_advertising = false;
    return true;
}

bool forgetBonds()
{
    // Same sequence as the console "BLE CLEAR": stop, drop the store, advertise again.
    ble_gap_adv_stop();
    s_connected   = false;
    s_advertising = false;
    const bool cleared = ble_store_clear() == 0;
    vTaskDelay(pdMS_TO_TICKS(200));
    startAdvertising();
    return cleared;
}

bool enterPairingMode()
{
    // Only one BLE link is supported. While it exists the controller does not advertise,
    // so other computers cannot discover the keyboard at all. We remember the current
    // host, open a window and kick it off every time it tries to reconnect, so a second
    // computer has a chance to pair. Bonds are kept: the old host keeps working later.
    if (s_connected || s_last_peer_valid) {
        ble_addr_t peer = {};
        if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE && currentPeer(s_conn_handle, peer)) {
            s_blocked_peer = peer;
            s_block_peer   = true;
        } else if (s_last_peer_valid) {
            s_blocked_peer = s_last_peer;
            s_block_peer   = true;
        } else {
            s_block_peer = false;
        }
        if (s_connected) {
            ble_gap_terminate(s_conn_handle == BLE_HS_CONN_HANDLE_NONE ? 0 : s_conn_handle,
                              BLE_ERR_REM_USER_CONN_TERM);
            for (int waited = 0; waited < 40 && s_connected; ++waited) {
                vTaskDelay(pdMS_TO_TICKS(50));
            }
        }
        s_connected = false;
    } else {
        s_block_peer = false;
    }

    s_pairing_until = GetHAL().millis() + PairingWindowMs;
    startAdvertising();
    mclog::tagInfo(Tag, "pairing window open for {} s (block_peer={})", static_cast<unsigned>(PairingWindowMs / 1000),
                   s_block_peer ? 1 : 0);
    return s_advertising;
}

bool handleConsoleCommand(const std::vector<std::string>& tokens)
{
    if (tokens.empty()) {
        return false;
    }

    auto upper = [](std::string value) {
        for (char& character : value) {
            character = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
        }
        return value;
    };

    const std::string head = upper(tokens[0]);
    if (head != "BLE" && head != "KBD") {
        return false;
    }

    const std::string command = tokens.size() > 1 ? upper(tokens[1]) : std::string("STATUS");

    if (command == "STATUS") {
        int bonds = 0;
        ble_store_util_count(BLE_STORE_OBJ_TYPE_PEER_SEC, &bonds);
        reply("OK STATUS connected=%d typing=%d adv=%d bonds=%d batt=%d", isConnected() ? 1 : 0,
              isTyping() ? 1 : 0, s_advertising ? 1 : 0, bonds, GetHAL().getBatteryLevel());
        return true;
    }
    if (command == "CLEAR") {
        // Drop every bond: the host forgets the keyboard, and it advertises again so a
        // different machine can pair. Useful when Windows keeps a stale pairing.
        ble_gap_adv_stop();
        s_connected   = false;
        s_advertising = false;
        const int cleared = ble_store_clear();
        // The controller needs a moment after the store reset before it accepts a new
        // advertising enable, otherwise LE Set Advertising Enable fails with 0x0C.
        vTaskDelay(pdMS_TO_TICKS(200));
        startAdvertising();
        reply("OK CLEAR bonds=%s adv=%d", cleared == 0 ? "cleared" : "failed", s_advertising ? 1 : 0);
        return true;
    }
    if (command == "PAIR") {
        const bool advertising = enterPairingMode();
        reply("OK PAIR adv=%d bonds=0", advertising ? 1 : 0);
        return true;
    }
    if (command == "SHOW") {
        g_show_request.store(true);
        reply("OK SHOW");
        return true;
    }
    if (command == "STOP") {
        ble_gap_adv_stop();
        s_advertising = false;
        reply("OK STOP adv=0");
        return true;
    }
    if (command == "START") {
        if (s_connected) {
            reply("ERR START already connected");
            return true;
        }
        startAdvertising();
        reply("OK START adv=%d", s_advertising ? 1 : 0);
        return true;
    }
    if (command == "TYPE") {
        std::string text;
        for (std::size_t index = 2; index < tokens.size(); ++index) {
            if (!text.empty()) {
                text.push_back(' ');
            }
            text += tokens[index];
        }
        std::string error;
        if (!typeAsync(text, error)) {
            reply("ERR TYPE %s", error.c_str());
            return true;
        }
        reply("OK TYPE queued=%u", static_cast<unsigned>(text.size()));
        return true;
    }
    reply("ERR UNKNOWN %s (try: BLE STATUS | BLE START | BLE STOP | BLE CLEAR | KBD TYPE <text>)", command.c_str());
    return true;
}

bool consumeShowRequest()
{
    return g_show_request.exchange(false);
}

}  // namespace ble_hid
