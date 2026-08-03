#pragma once

// BinanceAuthenticator.hpp — HMAC-SHA256 request signing for Binance REST API.
//
// Every order request requires:
//   1. A timestamp parameter: "&timestamp=<unix_ms>"
//   2. A signature: "&signature=<hmac_sha256_hex>" over the full query string
//      including the timestamp.
//
// The API secret is loaded from a JSON config file and held in memory for the
// lifetime of this object.  It is never written to logs or error messages.
//
// Config file format (JSON — NEVER commit to git):
//   { "apiKey": "...", "apiSecret": "...", "useTestnet": true }
//
// Implementation in BinanceAuthenticator.cpp.

#include <cstdint>
#include <string>
#include <string_view>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
class BinanceAuthenticator
{
public:
    // Loads API key and secret from the JSON config file at configFilePath.
    // If the file is missing or malformed, isLoaded() returns false and all
    // signing calls return false without modifying the query string.
    explicit BinanceAuthenticator(std::string_view configFilePath);

    // Zeroes the API secret in memory using OPENSSL_cleanse before freeing.
    // Standard std::string destruction leaves the secret in process heap memory;
    // explicit zeroing reduces exposure in core dumps and memory-scan attacks.
    ~BinanceAuthenticator() noexcept;

    // Appends "&timestamp=<unix_ms>&signature=<hmac_sha256_hex>" to queryString.
    // Uses the current wall-clock time for the timestamp.
    // Returns false if isLoaded() is false (config file was not found).
    [[nodiscard]] bool signQueryString(std::string& queryString) const noexcept;

    // Overload for testing: accepts an explicit timestamp instead of the
    // current time.  Allows deterministic unit tests without mocking the clock.
    [[nodiscard]] bool signQueryString(std::string&  queryString,
                                       uint64_t       timestampMs) const noexcept;

    // Returns the API key string for the X-MBX-APIKEY HTTP header.
    [[nodiscard]] std::string_view apiKey() const noexcept;

    // True when the config file was loaded and both apiKey and apiSecret are
    // non-empty.  Must be true before any order can be submitted.
    [[nodiscard]] bool isLoaded() const noexcept;

    // True when useTestnet == true in the config file.
    [[nodiscard]] bool isTestnet() const noexcept;

private:
    std::string apiKey_;
    std::string apiSecret_;
    bool        isLoaded_{ false };
    bool        isTestnet_{ true };  // default to testnet for safety
};

}  // namespace arbitrage::broker
