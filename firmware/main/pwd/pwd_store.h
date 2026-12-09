/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pwd {

// One stored account. `login_mode` decides what the keyboard types:
//   true  -> username <Tab> password <Enter>   (login forms)
//   false -> password only                     (when the field is already focused)
struct Entry {
    std::string name;
    std::string username;
    std::string password;
    bool login_mode = true;
};

inline constexpr std::size_t MaxEntries = 16;

// Loads the vault from NVS. Call after GetHAL().init().
void init();

std::vector<Entry> list();
std::size_t count();
std::size_t selected();

bool add(const Entry& entry, std::string& error, std::size_t& added_index);
bool remove(std::size_t index, std::string& error);
bool select(std::size_t index, std::string& error);
bool clear();

// Text the BLE keyboard should send for one entry. Fails while the vault is locked.
bool buildTypingText(std::size_t index, std::string& text, std::string& error);

// Session lock: the vault starts locked on every boot and re-locks when the BLE link
// drops (or after IdleLockMs without typing). It can be opened either from the desktop
// tool (PWD UNLOCK) or on the device itself with the PIN keypad.
void unlock();
void lock();
bool isLocked();
inline constexpr std::uint32_t IdleLockMs = 300000;  // 5 min

// PIN used by the on-device keypad. Stored as salt+SHA-256 so it never appears in logs
// or a flash dump in clear text. Unlocking with the wrong PIN 5 times triggers a cooldown.
inline constexpr std::size_t PinLength = 4;
inline constexpr int MaxPinAttempts = 5;
inline constexpr std::uint32_t PinCooldownMs = 30000;

bool setPin(const std::string& pin, std::string& error);
bool hasPin();
bool verifyPin(const std::string& pin);
// Seconds left on the cooldown (0 when unlocking is allowed).
std::uint32_t pinCooldownRemaining();

// Console hook: handles "PWD ..." lines. Replies carry the "#PWD " prefix.
bool handleConsoleCommand(const std::vector<std::string>& tokens);

// Set by "PWD SHOW": the UI loop consumes it and brings the password app forward.
bool consumeShowRequest();

}  // namespace pwd
