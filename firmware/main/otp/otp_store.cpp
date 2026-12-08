/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include "otp_store.h"

#include <ArduinoJson.h>
#include <hal/hal.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <nvs.h>
#include <nvs_flash.h>

namespace otp {

namespace {

constexpr char Namespace[]  = "otp";
constexpr char KeyDatabase[] = "db";   // JSON token list
constexpr char KeyTimeSet[]  = "tset"; // "the host has set the clock at least once"
// Legacy single-key layout, read once to migrate an already provisioned device.
constexpr char KeySecretLegacy[] = "sec";
constexpr char KeyLengthLegacy[] = "len";
constexpr char KeyDigitsLegacy[] = "dig";
constexpr char KeyPeriodLegacy[] = "per";
constexpr char KeyAlgoLegacy[]   = "alg";

// The RTC is only re-read this often; between reads the clock is extrapolated from
// esp_timer milliseconds so the UI does not hammer the I2C bus.
constexpr std::uint32_t RtcRefreshIntervalMs = 10000;
constexpr std::int64_t MinimumPlausibleEpoch = 1600000000LL;  // 2020-09-13
constexpr std::int64_t MaximumPlausibleEpoch = 4102444800LL;  // 2100-01-01

struct Token {
    Config config;
    std::string issuer;
    std::string account;
};

std::mutex g_mutex;
std::vector<Token> g_tokens;
std::size_t g_selected       = 0;
bool g_selection_dirty       = false;
bool g_time_synced           = false;
bool g_rtc_valid             = false;
bool g_time_base_valid       = false;
std::int64_t g_base_epoch    = 0;
std::uint32_t g_base_millis  = 0;
std::uint32_t g_last_rtc_read = 0;

std::int64_t epochFromDateTime(const DateTime& value)
{
    std::tm local  = {};
    local.tm_year  = static_cast<int>(value.year) - 1900;
    local.tm_mon   = static_cast<int>(value.month) - 1;
    local.tm_mday  = static_cast<int>(value.day);
    local.tm_hour  = static_cast<int>(value.hour);
    local.tm_min   = static_cast<int>(value.minute);
    local.tm_sec   = static_cast<int>(value.second);
    local.tm_isdst = -1;
    const std::time_t timestamp = std::mktime(&local);
    return timestamp < 0 ? -1 : static_cast<std::int64_t>(timestamp);
}

// Must be called with g_mutex held.
void seedTimeBaseLocked()
{
    DateTime date_time;
    if (!GetHAL().getDateTime(date_time)) {
        g_rtc_valid = false;
        return;
    }

    const std::int64_t epoch = epochFromDateTime(date_time);
    if (epoch < MinimumPlausibleEpoch || epoch > MaximumPlausibleEpoch) {
        g_rtc_valid = false;
        return;
    }

    g_rtc_valid           = true;
    g_base_epoch          = epoch;
    g_base_millis         = GetHAL().millis();
    g_time_base_valid     = true;
    g_last_rtc_read       = g_base_millis;
}

// Must be called with g_mutex held.
std::int64_t epochNowLocked()
{
    if (!g_time_base_valid) {
        return -1;
    }
    const std::uint32_t now = GetHAL().millis();
    if (g_rtc_valid && now - g_last_rtc_read >= RtcRefreshIntervalMs) {
        seedTimeBaseLocked();
        return g_base_epoch;
    }
    return g_base_epoch + static_cast<std::int64_t>((now - g_base_millis) / 1000U);
}

void fillClockLocked(Snapshot& out, std::int64_t epoch)
{
    if (epoch < 0) {
        return;
    }
    std::time_t timestamp = static_cast<std::time_t>(epoch);
    std::tm local        = {};
    if (localtime_r(&timestamp, &local) == nullptr) {
        return;
    }
    out.year   = static_cast<std::uint16_t>(local.tm_year + 1900);
    out.month  = static_cast<std::uint8_t>(local.tm_mon + 1);
    out.day    = static_cast<std::uint8_t>(local.tm_mday);
    out.hour   = static_cast<std::uint8_t>(local.tm_hour);
    out.minute = static_cast<std::uint8_t>(local.tm_min);
    out.second = static_cast<std::uint8_t>(local.tm_sec);
}

bool nvsReady()
{
    static bool initialized = false;
    static esp_err_t result  = ESP_FAIL;
    if (!initialized) {
        result      = nvs_flash_init();
        if (result == ESP_ERR_NVS_NO_FREE_PAGES || result == ESP_ERR_NVS_NEW_VERSION_FOUND) {
            nvs_flash_erase();
            result = nvs_flash_init();
        }
        initialized = true;
    }
    return result == ESP_OK;
}

bool validParams(std::uint8_t digits, std::uint16_t period)
{
    return digits >= 6 && digits <= 8 && period >= 15 && period <= 300;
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
    document["v"]   = 2;
    document["sel"] = static_cast<std::uint32_t>(g_selected);
    JsonArray items = document["items"].to<JsonArray>();
    for (const Token& token : g_tokens) {
        if (!token.config.hasSecret()) {
            continue;
        }
        JsonObject item = items.add<JsonObject>();
        if (!token.issuer.empty()) {
            item["is"] = token.issuer;
        }
        if (!token.account.empty()) {
            item["ac"] = token.account;
        }
        item["se"] = encodeBase32(token.config.secret.data(), token.config.length);
        item["d"]  = token.config.digits;
        item["p"]  = token.config.period;
        item["a"]  = static_cast<std::uint8_t>(token.config.algorithm);
    }

    std::string serialized;
    serializeJson(document, serialized);
    if (nvs_set_str(handle, KeyDatabase, serialized.c_str()) != ESP_OK) {
        nvs_close(handle);
        return;
    }
    nvs_set_u8(handle, KeyTimeSet, g_time_synced ? 1 : 0);
    nvs_commit(handle);
    nvs_close(handle);
    g_selection_dirty = false;
}

bool parseDatabaseLocked(const char* text)
{
    JsonDocument document;
    if (deserializeJson(document, text) != DeserializationError::Ok) {
        return false;
    }

    std::vector<Token> loaded;
    for (JsonVariant item : document["items"].as<JsonArray>()) {
        const char* secret = item["se"] | "";
        if (*secret == '\0') {
            continue;
        }

        Token token;
        std::size_t length = 0;
        if (!decodeBase32(secret, token.config.secret.data(), MaxSecretLength, length) || length == 0) {
            continue;
        }
        token.config.length = length;
        token.config.digits = static_cast<std::uint8_t>(item["d"] | 6);
        token.config.period = static_cast<std::uint16_t>(item["p"] | 30);
        token.config.algorithm =
            (item["a"] | 0) == 1 ? Algorithm::Sha256 : Algorithm::Sha1;
        if (!validParams(token.config.digits, token.config.period)) {
            continue;
        }
        token.issuer  = std::string(item["is"] | "");
        token.account = std::string(item["ac"] | "");
        loaded.push_back(std::move(token));
        if (loaded.size() >= MaxTokens) {
            break;
        }
    }

    g_tokens    = std::move(loaded);
    g_selected  = static_cast<std::size_t>(document["sel"] | 0);
    if (g_selected >= g_tokens.size()) {
        g_selected = 0;
    }
    return true;
}

// Upgrades a device provisioned with the original single-key layout.
bool migrateLegacyLocked(nvs_handle_t handle)
{
    std::uint8_t length = 0;
    if (nvs_get_u8(handle, KeyLengthLegacy, &length) != ESP_OK || length == 0 || length > MaxSecretLength) {
        return false;
    }

    Token token;
    std::size_t size = MaxSecretLength;
    if (nvs_get_blob(handle, KeySecretLegacy, token.config.secret.data(), &size) != ESP_OK || size != length) {
        return false;
    }
    token.config.length = length;

    std::uint8_t digits = 0;
    token.config.digits = nvs_get_u8(handle, KeyDigitsLegacy, &digits) == ESP_OK ? digits : 6;
    std::uint16_t period = 0;
    token.config.period  = nvs_get_u16(handle, KeyPeriodLegacy, &period) == ESP_OK ? period : 30;
    std::uint8_t algorithm = 0;
    token.config.algorithm =
        nvs_get_u8(handle, KeyAlgoLegacy, &algorithm) == ESP_OK && algorithm == 1 ? Algorithm::Sha256 : Algorithm::Sha1;
    if (!validParams(token.config.digits, token.config.period)) {
        token.config.digits = 6;
        token.config.period = 30;
    }

    g_tokens.clear();
    g_tokens.push_back(std::move(token));
    g_selected = 0;
    persistLocked();
    return true;
}

void loadLocked()
{
    g_tokens.clear();
    g_selected = 0;
    if (!nvsReady()) {
        return;
    }

    nvs_handle_t handle = 0;
    if (nvs_open(Namespace, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }

    std::uint8_t time_set = 0;
    if (nvs_get_u8(handle, KeyTimeSet, &time_set) == ESP_OK && time_set != 0) {
        g_time_synced = true;
    }

    std::size_t size = 0;
    if (nvs_get_str(handle, KeyDatabase, nullptr, &size) == ESP_OK && size > 1) {
        std::string buffer(size, '\0');
        std::size_t read = size;
        if (nvs_get_str(handle, KeyDatabase, buffer.data(), &read) == ESP_OK) {
            parseDatabaseLocked(buffer.c_str());
        }
    } else {
        migrateLegacyLocked(handle);
    }

    nvs_close(handle);
}

}  // namespace

void init()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    loadLocked();
    seedTimeBaseLocked();
}

Snapshot snapshot()
{
    std::lock_guard<std::mutex> lock(g_mutex);

    Snapshot out;
    out.count      = g_tokens.size();
    out.index      = g_selected;
    out.timeSynced = g_time_synced;
    out.rtcValid   = g_rtc_valid;
    out.epoch      = epochNowLocked();
    fillClockLocked(out, out.epoch);

    if (g_selected < g_tokens.size()) {
        const Token& token = g_tokens[g_selected];
        out.hasSecret      = token.config.hasSecret();
        out.digits         = token.config.digits;
        out.period         = token.config.period;
        out.algorithm      = token.config.algorithm;
        out.secretLength   = token.config.length;
        out.issuer         = token.issuer;
        out.account        = token.account;

        if (out.hasSecret && out.epoch >= 0) {
            out.code      = generateTotp(token.config, out.epoch);
            out.remaining = remainingSeconds(token.config, out.epoch);
        } else if (out.hasSecret) {
            out.remaining = token.config.period;
        }
    }
    return out;
}

std::vector<TokenInfo> listTokens()
{
    std::lock_guard<std::mutex> lock(g_mutex);

    std::vector<TokenInfo> list;
    list.reserve(g_tokens.size());
    for (const Token& token : g_tokens) {
        TokenInfo info;
        info.issuer    = token.issuer;
        info.account   = token.account;
        info.digits    = token.config.digits;
        info.period    = token.config.period;
        info.algorithm = token.config.algorithm;
        list.push_back(std::move(info));
    }
    return list;
}

bool addToken(std::string_view base32, const KeyParams& params, std::string_view issuer, std::string_view account,
              std::string& error, std::size_t& added_index)
{
    if (!validParams(params.digits, params.period)) {
        error = "digits must be 6..8 and period 15..300";
        return false;
    }

    Token token;
    std::size_t length = 0;
    if (!decodeBase32(base32, token.config.secret.data(), MaxSecretLength, length) || length == 0) {
        error = "invalid Base32 secret";
        return false;
    }
    token.config.length    = length;
    token.config.digits    = params.digits;
    token.config.period    = params.period;
    token.config.algorithm = params.algorithm;
    token.issuer.assign(issuer.data(), issuer.size());
    token.account.assign(account.data(), account.size());

    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_tokens.size() >= MaxTokens) {
        error = "token list is full (max 8)";
        return false;
    }

