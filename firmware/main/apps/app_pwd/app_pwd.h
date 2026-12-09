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
#include <pwd/pwd_store.h>
#include <vector>

class AppPwd : public mooncake::AppAbility {
public:
    AppPwd();

    void onCreate() override;
    void onOpen() override;
    void onRunning() override;
    void onClose() override;

private:
    void typeSelected();

    std::unique_ptr<view::PwdView> _view;
    input::KeyManager _key_manager;
    void handleLockKeys(input::KeyEvent event);

    std::vector<pwd::Entry> _entries;
    std::string _pin;              // digits confirmed so far
    int _digit                 = 0;  // digit currently under B/C
    std::string _lock_message;
    bool _lock_error           = false;
    std::uint32_t _lock_message_at = 0;
    std::size_t _selected      = 0;
    std::uint32_t _last_tick   = 0;
    std::uint32_t _status_tick = 0;
    // Matches the icon accent; the launcher tints its selector with it.
    std::uint32_t _theme_color = 0x5A9BD4;
};
