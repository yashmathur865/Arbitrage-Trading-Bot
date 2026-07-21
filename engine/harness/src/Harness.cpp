#include "harness/Harness.hpp"

#include <cassert>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace arbitrage::harness {

// ---------------------------------------------------------------------------
// Process-wide singletons — constructed by initializeHarness().
// std::unique_ptr because AsyncLogger and MarketDataRecorder are neither
// copyable nor movable (they embed large SpscRing arrays and std::atomic members).
// ---------------------------------------------------------------------------

namespace {

std::unique_ptr<AsyncLogger>        sGlobalLogger;
std::unique_ptr<MarketDataRecorder> sGlobalRecorder;

std::mutex sHistogramMutex;
std::unordered_map<std::string, std::unique_ptr<LatencyHistogram>> sGlobalHistograms;

}  // namespace

// ---------------------------------------------------------------------------

void initializeHarness(std::string_view logOutputPath,
                       std::string_view recordingOutputDirectory)
{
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
        sGlobalRecorder->stop();
    if (sGlobalLogger != nullptr)
        sGlobalLogger->stop();
}

// ---------------------------------------------------------------------------

LatencyHistogram& globalHistogram(std::string_view histogramName)
{
    std::lock_guard<std::mutex> lock(sHistogramMutex);

    const std::string key{ histogramName };
    const auto iterator = sGlobalHistograms.find(key);
    if (iterator != sGlobalHistograms.end())
        return *iterator->second;

    auto [insertedIterator, wasInserted] =
        sGlobalHistograms.emplace(key, std::make_unique<LatencyHistogram>(histogramName));
    return *insertedIterator->second;
}

// ---------------------------------------------------------------------------

AsyncLogger& getGlobalLogger() noexcept
{
    assert(sGlobalLogger != nullptr
           && "getGlobalLogger() called before initializeHarness()");
    return *sGlobalLogger;
}

MarketDataRecorder& getGlobalRecorder() noexcept
{
    assert(sGlobalRecorder != nullptr
           && "getGlobalRecorder() called before initializeHarness()");
    return *sGlobalRecorder;
}

}  // namespace arbitrage::harness
