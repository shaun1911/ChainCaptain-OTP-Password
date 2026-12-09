/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include "pwd_store.h"

#include "../blehid/ble_hid.h"

#include <ArduinoJson.h>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <nvs.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mbedtls/sha256.h>
#include <mooncake_log.h>
#include <nvs_flash.h>

namespace pwd {

namespace {

constexpr char Namespace[]  = "pwd";
constexpr char KeyDatabase[] = "db";
constexpr char ReplyPrefix[] = "#PWD ";

std::atomic<bool> g_show_request{false};
std::atomic<bool> g_unlocked{false};
// Unlocking while no host is connected is legitimate (the link may come up later), so
// only a transition from connected to disconnected re-locks the vault.
bool g_link_was_up = false;
std::atomic<std::uint32_t> g_last_activity{0};
std::string g_pin_salt;   // hex, 8 random bytes
std::string g_pin_hash;   // hex sha256(salt || pin)
int g_pin_failures = 0;
std::uint32_t g_pin_blocked_until = 0;

void autoLockTask(void*);
void loadPinLocked();

std::mutex g_mutex;
std::vector<Entry> g_entries;
std::size_t g_selected = 0;

void reply(const char* format, ...)
{
    std::printf("%s", ReplyPrefix);
    va_list arguments;
    va_start(arguments, format);
    std::vprintf(format, arguments);
    va_end(arguments);
    std::printf("\r\n");
    std::fflush(stdout);
}

std::string urlDecode(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t index = 0; index < text.size(); ++index) {
        const char character = text[index];
        if (character == '+') {
            out.push_back(' ');
            continue;
        }
        if (character == '%' && index + 2 < text.size()) {
            const auto hex = [](char value) -> int {
                if (value >= '0' && value <= '9') return value - '0';
                if (value >= 'a' && value <= 'f') return value - 'a' + 10;
                if (value >= 'A' && value <= 'F') return value - 'A' + 10;
                return -1;
            };
            const int high = hex(text[index + 1]);
            const int low  = hex(text[index + 2]);
            if (high >= 0 && low >= 0) {
                out.push_back(static_cast<char>((high << 4) | low));
                index += 2;
                continue;
            }
        }
        out.push_back(character);
    }
    return out;
}

std::string urlEncode(const std::string& text)
{
    static const char* Hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size());
    for (const unsigned char character : text) {
        const bool unreserved = (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') ||
                                (character >= '0' && character <= '9') || character == '-' || character == '_' ||
                                character == '.' || character == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(character));
            continue;
        }
        out.push_back('%');
        out.push_back(Hex[(character >> 4) & 0x0f]);
        out.push_back(Hex[character & 0x0f]);
    }
    return out;
}

std::string toUpper(std::string value)
{
    for (char& character : value) {
        character = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
    }
    return value;
}

bool nvsReady()
{
    static bool initialized = false;
    static esp_err_t result  = ESP_FAIL;
    if (!initialized) {
        result = nvs_flash_init();
        if (result == ESP_ERR_NVS_NO_FREE_PAGES || result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
            nvs_flash_erase();
            result = nvs_flash_init();
        }
        initialized = true;
    }
    return result == ESP_OK;
}

// Must be called with g_mutex held.
void persistLocked()
{
    if (!nvsReady()) {
        return;
    }
    nvs_handle_t handle = 0;
    if (nvs_open(Namespace, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }

    JsonDocument document;
    document["v"]   = 1;
    document["sel"] = static_cast<std::uint32_t>(g_selected);
    JsonArray items = document["items"].to<JsonArray>();
    for (const Entry& entry : g_entries) {
        JsonObject item = items.add<JsonObject>();
        item["n"] = entry.name;
        item["u"] = entry.username;
        item["p"] = entry.password;
        item["m"] = entry.login_mode ? 1 : 0;
    }

    std::string serialized;
    serializeJson(document, serialized);
    if (nvs_set_str(handle, KeyDatabase, serialized.c_str()) != ESP_OK) {
        nvs_close(handle);
        return;
    }
    nvs_commit(handle);
    nvs_close(handle);
}

void loadLocked()
{
    g_entries.clear();
    g_selected = 0;
    if (!nvsReady()) {
        return;
    }

    nvs_handle_t handle = 0;
    if (nvs_open(Namespace, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }

    std::size_t size = 0;
    if (nvs_get_str(handle, KeyDatabase, nullptr, &size) == ESP_OK && size > 1) {
        std::string buffer(size, '\0');
        std::size_t read = size;
        if (nvs_get_str(handle, KeyDatabase, buffer.data(), &read) == ESP_OK) {
            JsonDocument document;
            if (deserializeJson(document, buffer.c_str()) == DeserializationError::Ok) {
                for (JsonVariant item : document["items"].as<JsonArray>()) {
                    Entry entry;
                    entry.name       = std::string(item["n"] | "");
                    entry.username   = std::string(item["u"] | "");
                    entry.password   = std::string(item["p"] | "");
                    entry.login_mode = (item["m"] | 1) != 0;
                    g_entries.push_back(std::move(entry));
                    if (g_entries.size() >= MaxEntries) {
                        break;
                    }
                }
                g_selected = static_cast<std::size_t>(document["sel"] | 0);
                if (g_selected >= g_entries.size()) {
                    g_selected = 0;
                }
            }
        }
    }
    nvs_close(handle);
}

}  // namespace

void init()
{
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        loadLocked();
        loadPinLocked();
    }
    g_unlocked.store(false);  // always start locked
    xTaskCreate(autoLockTask, "pwd_lock", 3072, nullptr, 2, nullptr);
}

