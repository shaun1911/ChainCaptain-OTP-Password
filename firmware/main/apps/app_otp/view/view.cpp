/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include "view.h"

#include <M5GFX.h>
#include <cstdio>
#include <hal/hal.h>
#include <string>

namespace view {

namespace {

constexpr std::uint32_t ColorBackground = 0x000000;
constexpr std::uint32_t ColorText       = 0xFFFFFF;
constexpr std::uint32_t ColorMuted      = 0x7BEF;
constexpr std::uint32_t ColorAccent     = 0x07E0;  // green
constexpr std::uint32_t ColorWarning    = 0xFD20;  // amber
constexpr std::uint32_t ColorTrack      = 0x2945;

constexpr int ScreenWidth  = 240;
constexpr int ScreenHeight = 240;
constexpr int Margin       = 14;

std::uint32_t urgencyColor(std::uint32_t remaining)
{
    if (remaining <= 5) {
        return ColorWarning;
    }
    return ColorAccent;
}

// Truncates with an ellipsis so long issuer/account names never overrun the panel.
std::string clipToWidth(lgfx::LGFX_Sprite& canvas, const std::string& text, int max_width)
{
    if (text.empty()) {
        return text;
    }
    if (canvas.textWidth(text.c_str()) <= max_width) {
        return text;
    }

    std::string clipped = text;
    while (!clipped.empty() && canvas.textWidth((clipped + "…").c_str()) > max_width) {
        clipped.pop_back();
    }
    return clipped.empty() ? std::string("…") : clipped + "…";
}

}  // namespace

void OtpView::init()
{
    _dirty = true;
}

void OtpView::render(const otp::Snapshot& snapshot, OtpPage page, bool force)
{
    const std::uint32_t epoch_bucket = static_cast<std::uint32_t>(snapshot.epoch / 1);
    const bool changed = force || _dirty || page != _last_page || snapshot.code != _last_code ||
                         snapshot.remaining != _last_remain || epoch_bucket != _last_epoch ||
                         snapshot.hasSecret != _last_has_secret || snapshot.timeSynced != _last_time_synced ||
                         snapshot.rtcValid != _last_rtc_valid || snapshot.index != _last_index ||
                         snapshot.count != _last_count;
    if (!changed) {
        return;
    }

    auto& canvas = GetHAL().gfxCanvas();
    draw(canvas, snapshot, page);
    GetHAL().presentGfx();

    _dirty            = false;
    _last_page        = page;
    _last_code        = snapshot.code;
    _last_remain      = snapshot.remaining;
    _last_epoch       = epoch_bucket;
    _last_has_secret  = snapshot.hasSecret;
    _last_time_synced = snapshot.timeSynced;
    _last_rtc_valid   = snapshot.rtcValid;
    _last_index       = snapshot.index;
    _last_count       = snapshot.count;
}

void OtpView::draw(lgfx::LGFX_Sprite& canvas, const otp::Snapshot& snapshot, OtpPage page)
{
    canvas.fillScreen(ColorBackground);

    // Header: which token is selected, and where the key presses go.
    canvas.setTextDatum(lgfx::textdatum_t::top_left);
    canvas.setFont(&fonts::FreeSansBold12pt7b);
    canvas.setTextColor(ColorText, ColorBackground);
    const std::string title = snapshot.issuer.empty() ? std::string("OTP") : snapshot.issuer;
    canvas.drawString(clipToWidth(canvas, title, 120).c_str(), Margin, 8);

    canvas.setTextDatum(lgfx::textdatum_t::top_right);
    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextColor(ColorMuted, ColorBackground);
    char header[32];
    if (snapshot.count > 1) {
        std::snprintf(header, sizeof(header), "%u/%u  A:det", static_cast<unsigned>(snapshot.index + 1),
                      static_cast<unsigned>(snapshot.count));
    } else {
        std::snprintf(header, sizeof(header), page == OtpPage::Code ? "A:detail" : "A:code");
    }
    canvas.drawString(header, ScreenWidth - Margin, 12);

    if (!snapshot.hasSecret) {
        drawNoSecret(canvas);
        return;
    }

    if (page == OtpPage::Code) {
        drawCodePage(canvas, snapshot);
    } else {
        drawDetailPage(canvas, snapshot);
    }
}

void OtpView::drawNoSecret(lgfx::LGFX_Sprite& canvas)
{
    canvas.setTextDatum(lgfx::textdatum_t::middle_center);
    canvas.setFont(&fonts::FreeSansBold18pt7b);
    canvas.setTextColor(ColorWarning, ColorBackground);
    canvas.drawString("NO KEY", ScreenWidth / 2, 96);

    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextColor(ColorMuted, ColorBackground);
    canvas.drawString("add a token with otp_tool", ScreenWidth / 2, 136);
    canvas.drawString("over USB", ScreenWidth / 2, 156);
}

void OtpView::drawTimeWarning(lgfx::LGFX_Sprite& canvas)
{
    canvas.fillRect(0, ScreenHeight - 26, ScreenWidth, 26, 0x31A6);
    canvas.setTextDatum(lgfx::textdatum_t::middle_center);
    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextColor(ColorWarning, 0x31A6);
    canvas.drawString("TIME NOT SYNCED - run otp_tool", ScreenWidth / 2, ScreenHeight - 13);
}

void OtpView::drawCodePage(lgfx::LGFX_Sprite& canvas, const otp::Snapshot& snapshot)
{
    char code[16];
    std::snprintf(code, sizeof(code), "%0*u", static_cast<int>(snapshot.digits),
                  static_cast<unsigned>(snapshot.code));

    // Group 6 digits as 3+3 and 8 digits as 4+4 so they can be read out in chunks.
    char grouped[24] = {};
    if (snapshot.digits == 6) {
        std::snprintf(grouped, sizeof(grouped), "%.3s %.3s", code, code + 3);
    } else if (snapshot.digits == 8) {
        std::snprintf(grouped, sizeof(grouped), "%.4s %.4s", code, code + 4);
    } else {
        std::snprintf(grouped, sizeof(grouped), "%s", code);
    }

    const bool warn = snapshot.epoch < 0;
    canvas.setTextDatum(lgfx::textdatum_t::middle_center);
    const lgfx::IFont* code_font = snapshot.digits > 6
                                       ? static_cast<const lgfx::IFont*>(&fonts::FreeSansBold18pt7b)
                                       : static_cast<const lgfx::IFont*>(&fonts::FreeSansBold24pt7b);
    canvas.setFont(code_font);
    canvas.setTextColor(warn ? ColorMuted : ColorText, ColorBackground);
    canvas.drawString(grouped, ScreenWidth / 2, 92);

    // Countdown bar
    const int bar_x = Margin;
    const int bar_y = 134;
    const int bar_w = ScreenWidth - Margin * 2;
    const int bar_h = 10;
    canvas.fillRoundRect(bar_x, bar_y, bar_w, bar_h, 5, ColorTrack);

    const std::uint32_t period = snapshot.period == 0 ? 30 : snapshot.period;
    std::uint32_t remaining     = snapshot.remaining;
    if (remaining > period) {
        remaining = period;
    }
    const int filled = static_cast<int>((static_cast<std::uint64_t>(bar_w) * remaining) / period);
    if (filled > 0) {
        canvas.fillRoundRect(bar_x, bar_y, filled, bar_h, 5, urgencyColor(remaining));
    }

    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextDatum(lgfx::textdatum_t::top_left);
    canvas.setTextColor(ColorMuted, ColorBackground);
    char remaining_text[16];
    std::snprintf(remaining_text, sizeof(remaining_text), "%us", static_cast<unsigned>(remaining));
    canvas.drawString(remaining_text, Margin, bar_y + bar_h + 8);

    canvas.setTextDatum(lgfx::textdatum_t::top_right);
    char spec_text[32];
    std::snprintf(spec_text, sizeof(spec_text), "%u位 / %us", static_cast<unsigned>(snapshot.digits),
                  static_cast<unsigned>(period));
    canvas.drawString(spec_text, ScreenWidth - Margin, bar_y + bar_h + 8);

    // Account under the code, then the device clock.
    canvas.setTextDatum(lgfx::textdatum_t::top_center);
    const std::string account = snapshot.account.empty() ? snapshot.issuer : snapshot.account;
    if (!account.empty()) {
        canvas.setTextColor(ColorText, ColorBackground);
        canvas.drawString(clipToWidth(canvas, account, ScreenWidth - Margin * 2).c_str(), ScreenWidth / 2,
                          bar_y + bar_h + 30);
    }

    char clock[32];
    std::snprintf(clock, sizeof(clock), "%02u:%02u:%02u", static_cast<unsigned>(snapshot.hour),
                  static_cast<unsigned>(snapshot.minute), static_cast<unsigned>(snapshot.second));
    canvas.setTextColor(ColorMuted, ColorBackground);
    canvas.drawString(clock, ScreenWidth / 2, bar_y + bar_h + 52);

    if (!snapshot.timeSynced || !snapshot.rtcValid) {
        drawTimeWarning(canvas);
    }
}

void OtpView::drawDetailPage(lgfx::LGFX_Sprite& canvas, const otp::Snapshot& snapshot)
{
    canvas.setTextDatum(lgfx::textdatum_t::top_left);
    canvas.setFont(&fonts::FreeSans9pt7b);

    int y = 40;
    const int line_height = 20;
    char line[64];

    auto label = [&](const char* name, const std::string& value, std::uint32_t value_color) {
        canvas.setTextColor(ColorMuted, ColorBackground);
        canvas.drawString(name, Margin, y);
        canvas.setTextColor(value_color, ColorBackground);
        canvas.setTextDatum(lgfx::textdatum_t::top_right);
        canvas.drawString(clipToWidth(canvas, value, ScreenWidth - Margin * 2 - 60).c_str(), ScreenWidth - Margin, y);
        canvas.setTextDatum(lgfx::textdatum_t::top_left);
        y += line_height;
    };

    char slot[24];
    std::snprintf(slot, sizeof(slot), "%u / %u", static_cast<unsigned>(snapshot.index + 1),
                  static_cast<unsigned>(snapshot.count));
    label("token", slot, ColorAccent);
    label("issuer", snapshot.issuer.empty() ? "-" : snapshot.issuer, ColorText);
    label("account", snapshot.account.empty() ? "-" : snapshot.account, ColorText);

    std::snprintf(line, sizeof(line), "%u / %us", static_cast<unsigned>(snapshot.digits),
                  static_cast<unsigned>(snapshot.period));
    label("code", line, ColorText);

    snprintf(line, sizeof(line), "%s", snapshot.algorithm == otp::Algorithm::Sha256 ? "sha256" : "sha1");
    label("algo", line, ColorMuted);

    std::snprintf(line, sizeof(line), "%u bytes", static_cast<unsigned>(snapshot.secretLength));
    label("secret", line, ColorMuted);

    std::snprintf(line, sizeof(line), "%s", snapshot.timeSynced ? "synced" : "NOT synced");
    label("time", line, snapshot.timeSynced ? ColorAccent : ColorWarning);

    std::snprintf(line, sizeof(line), "%02u:%02u:%02u", static_cast<unsigned>(snapshot.hour),
                  static_cast<unsigned>(snapshot.minute), static_cast<unsigned>(snapshot.second));
    label("clock", line, snapshot.rtcValid ? ColorText : ColorWarning);

    canvas.setTextDatum(lgfx::textdatum_t::top_center);
    canvas.setTextColor(ColorMuted, ColorBackground);
    canvas.drawString("B/C: token   A: code   Home: exit", ScreenWidth / 2, ScreenHeight - 18);
}

}  // namespace view
