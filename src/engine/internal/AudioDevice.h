#pragma once

#include "INode.h"

#include "gigchain/core/Error.h"
#include "gigchain/engine/EngineTypes.h"
#include "gigchain/engine/Notice.h"

#include <QString>

#include <array>
#include <span>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

class RtAudio;
class TestAudioDevice;

namespace gigchain::engine {

// The audio system a device belongs to: the drivers the player chooses from.
using AudioApi = AudioDriver;

// This system's drivers, System first (AudioApis_<system>.cpp).
[[nodiscard]] std::vector<AudioDriver> systemAudioDrivers();

struct AudioDeviceInfo
{
    AudioApi api = AudioApi::System;
    QString name;
    int outputChannels = 0;
    int inputChannels = 0;
    unsigned int preferredSampleRate = 0;
    bool isDefault = false;
    std::vector<unsigned int> sampleRates; // the rates it can run at, ascending
};

struct DeviceChoice
{
    AudioApi api = AudioApi::System;
    QString name;
};

// Called on the audio thread for every block, with the inputs' audio when
// inputs are open; must be real-time safe.
using RenderCallback = std::function<void(AudioBlock, const AudioInputs&)>;

// The most input channels read from one device.
inline constexpr int kMaxAudioInputs = 16;
// The most output channels opened on one device (1-2 the mix, the rest sends).
inline constexpr int kMaxAudioOutputs = 16;

// A stereo output stream (first two channels) on one device, and optionally
// the inputs of a device of the same driver (duplex), wrapping RtAudio. The
// only unit that includes RtAudio. Main-thread API except for the render
// callback it runs.
//
// Recovery (user decisions 2026-09-24 and 2026-09-28): when the device stops
// working (unplugged, a driver reset; however the driver says so), the
// device asked for is reopened if it is still there; if not, the sound goes
// on through the default system output, and the device asked for is taken
// back as soon as it is plugged in again (on a device change, and every few
// seconds while it is missing). Following the system default, the output
// moves with Windows' default. Every step is logged and reported by poll().
class AudioDevice
{
    friend class ::TestAudioDevice; // simulates a driver stopping the stream

public:
    AudioDevice();
    ~AudioDevice();
    AudioDevice(const AudioDevice&) = delete;
    AudioDevice& operator=(const AudioDevice&) = delete;
    AudioDevice(AudioDevice&&) = delete;
    AudioDevice& operator=(AudioDevice&&) = delete;

    // Every WASAPI and ASIO output with at least two channels. Problems while
    // probing drivers are logged.
    static std::vector<AudioDeviceInfo> listOutputs();
    // Every WASAPI and ASIO device with inputs (microphones, instrument inputs).
    static std::vector<AudioDeviceInfo> listInputs();

    // std::nullopt = the default system (WASAPI) output. askedRate 0 = the
    // device's own rate; any other rate the device does not list is an error.
    // `input`: a device whose inputs open with the output (same driver; for
    // ASIO the same device); none by default.
    core::Result<void> open(std::optional<DeviceChoice> choice, unsigned int bufferFrames, RenderCallback render,
                            unsigned int askedRate = 0, std::optional<DeviceChoice> input = std::nullopt);
    void close();

    // Stop / restart the running stream without closing it. When pause()
    // returns, no render callback is running or will run until resume().
    core::Result<void> pause();
    core::Result<void> resume();