std::vector<Entry> list()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_entries;
}

std::size_t count()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_entries.size();
}

std::size_t selected()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_selected;
}

bool add(const Entry& entry, std::string& error, std::size_t& added_index)
{
    if (entry.name.empty()) {
        error = "name is required";
        return false;
    }
    if (entry.password.empty()) {
        error = "password is required";
        return false;
    }

    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_entries.size() >= MaxEntries) {
        error = "vault is full (max 16)";
        return false;
    }
    g_entries.push_back(entry);
    added_index = g_entries.size() - 1;
    if (g_entries.size() == 1) {
        g_selected = 0;
    }
    persistLocked();
    return true;
}

bool remove(std::size_t index, std::string& error)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (index >= g_entries.size()) {
        error = "index out of range";
        return false;
    }
    g_entries.erase(g_entries.begin() + static_cast<std::ptrdiff_t>(index));
    if (g_entries.empty()) {
        g_selected = 0;
    } else if (g_selected >= g_entries.size()) {
        g_selected = g_entries.size() - 1;
    } else if (index < g_selected) {
        --g_selected;
    }
    persistLocked();
    return true;
}

bool select(std::size_t index, std::string& error)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (index >= g_entries.size()) {
        error = "index out of range";
        return false;
    }
    g_selected = index;
    persistLocked();
    return true;
}

bool clear()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_entries.clear();
    g_selected = 0;
    persistLocked();
    return true;
}

bool buildTypingText(std::size_t index, std::string& text, std::string& error)
{
    if (g_unlocked.load() == false) {
        error = "vault locked - unlock in the desktop tool";
        return false;
    }

    std::lock_guard<std::mutex> lock(g_mutex);
    g_last_activity.store(static_cast<std::uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS));
    if (index >= g_entries.size()) {
        error = "index out of range";
        return false;
    }

    const Entry& entry = g_entries[index];
    if (entry.password.empty()) {
        error = "entry has no password";
        return false;
    }

    text = entry.login_mode && !entry.username.empty() ? entry.username + "\t" + entry.password + "\n"
                                                       : entry.password;
    return true;
}

namespace {

std::string hexOf(const std::uint8_t* bytes, std::size_t length)
{
    static const char* Hex = "0123456789abcdef";
    std::string out;
    out.reserve(length * 2);
    for (std::size_t index = 0; index < length; ++index) {
        out.push_back(Hex[(bytes[index] >> 4) & 0x0f]);
        out.push_back(Hex[bytes[index] & 0x0f]);
    }
    return out;
}

std::string hashPin(const std::string& salt, const std::string& pin)
{
    std::uint8_t digest[32] = {};
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);
    mbedtls_sha256_starts(&context, 0);
    mbedtls_sha256_update(&context, reinterpret_cast<const std::uint8_t*>(salt.data()), salt.size());
    mbedtls_sha256_update(&context, reinterpret_cast<const std::uint8_t*>(pin.data()), pin.size());
    mbedtls_sha256_finish(&context, digest);
    mbedtls_sha256_free(&context);
    return hexOf(digest, sizeof(digest));
}

