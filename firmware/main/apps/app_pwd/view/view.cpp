/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include "view.h"

#include <M5GFX.h>
#include <blehid/ble_hid.h>
#include <cstdio>
#include <hal/hal.h>

namespace view {

namespace {

constexpr std::uint32_t ColorBackground = 0x000000;
constexpr std::uint32_t ColorText       = 0xFFFFFF;
constexpr std::uint32_t ColorMuted      = 0x7BEF;
constexpr std::uint32_t ColorAccent     = 0x5A9B;  // steel blue, matches the icon
constexpr std::uint32_t ColorWarning    = 0xFD20;
constexpr std::uint32_t ColorSelected   = 0x1A52;

constexpr int ScreenWidth  = 240;
constexpr int ScreenHeight = 240;
constexpr int Margin       = 10;
constexpr int RowHeight    = 30;
constexpr int VisibleRows  = 5;

// The GFX fonts only carry Latin glyphs, so non-ASCII names would render as boxes.
std::string asciiOnly(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (const char character : text) {
        const unsigned char code = static_cast<unsigned char>(character);
        out.push_back(code >= 0x20 && code < 0x7f ? character : '?');
    }
    return out;
}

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

std::size_t hashEntries(const std::vector<pwd::Entry>& entries, std::size_t selected)
{
    std::size_t hash = 1469598103934665603ULL;
    const auto mix   = [&hash](std::size_t value) {
        hash ^= value;
        hash *= 1099511628211ULL;
    };
    mix(selected);
    for (const pwd::Entry& entry : entries) {
        for (const char character : entry.name) {
            mix(static_cast<unsigned char>(character));
        }
        for (const char character : entry.username) {
            mix(static_cast<unsigned char>(character));
        }
        mix(entry.login_mode ? 1 : 0);
    }
    return hash;
}

}  // namespace

void PwdView::init()
{
    _dirty   = true;
    _status.clear();
    _status_error = false;
}

void PwdView::setStatus(const std::string& message, bool is_error)
{
    _status       = message;
    _status_error = is_error;
    _dirty        = true;
}

void PwdView::render(const std::vector<pwd::Entry>& entries, std::size_t selected, bool force)
{
    const std::size_t hash = hashEntries(entries, selected);
    const bool changed     = force || _dirty || hash != _last_hash || entries.size() != _last_count ||
                         selected != _last_selected;
    if (!changed) {
        return;
    }

    auto& canvas = GetHAL().gfxCanvas();
    draw(canvas, entries, selected);
    GetHAL().presentGfx();

    _dirty         = false;
    _last_hash     = hash;
    _last_count    = entries.size();
    _last_selected = selected;
}

void PwdView::draw(lgfx::LGFX_Sprite& canvas, const std::vector<pwd::Entry>& entries, std::size_t selected)
{
    canvas.fillScreen(ColorBackground);

    // Header
    canvas.setTextDatum(lgfx::textdatum_t::top_left);
    canvas.setFont(&fonts::FreeSansBold12pt7b);
    canvas.setTextColor(ColorText, ColorBackground);
    canvas.drawString("PASSWORDS", Margin, 6);

    canvas.setTextDatum(lgfx::textdatum_t::top_right);
    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextColor(ColorMuted, ColorBackground);
    char counter[16];
    std::snprintf(counter, sizeof(counter), "%u/%u", static_cast<unsigned>(selected + 1),
                  static_cast<unsigned>(entries.size()));
    canvas.drawString(entries.empty() ? "0/0" : counter, ScreenWidth - Margin, 10);

    if (entries.empty()) {
        drawEmpty(canvas);
        drawFooter(canvas);
        return;
    }

    // Scrolling window around the selection.
    std::size_t first = 0;
    if (selected >= VisibleRows) {
        first = selected - VisibleRows + 1;
    }
    if (first + VisibleRows > entries.size()) {
        first = entries.size() > VisibleRows ? entries.size() - VisibleRows : 0;
    }

    int y = 32;
    for (std::size_t index = first; index < entries.size() && index < first + VisibleRows; ++index, y += RowHeight) {
        const bool is_selected = index == selected;
        if (is_selected) {
            canvas.fillRoundRect(Margin - 4, y - 2, ScreenWidth - (Margin - 4) * 2, RowHeight - 4, 6, ColorSelected);
        }

        canvas.setTextDatum(lgfx::textdatum_t::top_left);
        canvas.setFont(&fonts::FreeSansBold9pt7b);
        canvas.setTextColor(is_selected ? ColorText : ColorMuted, is_selected ? ColorSelected : ColorBackground);
        const std::string name = asciiOnly(entries[index].name.empty() ? "(unnamed)" : entries[index].name);
        canvas.drawString(clipToWidth(canvas, name, 150).c_str(), Margin + 4, y);

        canvas.setFont(&fonts::FreeSans9pt7b);
        canvas.setTextColor(is_selected ? ColorMuted : 0x6B4D,
                            is_selected ? ColorSelected : ColorBackground);
        const std::string account = asciiOnly(entries[index].username);
        canvas.drawString(clipToWidth(canvas, account.empty() ? "-" : account, 150).c_str(), Margin + 4, y + 14);

        canvas.setTextDatum(lgfx::textdatum_t::top_right);
        canvas.setTextColor(is_selected ? ColorAccent : 0x6B4D,
                            is_selected ? ColorSelected : ColorBackground);
        canvas.drawString(entries[index].login_mode ? "login" : "pass", ScreenWidth - Margin, y + 4);
    }

    drawFooter(canvas);
}

void PwdView::drawEmpty(lgfx::LGFX_Sprite& canvas)
{
    canvas.setTextDatum(lgfx::textdatum_t::middle_center);
    canvas.setFont(&fonts::FreeSansBold18pt7b);
    canvas.setTextColor(ColorWarning, ColorBackground);
    canvas.drawString("NO ENTRIES", ScreenWidth / 2, 100);

    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextColor(ColorMuted, ColorBackground);
    canvas.drawString("add entries with otp_tool", ScreenWidth / 2, 136);
}

void PwdView::drawFooter(lgfx::LGFX_Sprite& canvas)
{
    // Status line: typing feedback or the last error.
    canvas.setTextDatum(lgfx::textdatum_t::top_left);
    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextColor(_status_error ? ColorWarning : ColorAccent, ColorBackground);
    if (!_status.empty()) {
        canvas.drawString(clipToWidth(canvas, asciiOnly(_status), ScreenWidth - Margin * 2).c_str(), Margin,
                          ScreenHeight - 44);
    }

    // BLE state + key hints.
    canvas.setTextColor(ble_hid::isConnected() ? ColorAccent : ColorMuted, ColorBackground);
    canvas.drawString(ble_hid::isConnected() ? "BT: connected" : "BT: not paired", Margin, ScreenHeight - 28);

    if (pwd::isLocked()) {
        canvas.setTextDatum(lgfx::textdatum_t::top_center);
        canvas.setTextColor(ColorWarning, ColorBackground);
        canvas.drawString("VAULT LOCKED", ScreenWidth / 2, ScreenHeight - 28);
    }

    canvas.setTextDatum(lgfx::textdatum_t::top_right);
    canvas.setTextColor(ColorMuted, ColorBackground);
    canvas.drawString("A:type B/C:move", ScreenWidth - Margin, ScreenHeight - 28);

    canvas.setTextDatum(lgfx::textdatum_t::top_center);
    canvas.drawString("Home: exit", ScreenWidth / 2, ScreenHeight - 14);
}


void PwdView::renderLock(const std::string& entered, int digit, const std::string& message, bool is_error,
                         bool has_pin)
{
    auto& canvas = GetHAL().gfxCanvas();
    canvas.fillScreen(ColorBackground);

    canvas.setTextDatum(lgfx::textdatum_t::top_left);
    canvas.setFont(&fonts::FreeSansBold12pt7b);
    canvas.setTextColor(ColorText, ColorBackground);
    canvas.drawString("LOCKED", Margin, 6);

    canvas.setTextDatum(lgfx::textdatum_t::top_right);
    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextColor(ColorMuted, ColorBackground);
    canvas.drawString("enter PIN", ScreenWidth - Margin, 10);

    if (!has_pin) {
        canvas.setTextDatum(lgfx::textdatum_t::middle_center);
        canvas.setFont(&fonts::FreeSansBold12pt7b);
        canvas.setTextColor(ColorWarning, ColorBackground);
        canvas.drawString("NO PIN SET", ScreenWidth / 2, 96);
        canvas.setFont(&fonts::FreeSans9pt7b);
        canvas.setTextColor(ColorMuted, ColorBackground);
        canvas.drawString("set one in the desktop tool", ScreenWidth / 2, 126);
        GetHAL().presentGfx();
        return;
    }

    // Four fixed boxes; the active one shows the digit currently under B/C.
    constexpr int BoxWidth = 46;
    constexpr int BoxHeight = 56;
    constexpr int Gap      = 8;
    const int total        = static_cast<int>(pwd::PinLength) * BoxWidth + (static_cast<int>(pwd::PinLength) - 1) * Gap;
    int x                  = (ScreenWidth - total) / 2;
    const int y            = 56;

    for (std::size_t index = 0; index < pwd::PinLength; ++index, x += BoxWidth + Gap) {
        const bool active = index == entered.size();
        canvas.drawRoundRect(x, y, BoxWidth, BoxHeight, 8, active ? ColorAccent : 0x39E7);

        char text[4] = {};
        if (index < entered.size()) {
            text[0] = entered[index];
        } else if (active) {
            text[0] = static_cast<char>('0' + digit);
        } else {
            text[0] = '-';
        }

        canvas.setTextDatum(lgfx::textdatum_t::middle_center);
        canvas.setFont(&fonts::FreeSansBold18pt7b);
        canvas.setTextColor(active ? ColorAccent : (index < entered.size() ? ColorText : ColorMuted), ColorBackground);
        canvas.drawString(text, x + BoxWidth / 2, y + BoxHeight / 2);
    }

    canvas.setTextDatum(lgfx::textdatum_t::top_center);
    canvas.setFont(&fonts::FreeSans9pt7b);
    canvas.setTextColor(is_error ? ColorWarning : ColorAccent, ColorBackground);
    if (!message.empty()) {
        canvas.drawString(message.c_str(), ScreenWidth / 2, 128);
    }

    canvas.setTextColor(ColorMuted, ColorBackground);
    canvas.drawString("A: confirm   B/C: change digit", ScreenWidth / 2, 158);
    canvas.drawString("Home: leave", ScreenWidth / 2, 176);

    GetHAL().presentGfx();
}

}  // namespace view
