/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

namespace otp {

// Starts the line-based console task that accepts provisioning and time-sync
// commands from the host tool. Replies are prefixed with "#OTP " so the host can
// filter them out of the regular log stream that shares the same console.
void startConsole();

// Set by the "OTP SHOW" command. The UI loop consumes it and brings the OTP app to
// the front: opening an app from the console task would race with mooncake.
bool consumeShowRequest();

}  // namespace otp
