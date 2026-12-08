/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include "otp_console.h"

#include "otp_store.h"

#include <blehid/ble_hid.h>
#include <pwd/pwd_store.h>

#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <mooncake_log.h>

namespace otp {

namespace {

constexpr char Tag[]                = "OTP-CONSOLE";
constexpr char ReplyPrefix[]        = "#OTP ";
constexpr std::uint32_t ProtoVersion = 2;  // 2: token list (ADD/DEL/SELECT/LIST)
constexpr std::size_t MaxLineLength  = 512;
constexpr std::uint32_t TaskStackSize = 6144;
constexpr UBaseType_t TaskPriority    = 3;

std::atomic<bool> g_show_request{false};

void reply(const char* format, ...)
{
    std::printf("%s", ReplyPrefix);
    va_list arguments;
    va_start(arguments, format);
    std::vprintf(format, arguments);
    va_end(arguments);
    std::printf("\r\n");
    std::fflush(stdout);
}

std::string toUpper(std::string value)
{
    for (char& character : value) {
        character = static_cast<char>(std::toupper(static_cast<unsigned char>(character)));
    }
    return value;
}

const char* algorithmName(Algorithm algorithm)
{
    return algorithm == Algorithm::Sha256 ? "sha256" : "sha1";
}

std::string urlDecode(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t index = 0; index < text.size(); ++index) {
        const char character = text[index];
        if (character == '+') {
            out.push_back(' ');
            continue;
        }
        if (character == '%' && index + 2 < text.size()) {
            const auto hex = [](char value) -> int {
                if (value >= '0' && value <= '9') return value - '0';
                if (value >= 'a' && value <= 'f') return value - 'a' + 10;
                if (value >= 'A' && value <= 'F') return value - 'A' + 10;
                return -1;
            };
            const int high = hex(text[index + 1]);
            const int low  = hex(text[index + 2]);
            if (high >= 0 && low >= 0) {
                out.push_back(static_cast<char>((high << 4) | low));
                index += 2;
                continue;
            }
        }
        out.push_back(character);
    }
    return out;
}

std::string urlEncode(const std::string& text)
{
    static const char* Hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size());
    for (const unsigned char character : text) {
        const bool unreserved = (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z') ||
                                (character >= '0' && character <= '9') || character == '-' || character == '_' ||
                                character == '.' || character == '~';
        if (unreserved) {
            out.push_back(static_cast<char>(character));
            continue;
        }
        out.push_back('%');
        out.push_back(Hex[(character >> 4) & 0x0f]);
        out.push_back(Hex[character & 0x0f]);
    }
    return out;
}

std::vector<std::string> tokenize(const std::string& line)
{
    std::vector<std::string> tokens;
    std::string current;
    for (const char character : line) {
        if (character == ' ' || character == '\t' || character == '\r' || character == '\n') {
            if (!current.empty()) {
                tokens.push_back(current);
                current.clear();
            }
            continue;
        }
        current.push_back(character);
    }
    if (!current.empty()) {
        tokens.push_back(current);
    }
    return tokens;
}

// "name=value" options shared by ADD and KEY; bare tokens are concatenated into the
// Base32 secret so grouped secrets ("JBSW Y3DP ...") still work.
struct ParsedKeyArgs {
    std::string secret;
    KeyParams params;
    std::string issuer;
    std::string account;
};

bool parseKeyArgs(const std::vector<std::string>& arguments, std::size_t first, ParsedKeyArgs& parsed,
                  std::string& error)
{
    for (std::size_t index = first; index < arguments.size(); ++index) {
        const std::string& token = arguments[index];
        const std::size_t equals = token.find('=');
        if (equals == std::string::npos) {
            parsed.secret += token;
            continue;
        }

        const std::string name  = toUpper(token.substr(0, equals));
        const std::string value = token.substr(equals + 1);
        char* end               = nullptr;
        const long number       = std::strtol(value.c_str(), &end, 10);
        const bool is_number    = end != nullptr && *end == '\0' && !value.empty();

        if (name == "DIGITS") {
            if (!is_number || number < 6 || number > 8) {
                error = "digits must be 6..8";
                return false;
            }
            parsed.params.digits = static_cast<std::uint8_t>(number);
        } else if (name == "PERIOD") {
            if (!is_number || number < 15 || number > 300) {
                error = "period must be 15..300";
                return false;
            }
            parsed.params.period = static_cast<std::uint16_t>(number);
        } else if (name == "ALGO" || name == "ALGORITHM") {
            const std::string algorithm = toUpper(value);
            if (algorithm == "SHA1") {
                parsed.params.algorithm = Algorithm::Sha1;
            } else if (algorithm == "SHA256") {
                parsed.params.algorithm = Algorithm::Sha256;
            } else {
                error = "algo must be sha1 or sha256";
                return false;
            }
        } else if (name == "ISSUER") {
            parsed.issuer = urlDecode(value);
        } else if (name == "ACCOUNT" || name == "LABEL") {
            parsed.account = urlDecode(value);
        } else {
            error = "unknown option " + name;
            return false;
        }
    }

    if (parsed.secret.empty()) {
        error = "missing Base32 secret";
        return false;
    }
    return true;
}

void handleStatus()
{
    const Snapshot snapshot = otp::snapshot();
    char code_buffer[16];
    std::snprintf(code_buffer, sizeof(code_buffer), "%0*u", static_cast<int>(snapshot.digits),
                  static_cast<unsigned>(snapshot.code));

    reply("OK STATUS proto=%u key=%d count=%u index=%u issuer=%s account=%s digits=%u period=%u algo=%s tset=%d "
          "rtc=%d epoch=%lld code=%s remain=%u clock=%04u-%02u-%02uT%02u:%02u:%02u secret_bytes=%u",
          static_cast<unsigned>(ProtoVersion), snapshot.hasSecret ? 1 : 0, static_cast<unsigned>(snapshot.count),
          static_cast<unsigned>(snapshot.index), urlEncode(snapshot.issuer).c_str(),
          urlEncode(snapshot.account).c_str(), static_cast<unsigned>(snapshot.digits),
          static_cast<unsigned>(snapshot.period), algorithmName(snapshot.algorithm), snapshot.timeSynced ? 1 : 0,
          snapshot.rtcValid ? 1 : 0, static_cast<long long>(snapshot.epoch), snapshot.hasSecret ? code_buffer : "-",
          static_cast<unsigned>(snapshot.remaining), static_cast<unsigned>(snapshot.year),
          static_cast<unsigned>(snapshot.month), static_cast<unsigned>(snapshot.day),
          static_cast<unsigned>(snapshot.hour), static_cast<unsigned>(snapshot.minute),
          static_cast<unsigned>(snapshot.second), static_cast<unsigned>(snapshot.secretLength));
}

void handleCode()
{
    const Snapshot snapshot = otp::snapshot();
    if (!snapshot.hasSecret) {
        reply("ERR NO_KEY");
        return;
    }
    if (snapshot.epoch < 0) {
        reply("ERR NO_TIME");
        return;
    }
    char code_buffer[16];
    std::snprintf(code_buffer, sizeof(code_buffer), "%0*u", static_cast<int>(snapshot.digits),
                  static_cast<unsigned>(snapshot.code));
    reply("OK CODE code=%s remain=%u epoch=%lld index=%u", code_buffer, static_cast<unsigned>(snapshot.remaining),
          static_cast<long long>(snapshot.epoch), static_cast<unsigned>(snapshot.index));
}

void handleList()
{
    const std::vector<TokenInfo> tokens = otp::listTokens();
    const Snapshot snapshot             = otp::snapshot();

    reply("OK LIST count=%u sel=%u", static_cast<unsigned>(tokens.size()), static_cast<unsigned>(snapshot.index));
    if (tokens.empty()) {
        return;
    }

    std::string items;
    for (std::size_t index = 0; index < tokens.size(); ++index) {
        if (!items.empty()) {
            items.push_back(';');
        }
        items += std::to_string(index);
        items.push_back(':');
        items += urlEncode(tokens[index].issuer);
        items.push_back('|');
        items += urlEncode(tokens[index].account);
        items.push_back('|');
        items += std::to_string(tokens[index].digits);
        items.push_back('|');
        items += std::to_string(tokens[index].period);
        items.push_back('|');
        items += algorithmName(tokens[index].algorithm);
    }
    reply("OK ITEMS items=%s", items.c_str());
}

void handleTime(const std::vector<std::string>& arguments)
{
    if (arguments.size() < 2) {
        reply("ERR ARG <epoch_seconds>");
        return;
    }

    char* end             = nullptr;
    const long long value = std::strtoll(arguments[1].c_str(), &end, 10);
    if (end == nullptr || *end != '\0') {
        reply("ERR ARG epoch must be an integer");
        return;
    }

    std::string error;
    if (!otp::applyEpoch(static_cast<std::int64_t>(value), error)) {
        reply("ERR TIME %s", error.c_str());
        return;
    }
    reply("OK TIME epoch=%lld tset=1", value);
}

void handleKey(const std::vector<std::string>& arguments, bool replace_all)
{
    ParsedKeyArgs parsed;
    std::string error;
    if (!parseKeyArgs(arguments, 1, parsed, error)) {
        reply("ERR ARG %s", error.c_str());
        return;
    }

    if (replace_all) {
        if (!otp::replaceWithSingle(parsed.secret, parsed.params, error)) {
            reply("ERR KEY %s", error.c_str());
            return;
        }
        reply("OK KEY count=1 sel=0 digits=%u period=%u algo=%s", static_cast<unsigned>(parsed.params.digits),
              static_cast<unsigned>(parsed.params.period), algorithmName(parsed.params.algorithm));
        return;
    }

    std::size_t added = 0;
    if (!otp::addToken(parsed.secret, parsed.params, parsed.issuer, parsed.account, error, added)) {
        reply("ERR ADD %s", error.c_str());
        return;
    }
    const Snapshot snapshot = otp::snapshot();
    reply("OK ADD index=%u count=%u sel=%u", static_cast<unsigned>(added), static_cast<unsigned>(snapshot.count),
          static_cast<unsigned>(snapshot.index));
}

void handleIndexCommand(const std::vector<std::string>& arguments, bool remove)
{
    if (arguments.size() < 2) {
        reply("ERR ARG <index>");
        return;
    }
    char* end            = nullptr;
    const long long value = std::strtoll(arguments[1].c_str(), &end, 10);
    if (end == nullptr || *end != '\0' || value < 0) {
        reply("ERR ARG index must be a non-negative integer");
        return;
    }

    std::string error;
    if (remove) {
        if (!otp::removeToken(static_cast<std::size_t>(value), error)) {
            reply("ERR DEL %s", error.c_str());
            return;
        }
    } else if (!otp::selectToken(static_cast<std::size_t>(value), error)) {
        reply("ERR SELECT %s", error.c_str());
        return;
    }

    const Snapshot snapshot = otp::snapshot();
    reply("OK %s count=%u sel=%u", remove ? "DEL" : "SELECT", static_cast<unsigned>(snapshot.count),
          static_cast<unsigned>(snapshot.index));
}

void handleLine(const std::string& line)
{
    std::vector<std::string> tokens = tokenize(line);
    if (tokens.empty()) {
        return;
    }

    // "BLE ..." / "KBD ..." belong to the Bluetooth keyboard module; "PWD ..." to the
    // password vault.
    if (ble_hid::handleConsoleCommand(tokens)) {
        return;
    }
    if (pwd::handleConsoleCommand(tokens)) {
        return;
    }

    std::size_t first = 0;
    if (toUpper(tokens[0]) == "OTP") {
        first = 1;
        if (tokens.size() == 1) {
            reply("ERR MISSING_COMMAND (try: OTP HELP)");
            return;
        }
    }

    const std::string command = toUpper(tokens[first]);
    // Handlers index arguments from 1, so element 0 must be the command itself.
    const std::vector<std::string> arguments(tokens.begin() + static_cast<std::ptrdiff_t>(first), tokens.end());

    if (command == "PING") {
        reply("OK PONG proto=%u", static_cast<unsigned>(ProtoVersion));
    } else if (command == "STATUS") {
        handleStatus();
    } else if (command == "CODE") {
        handleCode();
    } else if (command == "TYPE") {
        // Type the current code over the Bluetooth keyboard: handy on sites that only
        // accept the 6 digits (no Enter is sent).
        const Snapshot snapshot = otp::snapshot();
        if (!snapshot.hasSecret) {
            reply("ERR NO_KEY");
        } else if (snapshot.epoch < 0) {
            reply("ERR NO_TIME");
        } else {
            char code_buffer[16];
            std::snprintf(code_buffer, sizeof(code_buffer), "%0*u", static_cast<int>(snapshot.digits),
                          static_cast<unsigned>(snapshot.code));
            std::string error;
            if (!ble_hid::typeAsync(code_buffer, error)) {
                reply("ERR TYPE %s", error.c_str());
            } else {
                reply("OK TYPE code=%s remain=%u", code_buffer, static_cast<unsigned>(snapshot.remaining));
            }
        }
    } else if (command == "LIST") {
        handleList();
    } else if (command == "TIME" || command == "SETTIME") {
        handleTime(arguments);
    } else if (command == "ADD") {
        handleKey(arguments, false);
    } else if (command == "KEY" || command == "SECRET" || command == "SETKEY") {
        // Shortcut: wipe the list and keep a single unnamed token.
        handleKey(arguments, true);
    } else if (command == "DEL" || command == "REMOVE") {
        handleIndexCommand(arguments, true);
    } else if (command == "SELECT") {
        handleIndexCommand(arguments, false);
    } else if (command == "CLEAR" || command == "CLEARKEY") {
        otp::clearTokens();
        reply("OK CLEAR count=0 sel=0");
    } else if (command == "SHOW") {
        g_show_request.store(true);
        reply("OK SHOW");
    } else if (command == "HELP") {
        reply("OK HELP cmds=PING,STATUS,CODE,TYPE,LIST,TIME<epoch>,ADD<base32>[issuer=][account=][digits=][period=][algo=],"
              "KEY<base32>,DEL<index>,SELECT<index>,CLEAR,SHOW,HELP");
    } else {
        reply("ERR UNKNOWN %s", command.c_str());
    }
}

void consoleTask(void*)
{
    mclog::tagInfo(Tag, "console ready, prefix replies with %s", ReplyPrefix);

    // Assemble lines byte-by-byte instead of using fgets(): the USB-Serial/JTAG VFS is
    // non-blocking, so fgets() returns a *partial* line as soon as the RX buffer runs
    // dry. That used to split long commands (e.g. "OTP ADD ... issuer=" + rest) into
    // two bogus commands. Here a read returning nothing just means "wait for more".
    std::string line;
    line.reserve(64);
    while (true) {
        const int character = std::getchar();
        if (character == EOF) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (character == '\n') {
            handleLine(line);
            line.clear();
            continue;
        }
        if (character == '\r') {
            continue;
        }
        if (line.size() + 1 >= MaxLineLength) {
            // Runaway line: drop it rather than feeding a truncated command to the parser.
            mclog::tagError(Tag, "command line too long, dropped");
            line.clear();
            continue;
        }
        line.push_back(static_cast<char>(character));
    }
}

}  // namespace

void startConsole()
{
    xTaskCreate(consoleTask, "otp_console", TaskStackSize, nullptr, TaskPriority, nullptr);
}

bool consumeShowRequest()
{
    return g_show_request.exchange(false);
}

}  // namespace otp
