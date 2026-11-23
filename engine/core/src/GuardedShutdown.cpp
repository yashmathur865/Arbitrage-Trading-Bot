#include "core/inc/GuardedShutdown.hpp"

#include <cstdio>
#include <thread>

namespace arbitrage::core {

bool waitForQuiescence(
    const std::function<bool()>& isQuiescent,
    std::chrono::milliseconds    timeout,
    std::chrono::milliseconds    pollInterval,
    int                          stablePolls)
{
    const auto deadline    = std::chrono::steady_clock::now() + timeout;
    int        consecutive = 0;

    while (true)
    {
        consecutive = isQuiescent() ? consecutive + 1 : 0;
        if (consecutive >= stablePolls)
            return true;
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        std::this_thread::sleep_for(pollInterval);
    }
}

namespace {

std::string escapeJson(const std::string& text)
{
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char ch : text)
    {
        switch (ch)
        {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (ch < 0x20)
                {
                    char escaped[8];
                    std::snprintf(escaped, sizeof(escaped), "\\u%04x", ch);
                    out += escaped;
                }
                else
                {
                    out += static_cast<char>(ch);
                }
        }
    }
    return out;
}

}  // namespace

std::string rulesEventToJson(const RulesEvent& event)
{
    using arbitrage::exchange::tripReasonToString;

    char fingerprint[24];
    std::snprintf(fingerprint, sizeof(fingerprint), "%016llx",
                  static_cast<unsigned long long>(event.fingerprint));

    std::string json;
    json += "{\n";
    json += "  \"timestamp_ms\": " + std::to_string(event.timestampMs) + ",\n";
    json += "  \"reason_code\": " + std::to_string(static_cast<int>(event.reason)) + ",\n";
    json += "  \"reason\": \"" + escapeJson(tripReasonToString(event.reason)) + "\",\n";
    json += "  \"detail\": \"" + escapeJson(event.detail) + "\",\n";
    json += "  \"exit_code\": " + std::to_string(event.exitCode) + ",\n";
    json += "  \"baseline_fingerprint\": \"" + std::string{ fingerprint } + "\",\n";
    json += std::string{ "  \"drained\": " } + (event.drained ? "true" : "false") + "\n";
    json += "}\n";
    return json;
}

bool writeRulesEvent(const std::string& path, const RulesEvent& event)
{
    const std::string temporary = path + ".tmp";
    const std::string json      = rulesEventToJson(event);

    std::FILE* file = std::fopen(temporary.c_str(), "wb");
    if (file == nullptr)
        return false;

    const bool written = std::fwrite(json.data(), 1, json.size(), file) == json.size();
    const bool closed  = std::fclose(file) == 0;
    if (!written || !closed)
    {
        std::remove(temporary.c_str());
        return false;
    }

    if (std::rename(temporary.c_str(), path.c_str()) != 0)
    {
        std::remove(temporary.c_str());
        return false;
    }
    return true;
}

}  // namespace arbitrage::core
