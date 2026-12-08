/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "otp_totp.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace otp {

// How many tokens the device keeps. Each one costs ~40 bytes of NVS JSON.
inline constexpr std::size_t MaxTokens = 8;

// Token parameters an otpauth:// URI can carry. The host tool parses the URI and
// forwards these; the defaults match what authenticator apps use after `totp`.
struct KeyParams {
    std::uint8_t digits    = 6;
    std::uint16_t period   = 30;
    Algorithm algorithm    = Algorithm::Sha1;
};

// Shareable metadata: never contains the secret.
struct TokenInfo {
    std::string issuer;
    std::string account;
    std::uint8_t digits     = 6;
    std::uint16_t period    = 30;
    Algorithm algorithm     = Algorithm::Sha1;
};

struct Snapshot {
    bool hasSecret  = false;
    bool timeSynced = false;
    bool rtcValid   = false;
    // Selected token metadata (empty issuer/account when there is no token).
    std::size_t index = 0;
    std::size_t count = 0;
    std::string issuer;
    std::string account;
    std::uint8_t digits  = 6;
    std::uint16_t period = 30;
    Algorithm algorithm  = Algorithm::Sha1;
    std::int64_t epoch   = 0;
    std::uint32_t code   = 0;
    std::uint32_t remaining   = 0;
    std::size_t secretLength  = 0;
    // Device local wall clock, only meaningful when rtcValid is true.
    std::uint16_t year  = 0;
    std::uint8_t month  = 0;
    std::uint8_t day    = 0;
    std::uint8_t hour   = 0;
    std::uint8_t minute = 0;
    std::uint8_t second = 0;
};

// Loads the persisted token list from NVS and seeds the time base from the RTC.
// Call once from app_main, after GetHAL().init().
void init();

// Thread-safe; safe to call from the UI loop while the console task writes.
Snapshot snapshot();

std::vector<TokenInfo> listTokens();

// Appends a token and selects it when it is the first one.
bool addToken(std::string_view base32, const KeyParams& params, std::string_view issuer, std::string_view account,
              std::string& error, std::size_t& added_index);

// Replaces the whole list with a single, unnamed token (the "OTP KEY" shortcut).
bool replaceWithSingle(std::string_view base32, const KeyParams& params, std::string& error);

bool removeToken(std::size_t index, std::string& error);

// Selects a token and persists the choice.
bool selectToken(std::size_t index, std::string& error);

// Moves the selection by delta with wrap-around. RAM only: the caller persists the
// choice once the user is done (button presses should not hammer NVS).
bool cycleSelection(int delta);

// Writes the current selection into NVS.
void persistSelection();

bool clearTokens();

// Sets the RTC from a Unix epoch (UTC) and persists the "time was synced" flag.
bool applyEpoch(std::int64_t epoch_seconds, std::string& error);

}  // namespace otp
