/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include "app_otp.h"

#include <apps/common/audio/audio.h>
#include <assets/assets.h>
#include <blehid/ble_hid.h>
#include <cstdio>
#include <string>
#include <hal/hal.h>
#include <mooncake_log.h>
#include <otp/otp_store.h>

namespace {

// 4 repaints per second is enough for a 30 s countdown and keeps the SPI bus free.
constexpr std::uint32_t RenderIntervalMs = 250;

}  // namespace

AppOtp::AppOtp()
{
    auto& app_info    = setAppInfo();
    app_info.name     = "OTP";
    app_info.icon     = const_cast<gfx_image_dsc_t*>(&image_app_otp);
    app_info.userData = &_theme_color;
}

void AppOtp::onCreate()
{
    mclog::tagInfo(getAppInfo().name, "on create");
}

void AppOtp::onOpen()
{
    mclog::tagInfo(getAppInfo().name, "on open");

    _page = view::OtpPage::Code;
    if (!GetHAL().setDisplayRenderer(DisplayRenderer::Gfx)) {
        mclog::tagError(getAppInfo().name, "failed to activate GFX renderer");
        close();
        return;
    }

    _view = std::make_unique<view::OtpView>();
    _view->init();
    _view->render(otp::snapshot(), _page, true);
    _last_tick = GetHAL().millis();
}

bool AppOtp::typeCurrentCode()
{
    const otp::Snapshot snapshot = otp::snapshot();
    if (!snapshot.hasSecret || snapshot.epoch < 0) {
        mclog::tagWarn(getAppInfo().name, "cannot type: {}", snapshot.hasSecret ? "clock not synced" : "no key");
        return false;
    }

    char code_buffer[16];
    std::snprintf(code_buffer, sizeof(code_buffer), "%0*u", static_cast<int>(snapshot.digits),
                  static_cast<unsigned>(snapshot.code));

    std::string error;
    if (!ble_hid::typeAsync(code_buffer, error)) {
        mclog::tagError(getAppInfo().name, "type failed: {}", error);
        return false;
    }
    mclog::tagInfo(getAppInfo().name, "typed code over BLE");
    return true;
}

void AppOtp::onRunning()
{
    const input::KeyEvent event = _key_manager.update();
    if (event == input::KeyEvent::Home) {
        audio::play_ui_sfx(audio::UiSfx::Back);
        close();
        return;
    }
    if (event == input::KeyEvent::OkPressed) {
        // Paired: A types the current code into the computer (the main use).
        // Not paired: fall back to flipping to the detail page, so nothing regresses.
        if (ble_hid::isConnected()) {
            if (typeCurrentCode()) {
                audio::play_ui_sfx(audio::UiSfx::Confirm);
            } else {
                audio::play_ui_sfx(audio::UiSfx::Boundary);
            }
        } else {
            _page = _page == view::OtpPage::Code ? view::OtpPage::Detail : view::OtpPage::Code;
            audio::play_ui_sfx(audio::UiSfx::Confirm);
            if (_view) {
                _view->render(otp::snapshot(), _page, true);
            }
        }
    }

    // B/C switch between tokens. The choice stays in RAM while browsing and is only
    // committed to NVS when the app closes, so flipping through accounts is write-free.
    if (event == input::KeyEvent::Previous || event == input::KeyEvent::PreviousRepeat) {
        if (otp::cycleSelection(-1) && _view) {
            _view->render(otp::snapshot(), _page, true);
        }
    } else if (event == input::KeyEvent::Next || event == input::KeyEvent::NextRepeat) {
        if (otp::cycleSelection(1) && _view) {
            _view->render(otp::snapshot(), _page, true);
        }
    }

    const std::uint32_t now = GetHAL().millis();
    if (now - _last_tick < RenderIntervalMs) {
        return;
    }
    _last_tick = now;

    if (_view) {
        _view->render(otp::snapshot(), _page, false);
    }
}

void AppOtp::onClose()
{    mclog::tagInfo(getAppInfo().name, "on close");
    otp::persistSelection();
    _view.reset();
}
