#include "MotionTrace.hpp"

#include "SimProvisioning.hpp"
#include "sim_trace.h"

#include <cmath>
#include <iterator>

namespace machine {

std::vector<MotionSample> drainMotionTrace(const MachineView& view)
{
    std::vector<MotionSample> samples;
    sim_trace_sample_t batch[512];
    size_t read;

    const auto toMicrons = [](int32_t steps) {
        return static_cast<units::Micron>(
            std::llround(steps / kSimStepsPerMm * static_cast<double>(units::kMicronPerMm)));
    };

    while ((read = sim_trace_read(batch, std::size(batch))) > 0) {
        for (size_t i = 0; i < read; ++i) {
            const sim_trace_sample_t& sample = batch[i];
            samples.push_back(MotionSample{static_cast<double>(sample.time_us) / 1e6,
                                           view.toWork({toMicrons(sample.x_steps),
                                                        toMicrons(sample.y_steps)}),
                                           static_cast<double>(sample.power),
                                           sample.laser_on});
        }
    }

    return samples;
}

} // namespace machine
