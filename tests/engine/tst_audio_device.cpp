// Integration tests against the machine's real audio outputs. Tests that need
// a device skip when none exists. Output is silence: nothing audible plays.
#include "AudioDevice.h"
#include "Handles.h"

#include <RtAudio.h>

#include <QProcess>
#include <QStandardPaths>
#include <QtTest>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <numeric>
#include <span>
#include <thread>

using namespace gigchain;
using namespace gigchain::engine;
using namespace Qt::StringLiterals;

class TestAudioDevice : public QObject
{
    Q_OBJECT

    // What WASAPI does when the device is pulled out: its thread reports a
    // driver error (not a "disconnect") and the stream stops.
    static void pullOut(AudioDevice& device)
    {
        QVERIFY(device.m_rtaudio != nullptr);
        device.m_rtaudio->stopStream();
        device.onError(0, "RtApiWasapi::wasapiThread: Unable to retrieve render buffer size.");
    }
    static void waitForBlocks(const std::atomic<int>& blocks, int atLeast)
    {
        for (int i = 0; i < 100 && blocks.load() < atLeast; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    static QString joined(const std::vector<Notice>& notices)
    {
        QStringList texts;
        for (const Notice& n : notices) texts << n.text;
        return texts.join(u" | "_s);
    }

private slots:
    // Unplugged and back (or a driver hiccup): the sound starts again by itself.
    void aStreamThatStopsByItselfStartsAgain()
    {
        if (AudioDevice::listOutputs().empty()) QSKIP("No audio outputs on this machine");
        AudioDevice device;
        std::atomic<int> blocks{0};
        QVERIFY(device.open(std::nullopt, 256, [&](AudioBlock out, const AudioInputs&) {
            std::fill_n(out.left, out.frames, 0.0F);
            std::fill_n(out.right, out.frames, 0.0F);
            blocks.fetch_add(1);
        }).has_value());
        waitForBlocks(blocks, 5);

        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"reported: RtApiWasapi::wasapiThread"_s));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"stopped working"_s));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"started again|now playing through"_s));
        pullOut(device);
        const int before = blocks.load();
        const std::vector<Notice> notices = device.poll();
        QVERIFY2(!notices.empty(), "the stopped stream went unnoticed");
        QVERIFY2(joined(notices).contains(u"started again"_s) || joined(notices).contains(u"now playing through"_s),
                 qPrintable(joined(notices)));
        QVERIFY(device.isOpen());
        QVERIFY(!device.standingIn());
        waitForBlocks(blocks, before + 5);
        QVERIFY2(blocks.load() >= before + 5, "no sound after starting again");
        QVERIFY(device.poll().empty()); // settled
    }

    // The chosen device missing: the system default plays meanwhile, and the
    // chosen one is taken back when it is plugged in again.
    void aMissingDeviceIsStoodInForAndTakenBack()
    {
        const auto outputs = AudioDevice::listOutputs();
        const auto system = std::ranges::find_if(outputs, [](const AudioDeviceInfo& d) { return d.api == AudioApi::System && d.isDefault; });
        if (system == outputs.end()) QSKIP("No default system output");
        AudioDevice device;
        std::atomic<int> blocks{0};
        const DeviceChoice chosen{.api = AudioApi::System, .name = system->name};
        QVERIFY(device.open(chosen, 256, [&](AudioBlock out, const AudioInputs&) {
            std::fill_n(out.left, out.frames, 0.0F);
            std::fill_n(out.right, out.frames, 0.0F);
            blocks.fetch_add(1);
        }).has_value());
        waitForBlocks(blocks, 5);

        // Pulled out, and not plugged in anywhere (as far as the device can tell).
        device.m_wanted = DeviceChoice{.api = AudioApi::System, .name = u"Unplugged Interface"_s};
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"reported: RtApiWasapi::wasapiThread"_s));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"stopped working"_s));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"until it is back"_s));
        pullOut(device);
        std::vector<Notice> notices = device.poll();
        QVERIFY2(joined(notices).contains(u"until it is back"_s), qPrintable(joined(notices)));
        QVERIFY(device.standingIn());
        QCOMPARE(device.deviceName(), system->name); // the stand-in: the system default
        const int standing = blocks.load();
        waitForBlocks(blocks, standing + 5);
        QVERIFY2(blocks.load() >= standing + 5, "no sound while standing in");
        QVERIFY(device.poll().empty()); // still missing: nothing new to say

        // Plugged in again.
        device.m_wanted = chosen;
        device.devicesChanged();
        notices = device.poll();
        QVERIFY2(joined(notices).contains(u"is back"_s), qPrintable(joined(notices)));
        QVERIFY(!device.standingIn());
        QCOMPARE(device.deviceName(), system->name);
        const int back = blocks.load();
        waitForBlocks(blocks, back + 5);
        QVERIFY2(blocks.load() >= back + 5, "no sound after taking the device back");
    }

    void listsOutputsWithOneDefault()
    {
        const auto outputs = AudioDevice::listOutputs();
        if (outputs.empty()) QSKIP("No audio outputs on this machine");
        int wasapiDefaults = 0;
        for (const auto& device : outputs) {
            QVERIFY(!device.name.isEmpty());
            QVERIFY(device.outputChannels >= 2);
            QVERIFY2(!device.sampleRates.empty(), qPrintable(device.name)); // for the Settings rate list
            if (device.preferredSampleRate != 0) {
                QVERIFY(std::find(device.sampleRates.begin(), device.sampleRates.end(), device.preferredSampleRate) !=
                        device.sampleRates.end());
            }
            if (device.api == AudioApi::System && device.isDefault) ++wasapiDefaults;
        }
        QCOMPARE(wasapiDefaults, 1);
    }

    void defaultOutputRunsTheCallback()
    {
        if (AudioDevice::listOutputs().empty()) QSKIP("No audio outputs on this machine");
        AudioDevice device;
        std::atomic<int> blocks{0};
        std::atomic<bool> sizesOk{true};
        const auto opened = device.open(std::nullopt, 256, [&](AudioBlock out, const AudioInputs&) {
            if (out.frames <= 0 || out.frames > device.maxBlock()) sizesOk = false;
            std::fill_n(out.left, out.frames, 0.0F);
            std::fill_n(out.right, out.frames, 0.0F);
            blocks.fetch_add(1);
        });
        QVERIFY2(opened.has_value(), opened ? "" : qPrintable(opened.error().message));
        QVERIFY(device.isOpen());
        QVERIFY(device.sampleRate() > 0.0);
        QVERIFY(!device.deviceName().isEmpty());
        QVERIFY(device.api() == AudioApi::System);

        for (int i = 0; i < 50 && blocks.load() < 10; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        QVERIFY2(blocks.load() >= 10, "audio callback did not run");
        QVERIFY(sizesOk.load());
        QVERIFY(device.poll().empty()); // nothing went wrong

        device.close();
        QVERIFY(!device.isOpen());
    }

    // The buffer asked for is the one used, not the device's smallest (Core
    // Audio's "minimise latency" gives 15 frames: plugins starve, the sound
    // crackles; seen on GitHub's Mac machines).
    void theRequestedBufferSizeIsUsed()
    {
        if (AudioDevice::listOutputs().empty()) QSKIP("No audio outputs on this machine");
        AudioDevice device;
        const auto opened = device.open(std::nullopt, 256, [](AudioBlock out, const AudioInputs&) {
            std::fill_n(out.left, out.frames, 0.0F);
            std::fill_n(out.right, out.frames, 0.0F);
        });
        QVERIFY2(opened.has_value(), opened ? "" : qPrintable(opened.error().message));
        QVERIFY2(device.maxBlock() >= 64, qPrintable(u"%1 frames"_s.arg(device.maxBlock())));
    }

    void opensAtTheRequestedRateAndPauses()
    {
        const auto outputs = AudioDevice::listOutputs();
        const auto system = std::find_if(outputs.begin(), outputs.end(),
                                         [](const AudioDeviceInfo& d) { return d.api == AudioApi::System && d.isDefault; });
        if (system == outputs.end()) QSKIP("No default system output");
        // A rate other than the device's own, when it offers one.
        unsigned int rate = system->sampleRates.front();
        for (const unsigned int r : system->sampleRates) {
            if (r != system->preferredSampleRate) rate = r;
        }
        AudioDevice device;
        std::atomic<int> blocks{0};
        const auto opened = device.open(DeviceChoice{.api = AudioApi::System, .name = system->name}, 256,
                                        [&](AudioBlock out, const AudioInputs&) {
            std::fill_n(out.left, out.frames, 0.0F);
            std::fill_n(out.right, out.frames, 0.0F);
            blocks.fetch_add(1);
        }, rate);
        QVERIFY2(opened.has_value(), opened ? "" : qPrintable(opened.error().message));
        QCOMPARE(device.sampleRate(), static_cast<double>(rate));
        QCOMPARE(device.requestedSampleRate(), rate);

        for (int i = 0; i < 50 && blocks.load() < 5; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        QVERIFY(blocks.load() >= 5);

        QVERIFY(device.pause().has_value()); // no callback runs after this returns
        const int paused = blocks.load();
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        QCOMPARE(blocks.load(), paused);

        QVERIFY(device.resume().has_value());
        for (int i = 0; i < 50 && blocks.load() < paused + 5; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        QVERIFY(blocks.load() >= paused + 5);
        QVERIFY(device.poll().empty());
    }

    // Panic pauses and resumes the stream; a gig presses it many times. The
    // soak saw File handles grow by about 2 a panic: not from here.
    void pausingAndResumingLeaksNoHandles()
    {
        if (AudioDevice::listOutputs().empty()) QSKIP("No audio outputs on this machine");
        AudioDevice device;
        QVERIFY(device.open(std::nullopt, 256, [](AudioBlock out, const AudioInputs&) {
            std::fill_n(out.left, out.frames, 0.0F);
            std::fill_n(out.right, out.frames, 0.0F);
        }).has_value());
        QVERIFY(device.pause().has_value()); // the first round opens what it keeps
        QVERIFY(device.resume().has_value());
        const auto before = test::handlesByType();
        for (int i = 0; i < 30; ++i) {
            QVERIFY(device.pause().has_value());
            QVERIFY(device.resume().has_value());
        }
        const auto after = test::handlesByType();
        for (const auto& [type, count] : after) {
            const int was = before.contains(type) ? before.at(type) : 0;
            QVERIFY2(count <= was + 2, qPrintable(u"%1 handles went from %2 to %3"_s.arg(type).arg(was).arg(count)));
        }
    }

    // Only this system's drivers, system audio first.
    void thisSystemsDriversAreListed()
    {
        const std::vector<AudioDriver> drivers = systemAudioDrivers();
        QVERIFY(!drivers.empty());
        QCOMPARE(drivers.front(), AudioDriver::System);
        const auto has = [&drivers](AudioDriver driver) { return std::ranges::find(drivers, driver) != drivers.end(); };
#ifdef Q_OS_WIN
        QVERIFY(has(AudioDriver::Asio));
        QVERIFY(!has(AudioDriver::Jack) && !has(AudioDriver::Alsa));
        QCOMPARE(apiName(AudioDriver::System), u"WASAPI"_s);
#elif defined(Q_OS_MACOS)
        QCOMPARE(drivers.size(), std::size_t{1}); // Core Audio only
        QVERIFY(!has(AudioDriver::Asio) && !has(AudioDriver::Jack) && !has(AudioDriver::Alsa));
        QCOMPARE(apiName(AudioDriver::System), u"Core Audio"_s);
#else
        QVERIFY(has(AudioDriver::Jack) && has(AudioDriver::Alsa));
        QVERIFY(!has(AudioDriver::Asio));
        QCOMPARE(apiName(AudioDriver::System), u"PulseAudio"_s);
#endif
    }

#ifdef Q_OS_LINUX
    // The JACK server going away: RtAudio closes the stream itself, on a
    // thread of its own, and reports the disconnect from inside that close.
    // Closing it again meanwhile (as recovering does) must wait for that
    // thread, never close what it is closing. The test holds RtAudio's thread
    // inside the report (it waits on the error lock) to close at that moment.
    void theJackServerGoingAwayIsSurvived()
    {
        if (QStandardPaths::findExecutable(u"jackd"_s).isEmpty()) QSKIP("jackd is not installed");
        // (One name every run: JACK keeps a few servers' names, and one that
        // ended badly keeps its place until the name is used again.)
        const QByteArray server = "gigchain-test";
        qputenv("JACK_DEFAULT_SERVER", server);
        QProcess jackd;
        const auto stop = qScopeGuard([&jackd] {
            qunsetenv("JACK_DEFAULT_SERVER");
            if (jackd.state() == QProcess::NotRunning) return;
            jackd.terminate();
            if (!jackd.waitForFinished(3000)) jackd.kill();
            jackd.waitForFinished(3000);
        });
        jackd.setProcessChannelMode(QProcess::MergedChannels);
        jackd.start(u"jackd"_s, {u"-n"_s, QString::fromLatin1(server), u"-d"_s, u"dummy"_s, u"-r"_s, u"48000"_s,
                                 u"-p"_s, u"256"_s});
        QVERIFY2(jackd.waitForStarted(), qPrintable(jackd.errorString()));
        const auto jackOutput = [] {
            const auto outputs = AudioDevice::listOutputs();
            const auto found = std::ranges::find_if(outputs, [](const AudioDeviceInfo& d) { return d.api == AudioApi::Jack; });
            return found == outputs.end() ? std::optional<QString>{} : std::optional<QString>{found->name};
        };
        std::optional<QString> name;
        for (int i = 0; i < 100 && !(name = jackOutput()); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        QVERIFY2(name.has_value(), jackd.readAll().constData());

        AudioDevice device;
        std::atomic<int> blocks{0};
        const auto opened = device.open(DeviceChoice{.api = AudioApi::Jack, .name = *name}, 256,
                                        [&](AudioBlock out, const AudioInputs&) {
            std::fill_n(out.left, out.frames, 0.0F);
            std::fill_n(out.right, out.frames, 0.0F);
            blocks.fetch_add(1);
        });
        QVERIFY2(opened.has_value(), opened ? "" : qPrintable(opened.error().message));
        waitForBlocks(blocks, 5);
        QVERIFY(blocks.load() >= 5);

        // RtAudio's closing thread stops in its report until released.
        std::atomic<bool> holding{false};
        std::atomic<bool> release{false};
        std::thread holder([&] {
            const std::scoped_lock lock(device.m_errorMutex);
            holding = true;
            while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        });
        while (!holding) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        jackd.terminate();
        for (int i = 0; i < 400 && !device.m_deviceLost; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        QVERIFY2(device.m_deviceLost, "the JACK server's going away was not reported");

        // Closing now, as recovering does; RtAudio's thread goes on shortly.
        std::thread releaser([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            release = true;
        });
        device.close();
        releaser.join();
        holder.join();
        QVERIFY(!device.isOpen());
        QVERIFY(jackd.waitForFinished(5000));

        // And the recovery says what happened (the JACK output is gone).
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"reported:.*Jack server is shutting down"_s));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"stopped working"_s));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"until it is back|No audio output is available"_s));
        const std::vector<Notice> notices = device.poll();
        QVERIFY2(joined(notices).contains(u"until it is back"_s) || joined(notices).contains(u"No audio output"_s),
                 qPrintable(joined(notices)));
    }

    // #109: a new buffer size applies while the app plays: the JACK server is
    // asked for it through the stream's own client, and the stream follows.
    void aNewSizeIsAskedOfTheJackServer()
    {
        if (QStandardPaths::findExecutable(u"jackd"_s).isEmpty()) QSKIP("jackd is not installed");
        const QByteArray server = "gigchain-test-size";
        qputenv("JACK_DEFAULT_SERVER", server);
        QProcess jackd;
        const auto stop = qScopeGuard([&jackd] {
            qunsetenv("JACK_DEFAULT_SERVER");
            if (jackd.state() == QProcess::NotRunning) return;
            jackd.terminate();
            if (!jackd.waitForFinished(3000)) jackd.kill();
            jackd.waitForFinished(3000);
        });
        jackd.setProcessChannelMode(QProcess::MergedChannels);
        jackd.start(u"jackd"_s, {u"-n"_s, QString::fromLatin1(server), u"-d"_s, u"dummy"_s, u"-r"_s, u"48000"_s,
                                 u"-p"_s, u"256"_s});
        QVERIFY2(jackd.waitForStarted(), qPrintable(jackd.errorString()));
        std::optional<QString> name;
        for (int i = 0; i < 100 && !name; ++i) {
            const auto outputs = AudioDevice::listOutputs();
            const auto found = std::ranges::find_if(outputs, [](const AudioDeviceInfo& d) { return d.api == AudioApi::Jack; });
            if (found != outputs.end()) name = found->name;
            else std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        QVERIFY2(name.has_value(), jackd.readAll().constData());

        AudioDevice device;
        std::atomic<int> blocks{0};
        std::atomic<int> lastFrames{0};
        const auto opened = device.open(DeviceChoice{.api = AudioApi::Jack, .name = *name}, 256,
                                        [&](AudioBlock out, const AudioInputs&) {
            std::fill_n(out.left, out.frames, 0.0F);
            std::fill_n(out.right, out.frames, 0.0F);
            lastFrames.store(static_cast<int>(out.frames));
            blocks.fetch_add(1);
        });
        QVERIFY2(opened.has_value(), opened ? "" : qPrintable(opened.error().message));
        waitForBlocks(blocks, 5);
        QCOMPARE(device.serverBlock(), 256);

        // Smaller, for the stage: the server and the stream both run at it.
        const auto smaller = device.askServerSize(128);
        QVERIFY2(smaller.has_value(), smaller ? "" : qPrintable(smaller.error().message));
        QCOMPARE(device.serverBlock(), 128);
        blocks = 0;
        waitForBlocks(blocks, 5);
        QCOMPARE(lastFrames.load(), 128);
        QVERIFY(device.isOpen()); // followed, not opened again

        // Bigger than the stream was opened at (rendered in pieces of it).
        const auto bigger = device.askServerSize(512);
        QVERIFY2(bigger.has_value(), bigger ? "" : qPrintable(bigger.error().message));
        QCOMPARE(device.serverBlock(), 512);
        blocks = 0;
        waitForBlocks(blocks, 5);
        QVERIFY(blocks.load() >= 5);

        // More than any server runs at: refused, said why, and nothing changes.
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"kept its buffer size of 512 samples.*out of range"_s));
        const auto tooBig = device.askServerSize(16384);
        QVERIFY(!tooBig.has_value());
        QVERIFY2(tooBig.error().message.contains(u"out of range"_s), qPrintable(tooBig.error().message));
        QCOMPARE(device.serverBlock(), 512);
        QVERIFY(device.poll().empty()); // (the follows were said already: nothing left to tell)
        device.close();
    }
