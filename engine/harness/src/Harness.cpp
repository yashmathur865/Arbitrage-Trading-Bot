#include "harness/Harness.hpp"

#include <cassert>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace arbitrage::harness {

// ---------------------------------------------------------------------------
// Process-wide singletons — constructed by initializeHarness().
// std::unique_ptr because AsyncLogger and MarketDataRecorder are neither
// copyable nor movable (they own worker threads, ring storage and atomic members).
// ---------------------------------------------------------------------------

namespace {

std::unique_ptr<AsyncLogger>        sGlobalLogger;
std::unique_ptr<MarketDataRecorder> sGlobalRecorder;

std::mutex sHistogramMutex;
struct HistogramNameHash
{
    using is_transparent = void;

    std::size_t operator()(std::string_view name) const noexcept
    {
        return std::hash<std::string_view>{}(name);
    }
};
std::unordered_map<std::string, std::unique_ptr<LatencyHistogram>,
                   HistogramNameHash, std::equal_to<>> sGlobalHistograms;

}  // namespace

// ---------------------------------------------------------------------------

void initializeHarness(std::string_view logOutputPath,
                       std::string_view recordingOutputDirectory)
{
    if (sGlobalLogger != nullptr || sGlobalRecorder != nullptr)
    {
        std::fputs("initializeHarness: harness is already initialized\n", stderr);
        std::abort();
    }
    calibrateCpuClock();

    sGlobalLogger   = std::make_unique<AsyncLogger>(logOutputPath);
    sGlobalRecorder = std::make_unique<MarketDataRecorder>(recordingOutputDirectory);

    sGlobalLogger->start();
    sGlobalRecorder->start();
}

void shutdownHarness() noexcept
{
    // Stop recorder first — logger may still be needed to report any shutdown events.
    if (sGlobalRecorder != nullptr)
    {
        sGlobalRecorder->stop();
        sGlobalRecorder.reset();
    }
    if (sGlobalLogger != nullptr)
    {
        sGlobalLogger->stop();
        sGlobalLogger.reset();
    }
}

// ---------------------------------------------------------------------------

LatencyHistogram& globalHistogram(std::string_view histogramName)
{
    std::lock_guard<std::mutex> lock(sHistogramMutex);

    const auto iterator = sGlobalHistograms.find(histogramName);
    if (iterator != sGlobalHistograms.end())
        return *iterator->second;

    auto [insertedIterator, wasInserted] =
        sGlobalHistograms.emplace(std::string{ histogramName },
                      std::make_unique<LatencyHistogram>(histogramName));
    return *insertedIterator->second;
}

// ---------------------------------------------------------------------------

AsyncLogger& getGlobalLogger() noexcept
{
    if (sGlobalLogger == nullptr)
    {
        std::fputs("getGlobalLogger: harness is not initialized or has shut down\n", stderr);
        std::abort();
    }
    return *sGlobalLogger;
}

MarketDataRecorder& getGlobalRecorder() noexcept
{
    if (sGlobalRecorder == nullptr)
    {
        std::fputs("getGlobalRecorder: harness is not initialized or has shut down\n", stderr);
        std::abort();
    }
    return *sGlobalRecorder;
}

}  // namespace arbitrage::harness