    g_tokens.push_back(std::move(token));
    added_index = g_tokens.size() - 1;
    if (g_tokens.size() == 1) {
        g_selected = 0;
    }
    persistLocked();
    return true;
}

bool replaceWithSingle(std::string_view base32, const KeyParams& params, std::string& error)
{
    if (!validParams(params.digits, params.period)) {
        error = "digits must be 6..8 and period 15..300";
        return false;
    }

    Token token;
    std::size_t length = 0;
    if (!decodeBase32(base32, token.config.secret.data(), MaxSecretLength, length) || length == 0) {
        error = "invalid Base32 secret";
        return false;
    }
    token.config.length    = length;
    token.config.digits    = params.digits;
    token.config.period    = params.period;
    token.config.algorithm = params.algorithm;

    std::lock_guard<std::mutex> lock(g_mutex);
    g_tokens.clear();
    g_tokens.push_back(std::move(token));
    g_selected = 0;
    persistLocked();
    return true;
}

bool removeToken(std::size_t index, std::string& error)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (index >= g_tokens.size()) {
        error = "index out of range";
        return false;
    }

    g_tokens.erase(g_tokens.begin() + static_cast<std::ptrdiff_t>(index));
    if (g_tokens.empty()) {
        g_selected = 0;
    } else if (g_selected >= g_tokens.size()) {
        g_selected = g_tokens.size() - 1;
    } else if (index < g_selected) {
        --g_selected;
    }
    persistLocked();
    return true;
}