#endif

    // Only JACK's server changes size while the app plays (#109): other
    // outputs, or none open, say so.
    void aSizeIsAskedOnlyOfAJackServer()
    {
        AudioDevice device;
        const auto none = device.askServerSize(128);
        QVERIFY(!none.has_value());
        QVERIFY2(none.error().message.contains(u"Only JACK"_s), qPrintable(none.error().message));
    }

    // #81: while a stop is under way the callback plays silence and calls no
    // plugin (PipeWire's JACK cancels the audio thread: never inside a plugin),
    // and it is counted while it runs, so the stop knows when none is.
    void aQuietCallbackCallsNoPlugin()
    {
        AudioDevice device;
        int rendered = 0;
        device.m_render = [&](AudioBlock, const AudioInputs&) { ++rendered; };
        device.m_outputChannels = 2;
        device.m_quiet.store(true);
        constexpr std::size_t kFrames = 64;
        std::vector<float> out(2 * kFrames, 0.5F);
        QCOMPARE(AudioDevice::callback(out.data(), nullptr, kFrames, 0.0, 0, &device), 0);
        QCOMPARE(rendered, 0);
        QVERIFY(std::ranges::all_of(out, [](float s) { return s == 0.0F; }));
        QCOMPARE(device.m_inCallback.load(), 0); // (left again)
    }

    // #82: JACK's graph at another size than the stream: RtAudio refuses every
    // cycle with a warning. Not logged hundreds of times a second: the stream
    // is opened again (at the server's size), once, and the player told.
    void aBufferSizeChangeOpensTheStreamAgain()
    {
        AudioDevice unopened;
        unopened.onError(RTAUDIO_WARNING, "RtApiJack::callbackEvent(): the JACK buffer size has changed ... cannot process!");
        QVERIFY(unopened.m_serverSizeChanged.load());
        QVERIFY(unopened.m_errors.empty()); // not one line per refused cycle

        if (AudioDevice::listOutputs().empty()) QSKIP("No audio outputs on this machine");
        AudioDevice device;
        std::atomic<int> blocks{0};
        QVERIFY(device.open(std::nullopt, 256, [&](AudioBlock out, const AudioInputs&) {
            std::fill_n(out.left, out.frames, 0.0F);
            std::fill_n(out.right, out.frames, 0.0F);
            blocks.fetch_add(1);
        }).has_value());
        waitForBlocks(blocks, 5);
        for (int i = 0; i < 50; ++i) device.onError(RTAUDIO_WARNING, "RtApiJack::callbackEvent(): the JACK buffer size has changed ... cannot process!");
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"runs at another block size"_s));
        const std::vector<Notice> notices = device.poll();
        QVERIFY2(joined(notices).contains(u"changed its buffer size"_s), qPrintable(joined(notices)));
        QVERIFY(device.isOpen());
        QVERIFY(!device.m_serverSizeChanged.load());
        const int before = blocks.load();
        waitForBlocks(blocks, before + 5);
        QVERIFY2(blocks.load() >= before + 5, "no sound after opening it again");
        QVERIFY(device.poll().empty()); // once

        // Paused on purpose: it stays paused; the reopen waits for resume().
        QVERIFY(device.pause().has_value());
        device.onError(RTAUDIO_WARNING, "RtApiJack::callbackEvent(): the JACK buffer size has changed ... cannot process!");
        device.m_lastSizeReopen = {}; // (the pause alone holds it back)
        QVERIFY(device.poll().empty());
        QVERIFY(!device.m_rtaudio->isStreamRunning());
        QVERIFY(device.resume().has_value());
        device.m_lastSizeReopen = {}; // (the one-a-second limit is not under test here)
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"runs at another block size"_s));
        QVERIFY2(joined(device.poll()).contains(u"changed its buffer size"_s), "not opened again after resume()");
    }

    // #106: PipeWire's graph runs at another size than the stream opened at,
    // and RtAudio (patched) follows it. A block bigger than the one the
    // plugins were prepared for is rendered in pieces, in order, never refused
    // and never past the prepared size; each output and input keeps its place.
    void aBlockBiggerThanPreparedIsRenderedInPieces()
    {
        AudioDevice device;
        device.m_outputChannels = 4;
        device.m_inputChannels = 1;
        device.m_maxBlock = 256;
        constexpr std::size_t kFrames = 600;
        std::vector<int> pieces;
        device.m_render = [&](AudioBlock out, const AudioInputs& in) {
            pieces.push_back(out.frames);
            if (in.frames != out.frames || in.channels.size() != 1) return; // (checked below: nothing written)
            std::copy_n(in.channels.front(), out.frames, out.left);
            std::fill_n(out.right, out.frames, 2.0F);
            for (float* extra : device.extraOutputs()) std::fill_n(extra, out.frames, 3.0F);
        };
        std::vector<float> input(kFrames);
        std::iota(input.begin(), input.end(), 0.0F);
        std::vector<float> out(4 * kFrames, -1.0F);
        QCOMPARE(AudioDevice::callback(out.data(), input.data(), kFrames, 0.0, 0, &device), 0);
        QCOMPARE(pieces, (std::vector<int>{256, 256, 88}));
        const auto at = [&out](std::size_t channel) { return std::span<const float>(out).subspan(channel * kFrames, kFrames); };
        QVERIFY(std::ranges::equal(at(0), input)); // the left: the input, in order
        QVERIFY(std::ranges::all_of(at(1), [](float s) { return s == 2.0F; }));
        QVERIFY(std::ranges::all_of(at(2), [](float s) { return s == 3.0F; }));
        QVERIFY(std::ranges::all_of(at(3), [](float s) { return s == 3.0F; }));
    }

    // #106: RtAudio says once that the stream follows the server's new size:
    // nothing to open again, no error to log per cycle; the size and latency
    // now are the server's.
    void aServerSizeFollowedNeedsNoReopen()
    {
        AudioDevice device;
        device.m_sampleRate = 48000.0;
        device.m_maxBlock = 256;
        device.onError(RTAUDIO_WARNING, "RtApiJack::callbackEvent(): the JACK buffer size changed from 256 to 1024 frames: following it");
        QVERIFY(!device.m_serverSizeChanged.load());
        QVERIFY(device.m_errors.empty());
        QVERIFY(device.poll().empty());
        QCOMPARE(device.serverBlock(), 1024);
        // A refusal (a size too big to follow) then a follow before the next
        // poll: the stream plays at the server's size, so nothing is opened
        // again (a reopen would cut the sound for nothing).
        device.onError(RTAUDIO_WARNING, "RtApiJack::callbackEvent(): the JACK buffer size has changed (server 16384 frames, stream 1024) ... cannot process!");
        device.onError(RTAUDIO_WARNING, "RtApiJack::callbackEvent(): the JACK buffer size changed from 1024 to 512 frames: following it");
        QVERIFY2(!device.m_serverSizeChanged.load(), "a refusal from before the follow would open the stream again");
        QCOMPARE(device.maxBlock(), 256); // (the plugins' size: blocks bigger are rendered in pieces)
        QCOMPARE(qRound(device.latencyMs() * 10.0), 213);
    }

    // #106: a server whose size will not settle (refused again after every
    // reopen): the stream is opened again a few times, further apart each
    // time, then the player is told, instead of a cut every second forever.
    // The log names the server's size, not only the stream's.
    void aReopenThatNeverSettlesStops()
    {
        if (AudioDevice::listOutputs().empty()) QSKIP("No audio outputs on this machine");
        AudioDevice device;
        std::atomic<int> blocks{0};
        QVERIFY(device.open(std::nullopt, 256, [&](AudioBlock out, const AudioInputs&) {
            std::fill_n(out.left, out.frames, 0.0F);
            std::fill_n(out.right, out.frames, 0.0F);
            blocks.fetch_add(1);
        }).has_value());
        constexpr const char* kRefused = "RtApiJack::callbackEvent(): the JACK buffer size has changed (server 1024 frames, stream 256) ... cannot process!";
        const auto now = std::chrono::steady_clock::now();
        device.onError(RTAUDIO_WARNING, kRefused);
        // One second after the last reopen is too soon after the first (the gap grows).
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"another block size \\( 1024 frames\\)"_s));
        QVERIFY(joined(device.poll()).contains(u"changed its buffer size"_s));
        device.onError(RTAUDIO_WARNING, kRefused);
        device.m_lastSizeReopen = now - std::chrono::milliseconds(1500);
        QVERIFY2(device.poll().empty(), "opened again only 1.5 s after the last time");
        int reopens = 1;
        for (; reopens < 20; ++reopens) {
            device.onError(RTAUDIO_WARNING, kRefused);
            device.m_lastSizeReopen = {};
            QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"another block size \\( 1024 frames\\)|keeps changing"_s));
            const QString said = joined(device.poll());
            if (said.contains(u"keeps changing"_s)) break;
            QVERIFY2(said.contains(u"changed its buffer size"_s), qPrintable(said));
        }
        QVERIFY2(reopens <= 6, qPrintable(u"opened again %1 times"_s.arg(reopens)));
        // Given up: no more reopens until the player chooses the output again.
        device.onError(RTAUDIO_WARNING, kRefused);
        device.m_lastSizeReopen = {};
        QVERIFY(device.poll().empty());
    }

    // Around #106: the wanted device is there again but will not open (here a
    // rate it cannot run at): the stand-in plays on, never closed to try, and
    // the player is told once, not every few seconds.
    void aWantedDeviceThatWillNotOpenLeavesTheStandInPlaying()
    {
        if (AudioDevice::listOutputs().empty()) QSKIP("No audio outputs on this machine");
        AudioDevice device;
        std::atomic<int> blocks{0};
        QVERIFY(device.open(std::nullopt, 256, [&](AudioBlock out, const AudioInputs&) {
            std::fill_n(out.left, out.frames, 0.0F);
            std::fill_n(out.right, out.frames, 0.0F);
            blocks.fetch_add(1);
        }).has_value());
        waitForBlocks(blocks, 10);
        device.standIn(DeviceChoice{.api = AudioApi::System, .name = device.deviceName()}, 12345, std::nullopt);
        device.m_lastLook = {};
        const double playedFor = device.m_rtaudio->getStreamTime();
        QVERIFY(playedFor > 0.0);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"cannot run at 12345 Hz"_s));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"would not open"_s));
        const QString said = joined(device.poll());
        QVERIFY2(said.contains(u"would not open"_s), qPrintable(said));
        QVERIFY2(device.m_rtaudio->getStreamTime() >= playedFor, "the stand-in was closed and opened again");
        device.m_lastLook = {};
        device.m_takeBackAt = {};
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"cannot run at 12345 Hz"_s));
        QVERIFY(device.poll().empty()); // told once
        QVERIFY(device.m_rtaudio->getStreamTime() >= playedFor);
        QVERIFY(device.standingIn());
    }

    void unknownDeviceIsAnError()
    {
        AudioDevice device;
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"No audio output named \"No Such Device\""_s));
        const auto opened =
            device.open(DeviceChoice{.api = AudioApi::System, .name = u"No Such Device"_s}, 256, [](AudioBlock, const AudioInputs&) {});
        QVERIFY(!opened);
        QVERIFY(opened.error().code == core::ErrorCode::InvalidData);
        QVERIFY(!device.isOpen());
    }
};

QTEST_GUILESS_MAIN(TestAudioDevice)
#include "tst_audio_device.moc"
