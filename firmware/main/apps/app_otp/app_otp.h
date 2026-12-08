/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "view/view.h"

#include <apps/common/key_manager/key_manager.h>
#include <cstdint>
#include <memory>
#include <mooncake.h>

class AppOtp : public mooncake::AppAbility {
public:
    AppOtp();

    void onCreate() override;
    void onOpen() override;
    void onRunning() override;
    void onClose() override;

private:
    // Types the current TOTP code over the Bluetooth keyboard. False when there is no
    // code to send (no key, unsynced clock) or the link is not usable.
    bool typeCurrentCode();

    std::unique_ptr<view::OtpView> _view;
    input::KeyManager _key_manager;
    view::OtpPage _page      = view::OtpPage::Code;
    std::uint32_t _last_tick = 0;
    // Matches the accent colour of the app icon; the launcher tints its selector with it.
    std::uint32_t _theme_color = 0x2BD96B;
};
