#include "broker/inc/BinanceAuthenticator.hpp"

// OpenSSL HMAC — confined to this translation unit.
// The rest of the codebase does not know OpenSSL exists for signing.
#include <openssl/hmac.h>
#include <openssl/evp.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

namespace arbitrage::broker {

// ---------------------------------------------------------------------------
// File-local helpers
// ---------------------------------------------------------------------------

namespace {

// Extract the value of a JSON string field: "fieldName": "VALUE"
// Returns empty string if not found.  No external JSON library dependency.
//
// Constraint: the VALUE must be an unescaped JSON string (no backslash
// escapes).  Binance API keys and secrets are always alphanumeric [A-Za-z0-9]
// so they never require escaping.  A config file with an escaped value (e.g.
// an embedded '\"') will produce a truncated or empty result.
std::string extractJsonStringField(const std::string& json,
                                   const char*          fieldName) noexcept
{
    std::string searchKey = "\"";
    searchKey += fieldName;
    searchKey += "\"";

    const std::size_t keyPos = json.find(searchKey);
    if (keyPos == std::string::npos)
        return {};

    // Find the colon after the key.
    const std::size_t colonPos = json.find(':', keyPos + searchKey.size());
    if (colonPos == std::string::npos)
        return {};

    // Find the opening quote of the value.
    const std::size_t openQuote = json.find('"', colonPos + 1u);
    if (openQuote == std::string::npos)
        return {};

    // Find the closing quote.
    const std::size_t closeQuote = json.find('"', openQuote + 1u);
    if (closeQuote == std::string::npos)
        return {};

    return json.substr(openQuote + 1u, closeQuote - openQuote - 1u);
}

// Extract a JSON boolean field: "fieldName": true  or  "fieldName": false
bool extractJsonBoolField(const std::string& json,
                          const char*          fieldName,
                          bool                 defaultValue) noexcept
{
    std::string searchKey = "\"";
    searchKey += fieldName;
    searchKey += "\"";

    const std::size_t keyPos = json.find(searchKey);
    if (keyPos == std::string::npos)
        return defaultValue;

    const std::size_t colonPos = json.find(':', keyPos + searchKey.size());
    if (colonPos == std::string::npos)
        return defaultValue;

    // Skip whitespace after colon.
    std::size_t valuePos = colonPos + 1u;
    while (valuePos < json.size() && (json[valuePos] == ' ' || json[valuePos] == '\t'))
        ++valuePos;

    if (valuePos + 4u <= json.size() && json.substr(valuePos, 4u) == "true")
        return true;
    if (valuePos + 5u <= json.size() && json.substr(valuePos, 5u) == "false")
        return false;

    return defaultValue;
}

// Hex-encode a byte buffer into a destination char array.
// destLength must be at least 2 × srcLength + 1 (for null terminator).
// Uses only the stack — no heap allocation.
void hexEncode(const unsigned char* src, unsigned int srcLength,
               char*                dest) noexcept
{
    static constexpr char kHexDigits[] = "0123456789abcdef";
    for (unsigned int byteIndex = 0u; byteIndex < srcLength; ++byteIndex)
    {
        dest[byteIndex * 2u]      = kHexDigits[(src[byteIndex] >> 4u) & 0x0fu];
        dest[byteIndex * 2u + 1u] = kHexDigits[src[byteIndex] & 0x0fu];
    }
    dest[srcLength * 2u] = '\0';
}

}  // namespace

// ---------------------------------------------------------------------------
// BinanceAuthenticator — construction
// ---------------------------------------------------------------------------

BinanceAuthenticator::BinanceAuthenticator(std::string_view configFilePath)
{
    std::ifstream configFile{ std::string{ configFilePath } };
    if (!configFile.is_open())
    {
        std::fprintf(stderr,
                     "BinanceAuthenticator: config file not found: %s\n",
                     std::string{ configFilePath }.c_str());
        return;
    }

    // Read the entire file into a string.
    std::ostringstream fileContents;
    fileContents << configFile.rdbuf();
    const std::string json = fileContents.str();

    apiKey_    = extractJsonStringField(json, "apiKey");
    apiSecret_ = extractJsonStringField(json, "apiSecret");
    isTestnet_ = extractJsonBoolField(json, "useTestnet", /*default=*/true);

    if (apiKey_.empty() || apiSecret_.empty())
    {
        std::fprintf(stderr,
                     "BinanceAuthenticator: config file is missing apiKey or "
                     "apiSecret fields: %s\n",
                     std::string{ configFilePath }.c_str());
        return;
    }

    isLoaded_ = true;
}

// ---------------------------------------------------------------------------
// Destructor — zero the secret before freeing
// ---------------------------------------------------------------------------

BinanceAuthenticator::~BinanceAuthenticator() noexcept
{
    // OPENSSL_cleanse() overwrites heap memory before std::string frees it.
    // This reduces the window in which the raw secret is readable via a core
    // dump, /proc/self/mem scan, or a memory forensics tool.
    if (!apiSecret_.empty())
    {
        OPENSSL_cleanse(apiSecret_.data(), apiSecret_.size());
    }
}

// ---------------------------------------------------------------------------
// signQueryString — using current wall-clock time
// ---------------------------------------------------------------------------

bool BinanceAuthenticator::signQueryString(std::string& queryString) const noexcept
{
    const auto nowMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count()
    );
    return signQueryString(queryString, nowMs);
}

// ---------------------------------------------------------------------------
// signQueryString — with explicit timestamp (for testing)
// ---------------------------------------------------------------------------

bool BinanceAuthenticator::signQueryString(std::string&  queryString,
                                            uint64_t       timestampMs) const noexcept
{
    if (!isLoaded_)
        return false;

    // Append timestamp parameter.
    // Guard against an empty query string: if there are no prior parameters,
    // omit the leading '&' so the timestamp is the first parameter.
    // Example: GET /api/v3/account has no query params before the timestamp.
    char timestampBuffer[24];
    std::snprintf(timestampBuffer, sizeof(timestampBuffer),
                  "%llu", static_cast<unsigned long long>(timestampMs));
    if (!queryString.empty() && queryString.back() != '&' &&
        queryString.back() != '?')
    {
        queryString += '&';
    }
    queryString += "timestamp=";
    queryString += timestampBuffer;

    // Compute HMAC-SHA256(apiSecret_, queryString) into a stack buffer.
    // EVP_MAX_MD_SIZE == 64 bytes; SHA-256 digest is 32 bytes.
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int  digestLength = 0u;

    const unsigned char* hmacResult = HMAC(
        EVP_sha256(),
        reinterpret_cast<const unsigned char*>(apiSecret_.data()),
        static_cast<int>(apiSecret_.size()),
        reinterpret_cast<const unsigned char*>(queryString.data()),
        static_cast<int>(queryString.size()),
        digest,
        &digestLength
    );

    if (hmacResult == nullptr || digestLength == 0u)
        return false;

    // Hex-encode into a stack buffer (64 hex chars + null).
    char hexSignature[EVP_MAX_MD_SIZE * 2u + 1u];
    hexEncode(digest, digestLength, hexSignature);

    queryString += "&signature=";
    queryString += hexSignature;

    return true;
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

std::string_view BinanceAuthenticator::apiKey() const noexcept
{
    return apiKey_;
}

bool BinanceAuthenticator::isLoaded() const noexcept
{
    return isLoaded_;
}

bool BinanceAuthenticator::isTestnet() const noexcept
{
    return isTestnet_;
}

}  // namespace arbitrage::broker
