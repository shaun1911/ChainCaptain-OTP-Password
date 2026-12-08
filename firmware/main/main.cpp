/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include <apps/apps.h>
#include <blehid/ble_hid.h>
#include <cstdint>
#include <hal/hal.h>
#include <mooncake.h>
#include <mooncake_log.h>
#include <memory>
#include <otp/otp_console.h>
#include <otp/otp_store.h>
#include <pwd/pwd_store.h>
#include <smooth_ui_toolkit.hpp>
#include <uitk/short_namespace.hpp>

using namespace mooncake;

extern "C" void app_main(void)
{
    mclog::set_level(mclog::level_info);
    mclog::set_time_format(mclog::time_format_unix_milliseconds);

    GetHAL().init();

    // OTP runs independently of the UI: the console task must keep accepting
    // provisioning and time-sync commands even while another app is open.
    otp::init();
    otp::startConsole();
    pwd::init();

    // BLE HID keyboard for the password manager. It shares the 2.4 GHz radio with
    // Wi-Fi but leaves USB alone, so flashing/charging keep working unchanged.
    // Started after the first UI frame: the BT controller grabs a lot of internal
    // DMA-capable RAM, and M5GFX needs its SPI DMA queue allocated first.

    uitk::ui_hal::on_delay([](std::uint32_t ms) { GetHAL().delay(ms); });
    uitk::ui_hal::on_get_tick([]() { return GetHAL().millis(); });

    GetMooncake().installApp(std::make_unique<AppLauncher>());
    GetMooncake().installApp(std::make_unique<AppChainIot>());
    GetMooncake().installApp(std::make_unique<AppPomodoroTimer>());
    GetMooncake().installApp(std::make_unique<AppImuBubbleLevel>());
    GetMooncake().installApp(std::make_unique<AppIrCopy>());
    const int otp_app_id = GetMooncake().installApp(std::make_unique<AppOtp>());
    const int pwd_app_id = GetMooncake().installApp(std::make_unique<AppPwd>());
    const int bt_app_id  = GetMooncake().installApp(std::make_unique<AppBt>());
    GetMooncake().installApp(std::make_unique<AppRecorder>());
    GetMooncake().installApp(std::make_unique<AppSettings>());

    bool ble_started = false;

    while (true) {
        GetHAL().feedTheDog();

        // "OTP SHOW" over the console brings the code screen forward. Consumed here,
        // in the UI task, because opening an app from the console task would race.
        if (otp::consumeShowRequest() && otp_app_id >= 0) {
            GetMooncake().openApp(otp_app_id);
        }
        if (pwd::consumeShowRequest() && pwd_app_id >= 0) {
            GetMooncake().openApp(pwd_app_id);
        }
        if (ble_hid::consumeShowRequest() && bt_app_id >= 0) {
            GetMooncake().openApp(bt_app_id);
        }

        GetMooncake().update();

        // Only after the first frame: by then M5GFX owns its SPI DMA queue, so the BT
        // controller cannot starve the display allocator.
        if (!ble_started) {
            ble_started = true;
            ble_hid::init();
        }
    }
}
