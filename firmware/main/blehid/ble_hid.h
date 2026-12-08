/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string>
#include <vector>

namespace ble_hid {

// Brings up NimBLE + the HID-over-GATT keyboard service and starts advertising.
// The USB console keeps working: BLE does not touch the USB PHY.
bool init();

bool isConnected();

// Queues text for the typing worker. Characters are sent as US-layout key codes.
bool typeAsync(const std::string& text, std::string& error);

bool isTyping();

// Connection management, shared by the console commands and the on-device app.
struct Status {
    bool connected   = false;
    bool advertising = false;
    bool typing      = false;
    int bonds        = 0;
    int battery      = -1;
};

Status status();
bool beginAdvertising();
bool endAdvertising();
bool forgetBonds();

// Drops the current link, forgets paired hosts and starts advertising again, so a
// different PC can find and pair the keyboard. This is the "switch computer" action.
bool enterPairingMode();

// Set by the "BLE SHOW" console command: the UI loop consumes it and opens the
// Bluetooth app. Opening an app from the console task would race with mooncake.
bool consumeShowRequest();

// Console hook (called from the console task): handles "BLE ..." and "KBD ...".
bool handleConsoleCommand(const std::vector<std::string>& tokens);

}  // namespace ble_hid
