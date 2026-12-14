#pragma once

#include "INode.h"

#include "pluginterfaces/vst/ivstprocesscontext.h"

namespace gigchain::engine {

// Audio thread: where the music is for one block, as a VST3 plugin is told it
// (its ProcessContext): the song playing, or stopped (TimeInfo::playing),
// with the tempo and position known either way. The sample rate is set once,
// when it is activated.
inline void fillVst3Context(Steinberg::Vst::ProcessContext& context, const TimeInfo& time) noexcept
{
    using Steinberg::Vst::ProcessContext;
    context.state = ProcessContext::kTempoValid | ProcessContext::kTimeSigValid | ProcessContext::kProjectTimeMusicValid |
                    ProcessContext::kBarPositionValid | ProcessContext::kContTimeValid;
    if (time.playing) context.state |= ProcessContext::kPlaying;
    context.tempo = time.tempo;
    context.timeSigNumerator = time.timeSigNumerator;
    context.timeSigDenominator = time.timeSigDenominator;
    context.projectTimeSamples = time.samplePosition;
    context.continousTimeSamples = time.samplePosition;
    context.projectTimeMusic = time.ppqPosition;
    context.barPositionMusic = time.barStartPpq;
}

} // namespace gigchain::engine