std::uint32_t nowMs()
{
    return static_cast<std::uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

void persistPinLocked()
{
    if (!nvsReady()) {
        return;
    }
    nvs_handle_t handle = 0;
    if (nvs_open(Namespace, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    nvs_set_str(handle, "pin_salt", g_pin_salt.c_str());
    nvs_set_str(handle, "pin_hash", g_pin_hash.c_str());
    nvs_commit(handle);
    nvs_close(handle);
}

void loadPinLocked()
{
    g_pin_salt.clear();
    g_pin_hash.clear();
    if (!nvsReady()) {
        return;
    }
    nvs_handle_t handle = 0;
    if (nvs_open(Namespace, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    char buffer[96] = {};
    std::size_t size = sizeof(buffer);
    if (nvs_get_str(handle, "pin_salt", buffer, &size) == ESP_OK) {
        g_pin_salt.assign(buffer, size > 0 ? size - 1 : 0);
    }
    size = sizeof(buffer);
    if (nvs_get_str(handle, "pin_hash", buffer, &size) == ESP_OK) {
        g_pin_hash.assign(buffer, size > 0 ? size - 1 : 0);
    }
    nvs_close(handle);
}

}  // namespace

bool setPin(const std::string& pin, std::string& error)
{
    if (pin.size() < PinLength || pin.size() > 8) {
        error = "pin must be 4-8 digits";
        return false;
    }
    for (const char character : pin) {
        if (character < '0' || character > '9') {
            error = "pin must be digits";
            return false;
        }
    }

    std::random_device device;
    std::uint8_t salt[8] = {};
    for (auto& byte : salt) {
        byte = static_cast<std::uint8_t>(device() & 0xff);
    }

    std::lock_guard<std::mutex> lock(g_mutex);
    g_pin_salt = hexOf(salt, sizeof(salt));
    g_pin_hash = hashPin(g_pin_salt, pin);
    g_pin_failures = 0;
    g_pin_blocked_until = 0;
    persistPinLocked();
    return true;
}

bool hasPin()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return !g_pin_hash.empty();
}

std::uint32_t pinCooldownRemaining()
{
    const std::int32_t remaining = static_cast<std::int32_t>(g_pin_blocked_until - nowMs());
    return remaining > 0 ? static_cast<std::uint32_t>(remaining) : 0;
}

bool verifyPin(const std::string& pin)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_pin_hash.empty()) {
        return false;
    }
    if (pinCooldownRemaining() > 0) {
        return false;
    }
    if (hashPin(g_pin_salt, pin) == g_pin_hash) {
        g_pin_failures = 0;
        g_pin_blocked_until = 0;
        return true;
    }

    if (++g_pin_failures >= MaxPinAttempts) {
        g_pin_failures = 0;
        g_pin_blocked_until = nowMs() + PinCooldownMs;
        mclog::tagWarn("pwd", "too many wrong PINs, cooling down");
    }
    return false;
}

void unlock()
{
    g_unlocked.store(true);
    g_last_activity.store(static_cast<std::uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS));
}

void lock()
{
    g_unlocked.store(false);
}

bool isLocked()
{
    return g_unlocked.load() == false;
}

namespace {

// Re-locks when the link drops or the vault sits unused, so walking away (or a sleeping
// PC) closes the typing path without any user action.
void autoLockTask(void*)
{
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (g_unlocked.load() == false) {
            continue;
        }
        const std::uint32_t now = static_cast<std::uint32_t>(xTaskGetTickCount() * portTICK_PERIOD_MS);
        const std::uint32_t idle = now - g_last_activity.load();

        const bool link_up = ble_hid::isConnected();
        if (link_up) {
            g_link_was_up = true;
        } else if (g_link_was_up) {
            g_link_was_up = false;
            lock();
            mclog::tagInfo("pwd", "locked (link dropped)");
            continue;
        }

        if (static_cast<std::int32_t>(idle - IdleLockMs) > 0) {
            lock();
            mclog::tagInfo("pwd", "locked (idle)");
        }
    }
}

}  // namespace

