/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include "otp_totp.h"

#include <mbedtls/md.h>

namespace otp {

namespace {

constexpr char Base32Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
constexpr std::uint32_t MinimumDigits = 4;
constexpr std::uint32_t MaximumDigits = 8;

std::uint32_t decimalModulus(std::uint8_t digits)
{
    std::uint32_t modulus = 1;
    for (std::uint32_t index = 0; index < digits; ++index) {
        modulus *= 10U;
    }
    return modulus;
}

int toBase32Value(char character)
{
    if (character >= 'A' && character <= 'Z') {
        return character - 'A';
    }
    if (character >= 'a' && character <= 'z') {
        return character - 'a';
    }
    if (character >= '2' && character <= '7') {
        return character - '2' + 26;
    }
    return -1;
}

// RFC 4226 section 5.3 dynamic truncation over the raw HMAC digest.
std::uint32_t truncate(const unsigned char* digest, std::size_t digest_length, std::uint8_t digits)
{
    if (digest_length < 4) {
        return 0;
    }
    const std::size_t offset = static_cast<std::size_t>(digest[digest_length - 1] & 0x0fU);
    if (offset + 4 > digest_length) {
        return 0;
    }

    const std::uint32_t binary = ((static_cast<std::uint32_t>(digest[offset]) & 0x7fU) << 24U) |
                                 (static_cast<std::uint32_t>(digest[offset + 1]) << 16U) |
                                 (static_cast<std::uint32_t>(digest[offset + 2]) << 8U) |
                                 static_cast<std::uint32_t>(digest[offset + 3]);
    return binary % decimalModulus(digits);
}

}  // namespace

bool decodeBase32(std::string_view text, std::uint8_t* output, std::size_t capacity, std::size_t& out_length)
{
    out_length = 0;

    std::uint32_t accumulator = 0;
    std::uint32_t bits        = 0;
    std::size_t produced      = 0;

    for (const char character : text) {
        if (character == ' ' || character == '-' || character == '=' || character == '\t') {
            continue;
        }

        const int value = toBase32Value(character);
        if (value < 0) {
            return false;
        }

        accumulator = (accumulator << 5U) | static_cast<std::uint32_t>(value);
        bits += 5U;
        if (bits >= 8U) {
            bits -= 8U;
            if (produced >= capacity) {
                return false;
            }
            if (output != nullptr) {
                output[produced] = static_cast<std::uint8_t>((accumulator >> bits) & 0xffU);
            }
            ++produced;
        }
    }

    // A trailing group that carries fewer than 5 meaningful bits is Base32 padding noise.
    if (bits >= 5U) {
        return false;
    }
    if (produced == 0) {
        return false;
    }

    out_length = produced;
    return true;
}

std::string encodeBase32(const std::uint8_t* data, std::size_t length)
{
    if (data == nullptr || length == 0) {
        return {};
    }

    std::string encoded;
    encoded.reserve((length * 8 + 4) / 5);

    std::uint32_t accumulator = 0;
    std::uint32_t bits        = 0;
    for (std::size_t index = 0; index < length; ++index) {
        accumulator = (accumulator << 8U) | data[index];
        bits += 8U;
        while (bits >= 5U) {
            bits -= 5U;
            encoded.push_back(Base32Alphabet[(accumulator >> bits) & 0x1fU]);
        }
    }
    if (bits > 0) {
        encoded.push_back(Base32Alphabet[(accumulator << (5U - bits)) & 0x1fU]);
    }
    return encoded;
}

std::uint32_t generateHotp(const Config& config, std::uint64_t counter)
{
    if (!config.hasSecret()) {
        return 0;
    }

    std::uint8_t digits = config.digits;
    if (digits < MinimumDigits) {
        digits = MinimumDigits;
    } else if (digits > MaximumDigits) {
        digits = MaximumDigits;
    }

    const mbedtls_md_type_t md_type =
        config.algorithm == Algorithm::Sha256 ? MBEDTLS_MD_SHA256 : MBEDTLS_MD_SHA1;
    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(md_type);
    if (info == nullptr) {
        return 0;
    }

    unsigned char message[8] = {};
    for (std::uint32_t index = 0; index < 8; ++index) {
        message[7U - index] = static_cast<unsigned char>((counter >> (index * 8U)) & 0xffU);
    }

    unsigned char digest[MBEDTLS_MD_MAX_SIZE] = {};
    const int result = mbedtls_md_hmac(info, config.secret.data(), config.length, message, sizeof(message), digest);
    if (result != 0) {
        return 0;
    }

    return truncate(digest, mbedtls_md_get_size(info), digits);
}

std::uint32_t generateTotp(const Config& config, std::int64_t epoch_seconds)
{
    const std::uint32_t period = config.period == 0 ? 30 : config.period;
    if (epoch_seconds < 0) {
        return 0;
    }
    return generateHotp(config, static_cast<std::uint64_t>(epoch_seconds) / period);
}

std::uint32_t remainingSeconds(const Config& config, std::int64_t epoch_seconds)
{
    const std::uint32_t period = config.period == 0 ? 30 : config.period;
    if (epoch_seconds < 0) {
        return period;
    }
    const std::uint32_t elapsed = static_cast<std::uint64_t>(epoch_seconds) % period;
    const std::uint32_t left    = period - elapsed;
    return left == 0 ? period : left;
}

}  // namespace otp
