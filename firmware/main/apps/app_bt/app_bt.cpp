/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include "app_bt.h"

#include <apps/common/audio/audio.h>
#include <assets/assets.h>
#include <blehid/ble_hid.h>
#include <cstdio>
#include <cstring>
#include <hal/hal.h>
#include <mooncake_log.h>

namespace {

constexpr std::uint32_t RenderIntervalMs = 400;
constexpr int ItemCount                  = 3;

const char* ItemLabels[ItemCount] = {
    "pairing mode (new PC)",
    "advertising: toggle",
    "show status",
};

}  // namespace

AppBt::AppBt()
{
    auto& app_info    = setAppInfo();
    app_info.name     = "BLUETOOTH";
    app_info.icon     = const_cast<gfx_image_dsc_t*>(&image_app_bt);
    app_info.userData = &_theme_color;
}

void AppBt::onCreate()
{
    mclog::tagInfo(getAppInfo().name, "on create");
}

void AppBt::onOpen()
{
    mclog::tagInfo(getAppInfo().name, "on open");
    if (!GetHAL().setDisplayRenderer(DisplayRenderer::Gfx)) {
        mclog::tagError(getAppInfo().name, "failed to activate GFX renderer");
        close();
        return;
    }
    _selection = 0;
    refresh();
    draw();
}

void AppBt::refresh()
{
    const ble_hid::Status status = ble_hid::status();
    _connected                   = status.connected;
    _advertising                 = status.advertising;
    _bonds                       = status.bonds;
}

void AppBt::onRunning()
{
    const input::KeyEvent event = _key_manager.update();
    if (event == input::KeyEvent::Home) {
        audio::play_ui_sfx(audio::UiSfx::Back);
        close();
        return;
    }
    if (event == input::KeyEvent::Previous || event == input::KeyEvent::PreviousRepeat) {
        _selection = (_selection + ItemCount - 1) % ItemCount;
        audio::play_ui_sfx(audio::UiSfx::Navigate);
        draw();
    } else if (event == input::KeyEvent::Next || event == input::KeyEvent::NextRepeat) {
        _selection = (_selection + 1) % ItemCount;
        audio::play_ui_sfx(audio::UiSfx::Navigate);
        draw();
    } else if (event == input::KeyEvent::OkPressed) {
        execute();
    }

    const std::uint32_t now = GetHAL().millis();
    if (now - _last_tick < RenderIntervalMs) {
        return;
    }
    _last_tick = now;
    refresh();
    draw();
}

void AppBt::execute()
{
    audio::play_ui_sfx(audio::UiSfx::Confirm);

    if (_selection == 0) {
        // Drops the current computer's link and advertises so another PC can pair.
        const bool advertising = ble_hid::enterPairingMode();
        std::snprintf(_message, sizeof(_message), advertising ? "pairing: search on the new PC" : "advertise failed");
    } else if (_selection == 1) {
        if (_connected) {
            std::snprintf(_message, sizeof(_message), "connected: use pairing mode");
        } else if (_advertising) {
            ble_hid::endAdvertising();
            std::snprintf(_message, sizeof(_message), "advertising stopped");
        } else {
            ble_hid::beginAdvertising();
            std::snprintf(_message, sizeof(_message), "advertising started");
        }
    } else {
        std::snprintf(_message, sizeof(_message), "bonds=%d adv=%d", _bonds, _advertising ? 1 : 0);
    }

    refresh();
    draw();
}

void AppBt::draw()
{
    auto& canvas = GetHAL().gfxCanvas();
    canvas.fillScreen(0x000000);

    canvas.setTextDatum(lgfx::textdatum_t::top_left);
    canvas.setFont(&fonts::FreeSansBold12pt7b);
    canvas.setTextColor(0xFFFFFF, 0x000000);
    canvas.drawString("BLUETOOTH", 10, 6);

    // Status block
    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextColor(0x7BEF, 0x000000);
    char line[48];
    std::snprintf(line, sizeof(line), "state: %s",
                  _connected ? "connected" : (_advertising ? "advertising" : "off"));
    canvas.drawString(line, 10, 34);
    std::snprintf(line, sizeof(line), "paired PCs: %d", _bonds);
    canvas.drawString(line, 10, 52);

    // Action list
    for (int index = 0; index < ItemCount; ++index) {
        const int y = 84 + index * 30;
        if (index == _selection) {
            canvas.fillRoundRect(6, y - 4, 228, 26, 6, 0x1A52);
        }
        canvas.setTextColor(index == _selection ? 0xFFFFFF : 0x7BEF, index == _selection ? 0x1A52 : 0x000000);
        canvas.drawString(ItemLabels[index], 16, y);
    }

    // Message + hints
    canvas.setTextDatum(lgfx::textdatum_t::top_left);
    canvas.setTextColor(0x5A9B, 0x000000);
    if (_message[0] != '\0') {
        canvas.drawString(_message, 10, 180);
    }
    canvas.setTextColor(0x7BEF, 0x000000);
    canvas.drawString("A: run   B/C: pick", 10, 200);
    canvas.setTextDatum(lgfx::textdatum_t::top_right);
    canvas.drawString("Home: exit", 230, 200);

    GetHAL().presentGfx();
}

void AppBt::onClose()
{
    mclog::tagInfo(getAppInfo().name, "on close");
}