bool handleConsoleCommand(const std::vector<std::string>& tokens)
{
    if (tokens.empty()) {
        return false;
    }

    std::size_t first = 0;
    if (toUpper(tokens[0]) == "PWD") {
        first = 1;
        if (tokens.size() == 1) {
            first = 0;  // bare "PWD" is a status request
        }
    } else {
        return false;
    }

    const std::string command = toUpper(tokens[first]);

    if (command == "LIST" || command == "PWD") {
        std::lock_guard<std::mutex> lock(g_mutex);
        reply("OK LIST count=%u sel=%u locked=%d", static_cast<unsigned>(g_entries.size()),
              static_cast<unsigned>(g_selected), isLocked() ? 1 : 0);
        if (g_entries.empty() || isLocked()) {
            return true;  // locked: names/usernames stay on the device
        }
        std::string items;
        for (std::size_t index = 0; index < g_entries.size(); ++index) {
            if (!items.empty()) {
                items.push_back(';');
            }
            items += std::to_string(index);
            items.push_back(':');
            items += urlEncode(g_entries[index].name);
            items.push_back('|');
            items += urlEncode(g_entries[index].username);
            items.push_back('|');
            items += g_entries[index].login_mode ? "login" : "pass";
        }
        reply("OK ITEMS items=%s", items.c_str());
        return true;
    }

    if (command == "ADD") {
        Entry entry;
        entry.login_mode = true;
        for (std::size_t index = first + 1; index < tokens.size(); ++index) {
            const std::string& token = tokens[index];
            const std::size_t equals = token.find('=');
            if (equals == std::string::npos) {
                reply("ERR ARG expected key=value");
                return true;
            }
            const std::string key   = toUpper(token.substr(0, equals));
            const std::string value = urlDecode(token.substr(equals + 1));
            if (key == "NAME") {
                entry.name = value;
            } else if (key == "USER" || key == "USERNAME") {
                entry.username = value;
            } else if (key == "PASS" || key == "PASSWORD") {
                entry.password = value;
            } else if (key == "MODE") {
                const std::string mode = toUpper(value);
                if (mode == "LOGIN") {
                    entry.login_mode = true;
                } else if (mode == "PASS" || mode == "PASSWORD") {
                    entry.login_mode = false;
                } else {
                    reply("ERR ARG mode must be login or pass");
                    return true;
                }
            } else {
                reply("ERR ARG unknown option %s", key.c_str());
                return true;
            }
        }

        std::string error;
        std::size_t added = 0;
        if (!add(entry, error, added)) {
            reply("ERR ADD %s", error.c_str());
            return true;
        }
        reply("OK ADD index=%u count=%u", static_cast<unsigned>(added), static_cast<unsigned>(count()));
        return true;
    }

    if (command == "DEL" || command == "SELECT" || command == "TYPE") {
        std::size_t index = selected();
        if (tokens.size() > first + 1) {
            char* end             = nullptr;
            const long long value = std::strtoll(tokens[first + 1].c_str(), &end, 10);
            if (end == nullptr || *end != '\0' || value < 0) {
                reply("ERR ARG index must be a non-negative integer");
                return true;
            }
            index = static_cast<std::size_t>(value);
        } else if (command != "TYPE") {
            reply("ERR ARG <index>");
            return true;
        }

        if (command == "DEL") {
            std::string error;
            if (!remove(index, error)) {
                reply("ERR DEL %s", error.c_str());
                return true;
            }
            reply("OK DEL count=%u sel=%u", static_cast<unsigned>(count()), static_cast<unsigned>(selected()));
            return true;
        }
        if (command == "SELECT") {
            std::string error;
            if (!select(index, error)) {
                reply("ERR SELECT %s", error.c_str());
                return true;
            }
            reply("OK SELECT sel=%u count=%u", static_cast<unsigned>(selected()), static_cast<unsigned>(count()));
            return true;
        }

        // TYPE: hand the text to the BLE keyboard.
        std::string text;
        std::string error;
        if (!buildTypingText(index, text, error)) {
            reply("ERR TYPE %s", error.c_str());
            return true;
        }
        if (!ble_hid::typeAsync(text, error)) {
            reply("ERR TYPE %s", error.c_str());
            return true;
        }
        reply("OK TYPE index=%u queued=%u", static_cast<unsigned>(index), static_cast<unsigned>(text.size()));
        return true;
    }

    if (command == "SHOW") {
        g_show_request.store(true);
        reply("OK SHOW");
        return true;
    }

    if (command == "SETPIN") {
        if (tokens.size() < first + 2) {
            reply("ERR ARG PWD SETPIN <4-8 digits>");
            return true;
        }
        std::string error;
        if (!setPin(tokens[first + 1], error)) {
            reply("ERR SETPIN %s", error.c_str());
            return true;
        }
        reply("OK SETPIN");
        return true;
    }

    if (command == "TRYPIN") {
        if (tokens.size() < first + 2) {
            reply("ERR ARG PWD TRYPIN <digits>");
            return true;
        }
        if (pinCooldownRemaining() > 0) {
            reply("ERR TRYPIN blocked=%u", static_cast<unsigned>(pinCooldownRemaining() / 1000));
            return true;
        }
        const bool match = verifyPin(tokens[first + 1]);
        if (match) {
            unlock();
        }
        reply("OK TRYPIN match=%d locked=%d", match ? 1 : 0, isLocked() ? 1 : 0);
        return true;
    }

    if (command == "PINSTATUS") {
        reply("OK PINSTATUS haspin=%d blocked=%u", hasPin() ? 1 : 0,
              static_cast<unsigned>(pinCooldownRemaining() / 1000));
        return true;
    }

    if (command == "UNLOCK") {
        unlock();
        reply("OK UNLOCK locked=0");
        return true;
    }

    if (command == "LOCK") {
        lock();
        reply("OK LOCK locked=1");
        return true;
    }

    if (command == "CLEAR") {
        clear();
        reply("OK CLEAR count=0");
        return true;
    }

    reply("ERR UNKNOWN %s (try: PWD LIST | PWD ADD name= user= pass= [mode=login|pass] | PWD DEL <i> | "
          "PWD SELECT <i> | PWD TYPE [i] | PWD CLEAR)",
          command.c_str());
    return true;
}

bool consumeShowRequest()
{
    return g_show_request.exchange(false);
}

}  // namespace pwd
