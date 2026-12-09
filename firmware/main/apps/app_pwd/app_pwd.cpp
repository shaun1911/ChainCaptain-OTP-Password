/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include "app_pwd.h"

#include <apps/common/audio/audio.h>
#include <assets/assets.h>
#include <blehid/ble_hid.h>
#include <hal/hal.h>
#include <mooncake_log.h>

namespace {

constexpr std::uint32_t RenderIntervalMs = 250;
// How long a "typed" / error message stays on screen.
constexpr std::uint32_t StatusTimeoutMs = 2500;

}  // namespace

AppPwd::AppPwd()
{
    auto& app_info    = setAppInfo();
    app_info.name     = "PASSWORDS";
    app_info.icon     = const_cast<gfx_image_dsc_t*>(&image_app_pwd);
    app_info.userData = &_theme_color;
}

void AppPwd::onCreate()
{
    mclog::tagInfo(getAppInfo().name, "on create");
}

void AppPwd::onOpen()
{
    mclog::tagInfo(getAppInfo().name, "on open");

    if (!GetHAL().setDisplayRenderer(DisplayRenderer::Gfx)) {
        mclog::tagError(getAppInfo().name, "failed to activate GFX renderer");
        close();
        return;
    }

    _view = std::make_unique<view::PwdView>();
    _view->init();
    _pin.clear();
    _digit         = 0;
    _lock_message.clear();
    _lock_error    = false;
    _lock_message_at = 0;

    if (pwd::isLocked()) {
        _view->renderLock(_pin, _digit, "", false, pwd::hasPin());
        return;
    }

    _entries  = pwd::list();
    _selected = pwd::selected();
    _view->render(_entries, _selected, true);

    mclog::tagInfo(getAppInfo().name, "loaded {} entries", static_cast<unsigned>(_entries.size()));
}

void AppPwd::handleLockKeys(input::KeyEvent event)
{
    if (!pwd::hasPin()) {
        if (_view) {
            _view->renderLock("", 0, "", false, false);
        }
        return;
    }

    const std::uint32_t cooldown = pwd::pinCooldownRemaining();
    if (cooldown > 0) {
        char text[32];
        std::snprintf(text, sizeof(text), "wait %u s", static_cast<unsigned>((cooldown + 999) / 1000));
        if (_view) {
            _view->renderLock(_pin, _digit, text, true, true);
        }
        return;
    }

    if (event == input::KeyEvent::Previous || event == input::KeyEvent::PreviousRepeat) {
        _digit = (_digit + 9) % 10;
        audio::play_ui_sfx(audio::UiSfx::Navigate);
    } else if (event == input::KeyEvent::Next || event == input::KeyEvent::NextRepeat) {
        _digit = (_digit + 1) % 10;
        audio::play_ui_sfx(audio::UiSfx::Navigate);
    } else if (event == input::KeyEvent::OkPressed) {
        _pin.push_back(static_cast<char>('0' + _digit));
        _digit = 0;
        audio::play_ui_sfx(audio::UiSfx::Confirm);

        if (_pin.size() == pwd::PinLength) {
            if (pwd::verifyPin(_pin)) {
                pwd::unlock();
                _pin.clear();
                _lock_error = false;
                _lock_message.clear();
                _entries  = pwd::list();
                _selected = pwd::selected();
                if (_view) {
                    _view->render(_entries, _selected, true);
                }
                mclog::tagInfo(getAppInfo().name, "unlocked with PIN");
                return;
            }
            _pin.clear();
            _lock_error      = true;
            _lock_message_at = GetHAL().millis();
            _lock_message    = pwd::pinCooldownRemaining() > 0 ? "too many tries" : "wrong PIN";
            audio::play_ui_sfx(audio::UiSfx::Boundary);
        }
    }

    if (_view) {
        _view->renderLock(_pin, _digit, _lock_message, _lock_error, true);
    }
}

void AppPwd::onRunning()
{
    const input::KeyEvent event = _key_manager.update();
    if (event == input::KeyEvent::Home) {
        audio::play_ui_sfx(audio::UiSfx::Back);
        close();
        return;
    }

    if (pwd::isLocked()) {
        handleLockKeys(event);
        // The desktop tool may unlock in the meantime; pick that up without a keypress.
        if (!pwd::isLocked()) {
            _entries  = pwd::list();
            _selected = pwd::selected();
            if (_view) {
                _view->render(_entries, _selected, true);
            }
        }
        return;
    }
    if (event == input::KeyEvent::OkPressed) {
        typeSelected();
    }

    // B/C walk through the entries; the selection is persisted so the next open starts
    // on the same account.
    if (event == input::KeyEvent::Previous || event == input::KeyEvent::PreviousRepeat) {
        if (_selected > 0) {
            --_selected;
            std::string error;
            pwd::select(_selected, error);
            audio::play_ui_sfx(audio::UiSfx::Navigate);
            if (_view) {
                _view->render(_entries, _selected, true);
            }
        }
    } else if (event == input::KeyEvent::Next || event == input::KeyEvent::NextRepeat) {
        if (_selected + 1 < _entries.size()) {
            ++_selected;
            std::string error;
            pwd::select(_selected, error);
            audio::play_ui_sfx(audio::UiSfx::Navigate);
            if (_view) {
                _view->render(_entries, _selected, true);
            }
        }
    }

    const std::uint32_t now = GetHAL().millis();
    if (now - _last_tick < RenderIntervalMs) {
        return;
    }
    _last_tick = now;

    if (_view) {
        // Clear a stale status line.
        if (_status_tick != 0 && now - _status_tick > StatusTimeoutMs) {
            _status_tick = 0;
            _view->setStatus("", false);
        }
        _view->render(_entries, _selected, false);
    }
}

void AppPwd::typeSelected()
{
    if (_entries.empty()) {
        return;
    }
    if (pwd::isLocked()) {
        audio::play_ui_sfx(audio::UiSfx::Boundary);
        if (_view) {
            _view->setStatus("LOCKED - unlock in the tool", true);
        }
        _status_tick = GetHAL().millis();
        return;
    }

    if (!ble_hid::isConnected()) {
        audio::play_ui_sfx(audio::UiSfx::Boundary);
        if (_view) {
            _view->setStatus("NOT PAIRED - connect in Windows", true);
        }
        _status_tick = GetHAL().millis();
        return;
    }

    std::string text;
    std::string error;
    if (!pwd::buildTypingText(_selected, text, error)) {
        audio::play_ui_sfx(audio::UiSfx::Boundary);
        if (_view) {
            _view->setStatus(error, true);
        }
        _status_tick = GetHAL().millis();
        return;
    }

    if (!ble_hid::typeAsync(text, error)) {
        audio::play_ui_sfx(audio::UiSfx::Boundary);
        if (_view) {
            _view->setStatus(error, true);
        }
        _status_tick = GetHAL().millis();
        return;
    }

    audio::play_ui_sfx(audio::UiSfx::Confirm);
    if (_view) {
        _view->setStatus(text.find('\t') != std::string::npos ? "TYPING user + password" : "TYPING password",
                         false);
    }
    _status_tick = GetHAL().millis();
}

void AppPwd::onClose()
{
    mclog::tagInfo(getAppInfo().name, "on close");
    _view.reset();
}
