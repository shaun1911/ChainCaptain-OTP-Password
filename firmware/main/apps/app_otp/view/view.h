/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <otp/otp_store.h>

#include <cstddef>
#include <cstdint>

namespace lgfx {
inline namespace v1 {
class LGFX_Sprite;
}
}  // namespace lgfx

namespace view {

enum class OtpPage : std::uint8_t {
    Code   = 0,
    Detail = 1,
};

// Draws the OTP screen straight onto the GFX canvas (the app switches the HAL to
// DisplayRenderer::Gfx, same as the other built-in apps).
class OtpView {
public:
    void init();

    // Repaints only when something visible changed. `force` bypasses that check.
    void render(const otp::Snapshot& snapshot, OtpPage page, bool force);

private:
    void draw(lgfx::LGFX_Sprite& canvas, const otp::Snapshot& snapshot, OtpPage page);
    void drawCodePage(lgfx::LGFX_Sprite& canvas, const otp::Snapshot& snapshot);
    void drawDetailPage(lgfx::LGFX_Sprite& canvas, const otp::Snapshot& snapshot);
    void drawNoSecret(lgfx::LGFX_Sprite& canvas);
    void drawTimeWarning(lgfx::LGFX_Sprite& canvas);

    bool _dirty                = true;
    OtpPage _last_page         = OtpPage::Code;
    std::uint32_t _last_code   = 0;
    std::uint32_t _last_remain = 0;
    std::uint32_t _last_epoch  = 0;
    bool _last_has_secret      = false;
    bool _last_time_synced     = false;
    bool _last_rtc_valid       = false;
    std::size_t _last_index    = 0;
    std::size_t _last_count    = 0;
};

}  // namespace view