    // Main thread, regularly: logs what went wrong since the last call,
    // recovers from a lost device (and takes the wanted one back when it
    // returns), and returns user-facing notices.
    std::vector<Notice> poll();
    // Main thread: the computer's audio devices changed (one plugged in or
    // out, another default); the next poll() looks again.
    void devicesChanged() { m_devicesChanged = true; }
    // Dropouts (the computer late with the audio: a click or gap) are told
    // to the player by poll(), at most once a minute; off: only logged.
    void setDropoutWarnings(bool on) { m_tellDropouts = on; }
    // Playing through another device than the one asked for (it is missing).
    [[nodiscard]] bool standingIn() const { return m_standingIn; }
    // What was asked for (std::nullopt = the system default), its rate (0 =
    // its own) and inputs: what Settings keeps, whatever stands in for it.
    [[nodiscard]] const std::optional<DeviceChoice>& wanted() const { return m_wanted; }
    [[nodiscard]] unsigned int wantedRate() const { return m_wantedRate; }
    [[nodiscard]] const std::optional<DeviceChoice>& wantedInput() const { return m_wantedInput; }
    // Opened on the system default because `wanted` could not be (missing
    // at start): take it back, at that rate and with those inputs, when it
    // is plugged in.
    void standIn(const DeviceChoice& missing, unsigned int rate, std::optional<DeviceChoice> input);

    [[nodiscard]] bool isOpen() const;
    [[nodiscard]] double sampleRate() const { return m_sampleRate; }
    [[nodiscard]] unsigned int requestedSampleRate() const { return m_requestedRate; }
    [[nodiscard]] unsigned int requestedBufferFrames() const { return m_requestedFrames; }
    // The block size the plugins are prepared for (the stream's at open):
    // bigger blocks are rendered in pieces of it.
    [[nodiscard]] int maxBlock() const { return m_maxBlock; }
    // The block size the audio server runs at now: JACK's, when it changed
    // after the open (the stream follows it, #106); else maxBlock().
    [[nodiscard]] int serverBlock() const { return m_serverFrames > 0 ? static_cast<int>(m_serverFrames) : m_maxBlock; }
    // JACK only: asks the server to run at `frames` while the stream plays
    // (#109), through the stream's own client, and waits (up to a second)
    // for the stream to follow; serverBlock() is the new size then. An error
    // says why not (the server refused, or still runs at its old size).
    core::Result<void> askServerSize(unsigned int frames);
    // The outputs opened (2 when only the mix's).
    [[nodiscard]] int outputChannels() const { return m_outputChannels; }
    // Audio thread, inside the render callback only: outputs 3 and up for
    // this block (silent until something is added to them).
    [[nodiscard]] std::span<float* const> extraOutputs() const noexcept
    {
        return std::span<float* const>(m_extraPointers.data(), m_extraCount);
    }
    [[nodiscard]] QString deviceName() const { return m_choice.name; }
    [[nodiscard]] AudioApi api() const { return m_choice.api; }
    [[nodiscard]] double latencyMs() const { return m_latencyMs; }
    // The open input device (empty when none) and its channel count.
    [[nodiscard]] QString inputName() const { return m_inputChannels > 0 ? m_input.name : QString(); }
    [[nodiscard]] int inputChannels() const { return m_inputChannels; }

private:
    static int callback(void* output, void* input, unsigned int frames, double streamTime, unsigned int status,
                        void* user);
    void onError(int type, const std::string& text);
    core::Result<void> openUnlogged(std::optional<DeviceChoice> choice, unsigned int bufferFrames, unsigned int askedRate,
                                    std::optional<DeviceChoice> input);
    // After the stream stopped working: the wanted device again, else the
    // system default, else nothing (tried again later).
    void recover(std::vector<Notice>& notices);
    // While standing in (or with nothing open): the wanted device, if it is
    // there again.
    void takeWantedBack(std::vector<Notice>& notices);
    // Following the system default: move when Windows' default moved.
    void followDefault(std::vector<Notice>& notices);
    // Whether an output of that driver and name is plugged in (not opened).
    [[nodiscard]] static bool outputPresent(const DeviceChoice& choice);
    // The name of the system's default output now (empty: none).
    [[nodiscard]] static QString defaultOutputName();
    // Stops the running stream (pause and close). With JACK: abortStream(),
    // after the callback is quiet and idle (#81, below). False: RtAudio
    // reported an error (its text is in m_errors).
    bool stopRunning();
    // JACK's server runs at another block size than the stream was opened at
    // (PipeWire's graph changed) and the stream cannot follow it: every cycle
    // is refused, so the stream is opened again at the server's size (#82), a
    // few times at most, further apart each time (#106).
    void reopenAtServerSize(std::vector<Notice>& notices);
    // How long after the last size reopen the next may come.
    [[nodiscard]] std::chrono::steady_clock::duration sizeReopenGap() const;

