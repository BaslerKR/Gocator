#pragma once

#include "Gocator.h"

#include <exception>
#include <stdexcept>
#include <utility>

namespace gocator {

/** @brief Read scanner state before any output mutation; never infer Profile if the read fails. */
template<class ReadMode>
[[nodiscard]] std::string readLiveOutputSource(const std::string& engineId, ReadMode&& readMode)
{
    const int mode = std::forward<ReadMode>(readMode)();
    if (mode != 2 && mode != 3)
        throw std::runtime_error("Gocator live output requires Profile or Surface scan mode.");
    const bool surface = mode == 3;
    const bool confocal = engineId == "LMIConfocalLineProfiler";
    return "scan:" + engineId + ":scanner-0:" + (surface
        ? (confocal ? "topUniformSurfaceLayer0" : "topUniformSurface")
        : (confocal ? "topUniformProfileLayer0" : "topUniformProfile"));
}

/** @brief Runs the production output setup sequence, preserving its tolerated removal failure. */
template<class Prepare, class Enable, class Remove, class Register, class Report>
void prepareOutput(Prepare&& prepare, Enable&& enable, Remove&& remove,
                   Register&& registerOutput, Report&& report)
{
    auto stage = OutputPreparationFailure::Preparation;
    try {
        std::forward<Prepare>(prepare)();
        stage = OutputPreparationFailure::Enable;
        std::forward<Enable>(enable)();
        try { std::forward<Remove>(remove)(); } catch (...) {}
        stage = OutputPreparationFailure::Registration;
        std::forward<Register>(registerOutput)();
    } catch (const std::exception&) {
        std::forward<Report>(report)(stage);
    }
}

} // namespace gocator
