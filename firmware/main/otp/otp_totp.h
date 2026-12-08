/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace otp {

// Longest authenticator secret we accept (160 bit SHA1 secrets are 32 Base32 chars).
inline constexpr std::size_t MaxSecretLength = 64;

enum class Algorithm : std::uint8_t {
    Sha1   = 0,
    Sha256 = 1,
};

struct Config {
    std::array<std::uint8_t, MaxSecretLength> secret = {};
    std::size_t length                               = 0;
    std::uint8_t digits                              = 6;
    std::uint16_t period                             = 30;
    Algorithm algorithm                              = Algorithm::Sha1;

    bool hasSecret() const
    {
        return length > 0;
    }
};

// RFC 4648 Base32 -> raw bytes. Case-insensitive; spaces, '-' and '=' padding are skipped.
// Returns false on an invalid character or when the payload does not fit in `capacity`.
bool decodeBase32(std::string_view text, std::uint8_t* output, std::size_t capacity, std::size_t& out_length);

// Raw bytes -> RFC 4648 Base32 without padding. Used to persist secrets as text.
std::string encodeBase32(const std::uint8_t* data, std::size_t length);

// RFC 4226 HOTP for an explicit counter value.
std::uint32_t generateHotp(const Config& config, std::uint64_t counter);

// RFC 6238 TOTP at `epoch_seconds` (Unix time, UTC).
std::uint32_t generateTotp(const Config& config, std::int64_t epoch_seconds);

// Seconds left in the current TOTP window, in [1, period].
std::uint32_t remainingSeconds(const Config& config, std::int64_t epoch_seconds);

}  // namespace otp