bool selectToken(std::size_t index, std::string& error)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (index >= g_tokens.size()) {
        error = "index out of range";
        return false;
    }
    g_selected = index;
    persistLocked();
    return true;
}

bool cycleSelection(int delta)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_tokens.size() < 2) {
        return false;
    }

    const int count = static_cast<int>(g_tokens.size());
    int next        = static_cast<int>(g_selected) + delta;
    while (next < 0) {
        next += count;
    }
    next %= count;

    g_selected        = static_cast<std::size_t>(next);
    g_selection_dirty = true;
    return true;
}

void persistSelection()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_selection_dirty) {
        persistLocked();
    }
}

bool clearTokens()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_tokens.clear();
    g_selected = 0;
    persistLocked();
    return true;
}

bool applyEpoch(std::int64_t epoch_seconds, std::string& error)
{
    if (epoch_seconds < MinimumPlausibleEpoch || epoch_seconds > MaximumPlausibleEpoch) {
        char buffer[96];
        std::snprintf(buffer, sizeof(buffer), "epoch out of range (got %lld)", static_cast<long long>(epoch_seconds));
        error = buffer;
        return false;
    }

    std::time_t timestamp = static_cast<std::time_t>(epoch_seconds);
    std::tm local        = {};
    if (localtime_r(&timestamp, &local) == nullptr) {
        error = "localtime failed";
        return false;
    }

    DateTime date_time;
    date_time.year    = static_cast<std::uint16_t>(local.tm_year + 1900);
    date_time.month   = static_cast<std::uint8_t>(local.tm_mon + 1);
    date_time.day     = static_cast<std::uint8_t>(local.tm_mday);
    date_time.hour    = static_cast<std::uint8_t>(local.tm_hour);
    date_time.minute  = static_cast<std::uint8_t>(local.tm_min);
    date_time.second  = static_cast<std::uint8_t>(local.tm_sec);
    date_time.weekday = static_cast<std::uint8_t>(local.tm_wday);

    if (!GetHAL().setDateTime(date_time)) {
        error = "RTC write failed";
        return false;
    }

    std::lock_guard<std::mutex> lock(g_mutex);
    g_time_synced     = true;
    g_base_epoch      = epoch_seconds;
    g_base_millis     = GetHAL().millis();
    g_time_base_valid = true;
    g_rtc_valid       = true;
    g_last_rtc_read   = g_base_millis;
    persistLocked();
    return true;
}

}  // namespace otp
