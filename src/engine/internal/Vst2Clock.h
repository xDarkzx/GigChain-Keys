#pragma once

#include "INode.h"
#include "Vst2Abi.h"

namespace gigchain::engine {

// Audio thread: where the music is for one block, as a VST2 plugin asks for
// it (host::kGetTime): the song playing, or stopped (TimeInfo::playing), with
// the tempo and position known either way, and the change flagged in the
// block it happens. `wasPlaying`: what it was told the block before.
[[nodiscard]] inline vst2::TimeInfo vst2Time(const TimeInfo& now, bool wasPlaying) noexcept
{
    vst2::TimeInfo time{};
    time.samplePos = static_cast<double>(now.samplePosition);
    time.sampleRate = now.sampleRate;
    time.ppqPos = now.ppqPosition;
    time.tempo = now.tempo;
    time.barStartPos = now.barStartPpq;
    time.timeSigNumerator = now.timeSigNumerator;
    time.timeSigDenominator = now.timeSigDenominator;
    time.flags = vst2::timeFlag::kPpqPosValid | vst2::timeFlag::kTempoValid | vst2::timeFlag::kBarsValid
                 | vst2::timeFlag::kTimeSigValid;
    if (now.playing) time.flags |= vst2::timeFlag::kTransportPlaying;
    if (now.playing != wasPlaying) time.flags |= vst2::timeFlag::kTransportChanged;
    return time;
}

} // namespace gigchain::engine
