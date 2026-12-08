/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstddef>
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

// Text the BLE keyboard should send for one entry.
bool buildTypingText(std::size_t index, std::string& text, std::string& error);

// Console hook: handles "PWD ..." lines. Replies carry the "#PWD " prefix.
bool handleConsoleCommand(const std::vector<std::string>& tokens);

// Set by "PWD SHOW": the UI loop consumes it and brings the password app forward.
bool consumeShowRequest();

}  // namespace pwd
