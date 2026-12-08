/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <M5GFX.h>
#include <apps/common/key_manager/key_manager.h>
#include <cstdint>
#include <mooncake.h>

class AppBt : public mooncake::AppAbility {
public:
    AppBt();

    void onCreate() override;
    void onOpen() override;
    void onRunning() override;
    void onClose() override;

private:
    void refresh();
    void draw();
    void execute();

    input::KeyManager _key_manager;
    std::uint32_t _last_tick   = 0;
    std::uint32_t _theme_color = 0x5A9BD4;
    int _selection             = 0;
    bool _advertising          = false;
    bool _connected            = false;
    int _bonds                 = 0;
    char _message[48]          = {};
};
