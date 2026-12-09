/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <otp/otp_store.h>
#include <pwd/pwd_store.h>

#include <M5GFX.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace view {

class PwdView {
public:
    void init();

    // Repaints only when something visible changed (or force is set).
    void render(const std::vector<pwd::Entry>& entries, std::size_t selected, bool force = false);

    // Shows a transient line under the list, e.g. "TYPING..." or an error.
    void setStatus(const std::string& message, bool is_error);

    // PIN screen shown while the vault is locked. `entered` holds the confirmed digits,
    // `digit` is the one being picked for the next position.
    void renderLock(const std::string& entered, int digit, const std::string& message, bool is_error,
                    bool has_pin);

private:
    void draw(lgfx::LGFX_Sprite& canvas, const std::vector<pwd::Entry>& entries, std::size_t selected);
    void drawEmpty(lgfx::LGFX_Sprite& canvas);
    void drawFooter(lgfx::LGFX_Sprite& canvas);

    bool _dirty         = true;
    std::size_t _last_selected = 0;
    std::size_t _last_count    = 0;
    std::size_t _last_hash     = 0;
    std::string _status;
    bool _status_error = false;
};

}  // namespace view