    std::unique_ptr<RtAudio> m_rtaudio;
    RenderCallback m_render;
    DeviceChoice m_choice;
    DeviceChoice m_input;
    std::optional<DeviceChoice> m_requestedInput;
    int m_inputChannels = 0;
    std::array<const float*, kMaxAudioInputs> m_inputPointers{}; // audio thread
    int m_outputChannels = 2; // opened (set before the stream runs)
    std::array<float*, kMaxAudioOutputs - 2> m_extraPointers{}; // audio thread: outputs 3 and up, this block
    std::size_t m_extraCount = 0;
    unsigned int m_requestedFrames = 256;
    unsigned int m_requestedRate = 0; // 0 = the device's own
    double m_sampleRate = 0.0;
    int m_maxBlock = 0;
    double m_latencyMs = 0.0;
    // What was asked for (std::nullopt = the system default) at what rate and
    // with what inputs, as open() was called: kept while standing in.
    std::optional<DeviceChoice> m_wanted;
    unsigned int m_wantedRate = 0;
    std::optional<DeviceChoice> m_wantedInput;
    bool m_expectRunning = false; // opened and not paused: a stopped stream means it stopped working
    bool m_standingIn = false;    // on the system default while the wanted device is missing (or on nothing)
    bool m_devicesChanged = false;
    std::chrono::steady_clock::time_point m_lastLook{};

    std::atomic<bool> m_deviceLost{false};
    std::atomic<bool> m_disconnectReported{false}; // (for close: JACK is closing the stream itself)
    // #81: PipeWire's JACK stops a stream by cancelling its audio thread
    // (pthread_cancel). Landing inside a plugin blocked on a socket (yabridge),
    // the forced unwind meets the render's noexcept frames: std::terminate.
    // So before the stop the callback goes quiet (silence, no plugin called)
    // and the stop waits until no callback is running.
    std::atomic<bool> m_quiet{false};
    std::atomic<int> m_inCallback{0};
    // #82: RtAudio refused a JACK cycle of another size (its warning, any thread).
    std::atomic<bool> m_serverSizeChanged{false};
    std::chrono::steady_clock::time_point m_lastSizeReopen{};
    // #106: the server's size RtAudio last refused (0: not said), and the one
    // the stream now follows (0: none since the last poll). Any thread.
    std::atomic<unsigned int> m_refusedFrames{0};
    std::atomic<unsigned int> m_followedFrames{0};
    unsigned int m_serverFrames = 0; // main thread: the server's size followed (0: the stream's own)
    int m_sizeReopens = 0;           // size reopens in a row, the server not settling
    bool m_sizeGaveUp = false;       // too many: no more until the next open()
    // Around #106: the wanted device there but not opening: when to try again
    // (further apart each time; at once on a device change), and whether the
    // player was told.
    int m_takeBackFailures = 0;
    std::chrono::steady_clock::time_point m_takeBackAt{};
    std::atomic<uint64_t> m_underflows{0};
    // Main thread (poll): dropouts not told yet, and when they last were.
    // Off until the app's settings say (on by default there): an engine run
    // without them (tests, on build machines whose virtual audio drops out)
    // only logs dropouts, as before.
    bool m_tellDropouts = false;
    uint64_t m_untoldDropouts = 0;
    std::optional<std::chrono::steady_clock::time_point> m_droppedToldAt;
    std::mutex m_errorMutex;           // guards m_errors (RtAudio may report from its own threads)
    std::vector<QString> m_errors;     // errors reported by RtAudio since the last poll
};

QString apiName(AudioApi api);

} // namespace gigchain::engine
