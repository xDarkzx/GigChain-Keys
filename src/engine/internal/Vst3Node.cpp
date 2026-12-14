#include "Vst3Node.h"

#include "ComponentHandler.h"
#include "EngineLog.h"
#include "gigchain/platform/Process.h"
#include "PluginModules.h"
#include "Vst3Clock.h"
#include "Vst3MidiOut.h"
#include "Vst3RunLoop.h"
#include "EditorSizing.h"
#include "gigchain/core/Checks.h"

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#include "public.sdk/source/vst/hosting/processdata.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QFileInfo>
#include <QScopedValueRollback>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <bitset>
#include <cmath>
#include <exception>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace Qt::StringLiterals;
using namespace Steinberg;

namespace gigchain::engine {
namespace {

// Points each parameter queue holds without allocating: the SDK's
// ParameterValueQueue reserves 5 (kQueueReservedPoints, parameterchanges.cpp).
constexpr int32 kMaxPointsPerBlock = 5;
// Parameter queues reserved for knobs mapped to parameters, beyond the
// plugin's own MIDI controllers: different parameters moved in one block.
constexpr int32 kMappedParameterRoom = 32;

// One host context for the whole process, installed before the first plugin
// loads (DirectPlugProvider reads it from PluginContextFactory).
Vst::HostApplication& hostContext()
{
    static Vst::HostApplication host;
    static const bool installed = [] {
        Vst::PluginContextFactory::instance().setPluginContext(&host);
        return true;
    }();
    (void)installed;
    return host;
}


// kNotImplemented means "nothing to do" for optional calls; anything else
// that is not kResultOk is a real failure.
bool succeeded(tresult result)
{
    return result == kResultOk || result == kNotImplemented;
}

// Activates the main audio buses in one direction (bus 0 when none is marked
// main). A plugin that refuses is a load error, never ignored.
core::Result<void> activateMainBuses(Vst::IComponent& component, Vst::BusDirection direction, const QString& name)
{
    const int32 count = component.getBusCount(Vst::kAudio, direction);
    bool any = false;
    for (int32 i = 0; i < count; ++i) {
        Vst::BusInfo info{};
        if (component.getBusInfo(Vst::kAudio, direction, i, info) != kResultOk || info.busType != Vst::kMain) continue;
        if (!succeeded(component.activateBus(Vst::kAudio, direction, i, true))) {
            return core::fail(core::ErrorCode::InvalidData,
                              (direction == Vst::kInput
                                   ? QCoreApplication::translate("Engine", "%1 refused to activate its audio input bus %2")
                                   : QCoreApplication::translate("Engine", "%1 refused to activate its audio output bus %2"))
                                  .arg(name)
                                  .arg(i));
        }
        any = true;
    }
    if (!any && count > 0 && !succeeded(component.activateBus(Vst::kAudio, direction, 0, true))) {
        return core::fail(core::ErrorCode::InvalidData,
                          (direction == Vst::kInput
                               ? QCoreApplication::translate("Engine", "%1 refused to activate its audio input bus %2")
                               : QCoreApplication::translate("Engine", "%1 refused to activate its audio output bus %2"))
                              .arg(name)
                              .arg(0));
    }
    return {};
}

// Vst::Event is the SDK's tagged union: each builder sets the tag (type) with
// the member it fills, so the member read later always matches the tag.
// NOLINTBEGIN(cppcoreguidelines-pro-type-union-access)
Vst::Event noteOnEvent(int32 sampleOffset, int channel, int pitch, int velocity)
{
    Vst::Event event{};
    event.sampleOffset = sampleOffset;
    event.type = Vst::Event::kNoteOnEvent;
    event.noteOn.channel = static_cast<int16>(channel);
    event.noteOn.pitch = static_cast<int16>(pitch);
    event.noteOn.velocity = static_cast<float>(velocity) / 127.0F;
    event.noteOn.noteId = -1;
    return event;
}

Vst::Event noteOffEvent(int32 sampleOffset, int channel, int pitch, int velocity)
{
    Vst::Event event{};
    event.sampleOffset = sampleOffset;
    event.type = Vst::Event::kNoteOffEvent;
    event.noteOff.channel = static_cast<int16>(channel);
    event.noteOff.pitch = static_cast<int16>(pitch);
    event.noteOff.velocity = static_cast<float>(velocity) / 127.0F;
    event.noteOff.noteId = -1;
    return event;
}

Vst::Event polyPressureEvent(int32 sampleOffset, int channel, int pitch, int pressure)
{
    Vst::Event event{};
    event.sampleOffset = sampleOffset;
    event.type = Vst::Event::kPolyPressureEvent;
    event.polyPressure.channel = static_cast<int16>(channel);
    event.polyPressure.pitch = static_cast<int16>(pitch);
    event.polyPressure.pressure = static_cast<float>(pressure) / 127.0F;
    event.polyPressure.noteId = -1;
    return event;
}

// A bus's channel pointers. The SDK keeps the 32- and 64-bit ones in a union;
// activate() sets every node up for 32-bit samples.
std::span<Vst::Sample32*> channels32(const Vst::AudioBusBuffers& bus)
{
    return {bus.channelBuffers32, static_cast<std::size_t>(std::max(bus.numChannels, 0))};
}
// NOLINTEND(cppcoreguidelines-pro-type-union-access)

// A plugin's two halves (its sound and its window) talk to each other directly,
// as in hosts built on JUCE. The SDK's PlugProvider puts a ConnectionProxy
// between them that drops every message not sent from the UI thread, and
// analysers send what they measure from the audio thread: FabFilter Pro-Q 3's
// spectrum never reached its window (#61; measured: 86 of its 96 messages in
// 3.5 s came from the audio thread).
class DirectPlugProvider : public Vst::PlugProvider
{
public:
    using Vst::PlugProvider::PlugProvider;
    ~DirectPlugProvider() override { disconnectDirectly(); }
    DirectPlugProvider(const DirectPlugProvider&) = delete;
    DirectPlugProvider& operator=(const DirectPlugProvider&) = delete;
    DirectPlugProvider(DirectPlugProvider&&) = delete;
    DirectPlugProvider& operator=(DirectPlugProvider&&) = delete;

    // The SDK's PlugProvider::initialize (setupPlugin), step for step, but the
    // halves connected directly, and once: a plugin may refuse to connect again
    // (TDR Kotelnikov's window does), so they are never connected to the proxies
    // first. The plugin is terminated by the base class's destructor.
    core::Result<void> setUp(const QString& name)
    {
        FUnknown* const host = Vst::PluginContextFactory::instance().getPluginContext();
        component = factory.createInstance<Vst::IComponent>(classInfo.ID());
        if (!component) return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 could not be created").arg(name));
        const FUnknownPtr<IPluginBase> componentBase(component);
        if (!componentBase || componentBase->initialize(host) != kResultOk) {
            component = nullptr;
            return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 failed to initialise").arg(name));
        }
        // One object, sound and window: nothing to connect.
        if (const FUnknownPtr<Vst::IEditController> single(component); single) {
            controller = single;
            return {};
        }
        TUID controllerId{};
        if (component->getControllerClassId(controllerId) != kResultTrue) { // NOLINT(cppcoreguidelines-pro-bounds-array-to-pointer-decay): the SDK's TUID is a char array
            // (The SDK's provider refuses these too: its connection fails without a controller.)
            return core::fail(core::ErrorCode::InvalidData,
                              QCoreApplication::translate("Engine", "%1 does not name its window half (edit controller)").arg(name));
        }
        controller = factory.createInstance<Vst::IEditController>(VST3::UID(controllerId));
        if (!controller) {
            return core::fail(core::ErrorCode::InvalidData,
                              QCoreApplication::translate("Engine", "%1's window half (edit controller) could not be created").arg(name));
        }
        const FUnknownPtr<IPluginBase> controllerBase(controller);
        if (!controllerBase || controllerBase->initialize(host) != kResultOk) {
            controller = nullptr; // (the sound half is terminated by the destructor)
            return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1's window half failed to initialise").arg(name));
        }
        const FUnknownPtr<Vst::IConnectionPoint> fromComponent(component);
        const FUnknownPtr<Vst::IConnectionPoint> fromController(controller);
        if (!fromComponent || !fromController) {
            return core::fail(core::ErrorCode::InvalidData,
                              QCoreApplication::translate("Engine", "%1's halves cannot be connected to each other").arg(name));
        }
        m_component = fromComponent;
        m_controller = fromController;
        if (fromComponent->connect(fromController) != kResultTrue) {
            return core::fail(core::ErrorCode::InvalidData,
                              QCoreApplication::translate("Engine", "%1's sound refused to connect to its window").arg(name));
        }
        m_componentConnected = true;
        if (fromController->connect(fromComponent) != kResultTrue) {
            return core::fail(core::ErrorCode::InvalidData,
                              QCoreApplication::translate("Engine", "%1's window refused to connect to its sound").arg(name));
        }
        m_controllerConnected = true;
        return {};
    }

private:
    // Before the plugin is terminated (the base class's destructor): each
    // connection that was made, undone.
    void disconnectDirectly() noexcept
    {
        if (m_componentConnected && m_component->disconnect(m_controller) != kResultTrue) {
            qCWarning(lcEngine).noquote() << classInfo.name().c_str() << "(sound) refused to disconnect from its window";
        }
        if (m_controllerConnected && m_controller->disconnect(m_component) != kResultTrue) {
            qCWarning(lcEngine).noquote() << classInfo.name().c_str() << "(window) refused to disconnect from its sound";
        }
        m_componentConnected = false;
        m_controllerConnected = false;
        m_component = nullptr;
        m_controller = nullptr;
    }

    IPtr<Vst::IConnectionPoint> m_component;
    IPtr<Vst::IConnectionPoint> m_controller;
    bool m_componentConnected = false;
    bool m_controllerConnected = false;
};

} // namespace

struct Vst3Node::Impl
{
    VST3::Hosting::Module::Ptr module;
    IPtr<DirectPlugProvider> provider;
    IPtr<Vst::IComponent> component;
    IPtr<Vst::IAudioProcessor> processor;
    IPtr<Vst::IEditController> controller;
    ComponentHandler componentHandler;
    Vst::HostProcessData data;
    // (Room for a Note Off before each Note On too: a key pressed again while held, process().)
    Vst::EventList events{2 * kMaxStripEventsPerBlock};
    // What it sends out, when it has a MIDI output (a MIDI FX, #132).
    bool midiOut = false;
    CountingEventList outputEvents{kMaxStripEventsPerBlock};
    Vst::ParameterChanges parameterChanges;
    // Where the plugin says which parameters it moved itself this block (its own
    // MIDI mapping, a modulation, a snapshot): its window is told after (#60).
    static constexpr int32 kOutputParameterRoom = 128;
    Vst::ParameterChanges outputChanges{kOutputParameterRoom};
    Vst::ProcessContext context{};
    QString name;
    QString bundlePath;
    bool instrument = false;
    bool active = false;
    int maxBlock = 0;
    // The audio thread cannot log; it counts problems here and the main
    // thread reports them (Vst3Node::takeProblems()).
    std::atomic<uint64_t> processFailures{0};
    std::atomic<uint64_t> droppedEvents{0};
    std::atomic<uint64_t> oversizedBlocks{0};
    // Notes currently held, per MIDI channel (audio thread only), and a
    // main-thread request to release them on the next block.
    std::bitset<std::size_t{16} * 128> heldNotes;
    std::atomic<bool> releaseRequested{false};
    // MIDI controllers (sustain pedal, mod wheel, pitch bend, aftertouch) as
    // the plugin's own parameters, per MIDI channel: VST3 plugins take no raw
    // controllers, the host translates them (IMidiMapping). Built at load.
    std::array<std::array<Vst::ParamID, Vst::kCountCtrlNumber>, 16> midiMapping{};
    // Parameters that moved on the audio thread, set by the host (mapped knobs) or
    // by the plugin itself (outputChanges), for the main thread to show in the
    // plugin's own window. A mailbox per parameter, made at load (`echoIds`
    // sorted, `echoValues` beside it): the latest value of each, so no move of
    // one parameter is lost to another's. 0 = nothing new; else kNewValue | its
    // value's float bits.
    static constexpr uint64_t kNewValue = uint64_t{1} << 32U;
    std::vector<Vst::ParamID> echoIds;
    std::vector<std::atomic<uint64_t>> echoValues;

    // Main thread, at load: a mailbox for each of the plugin's parameters.
    void makeEchoMailboxes()
    {
        echoIds.clear();
        if (!controller) return;
        const int32 count = controller->getParameterCount();
        echoIds.reserve(static_cast<std::size_t>(std::max(count, 0)));
        for (int32 i = 0; i < count; ++i) {
            Vst::ParameterInfo info{};
            if (controller->getParameterInfo(i, info) == kResultOk) echoIds.push_back(info.id);
        }
        std::ranges::sort(echoIds);
        const auto [first, last] = std::ranges::unique(echoIds);
        echoIds.erase(first, last);
        echoValues = std::vector<std::atomic<uint64_t>>(echoIds.size());
    }

    // Audio thread: a parameter's new value, for the main thread to show in its
    // window (no allocation: a binary search of the ids made at load).
    void echo(Vst::ParamID id, double value) noexcept
    {
        const auto found = std::ranges::lower_bound(echoIds, id);
        if (found == echoIds.end() || *found != id) {
            droppedEchoes.fetch_add(1, std::memory_order_relaxed); // (not one it listed at load)
            return;
        }
        const uint64_t packed = kNewValue | std::bit_cast<uint32_t>(static_cast<float>(std::clamp(value, 0.0, 1.0)));
        echoValues.at(static_cast<std::size_t>(found - echoIds.begin())).store(packed, std::memory_order_relaxed);
    }
    std::atomic<uint64_t> droppedEchoes{0}; // moves of parameters it did not list (its window misses them)

    // Main thread, at load: asks the plugin which parameter each controller
    // moves, and reserves a queue for each (and for mapped knobs) so the
    // audio thread never allocates.
    void mapMidiControllers()
    {
        for (auto& channel : midiMapping) channel.fill(Vst::kNoParamId);
        std::set<Vst::ParamID> used;
        FUnknownPtr<Vst::IMidiMapping> mapping(controller);
        if (mapping && component->getBusCount(Vst::kEvent, Vst::kInput) > 0) {
            for (int16 channel = 0; channel < 16; ++channel) {
                for (Vst::CtrlNumber number = 0; number < Vst::kCountCtrlNumber; ++number) {
                    Vst::ParamID id = Vst::kNoParamId;
                    if (mapping->getMidiControllerAssignment(0, channel, number, id) == kResultTrue &&
                        id != Vst::kNoParamId) {
                        midiMapping.at(static_cast<std::size_t>(channel)).at(static_cast<std::size_t>(number)) = id;
                        used.insert(id);
                    }
                }
            }
        }
        parameterChanges.setMaxParameters(static_cast<int32>(used.size()) + kMappedParameterRoom);
        const Vst::ParamID sustain = midiMapping.front().at(Vst::kCtrlSustainOnOff);
        qCInfo(lcEngine).noquote() << name << "maps" << used.size() << "parameters to MIDI controllers; sustain pedal"
                                   << (sustain != Vst::kNoParamId ? u"mapped"_s : u"not used"_s);
    }

    // Audio thread: a controller move as a change of the parameter it is
    // mapped to (nothing when the plugin does not use that controller).
    void sendController(int channel, Vst::CtrlNumber number, Vst::ParamValue value, int32 sampleOffset) noexcept
    {
        if (channel < 0 || channel >= 16 || number < 0 || number >= Vst::kCountCtrlNumber) return;
        const Vst::ParamID id = midiMapping.at(static_cast<std::size_t>(channel)).at(static_cast<std::size_t>(number));
        if (id == Vst::kNoParamId) return;
        setParameter(id, value, sampleOffset);
        echo(id, value); // (its window follows too: a keyboard's knob mapped by the plugin itself, #60)
    }

    // Audio thread: a parameter change in this block's queue.
    void setParameter(Vst::ParamID id, Vst::ParamValue value, int32 sampleOffset) noexcept
    {
        int32 index = 0;
        Vst::IParamValueQueue* queue = parameterChanges.addParameterData(id, index);
        if (queue == nullptr) {
            droppedEvents.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        // Each queue has room for kMaxPointsPerBlock without allocating; a
        // further move in the same block replaces the last one.
        if (const int32 points = queue->getPointCount(); points >= kMaxPointsPerBlock) {
            Vst::ParamValue previous = 0.0;
            queue->getPoint(points - 1, sampleOffset, previous);
        }
        queue->addPoint(sampleOffset, value, index);
    }

    // Audio thread: where the music is, for this block (VST3 ProcessContext).
    void setTime(const TimeInfo& time) noexcept { fillVst3Context(context, time); }

    core::Result<void> activate(double sampleRate, int block)
    {
        // Steinberg's host order: activate buses, then setupProcessing, then
        // setActive / setProcessing.
        if (auto r = activateMainBuses(*component, Vst::kInput, name); !r) return r;
        if (auto r = activateMainBuses(*component, Vst::kOutput, name); !r) return r;
        if (component->getBusCount(Vst::kEvent, Vst::kInput) > 0 &&
            !succeeded(component->activateBus(Vst::kEvent, Vst::kInput, 0, true))) {
            return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 refused to activate its MIDI input").arg(name));
        }
        // Its MIDI output (an arpeggiator's, a strummer's): played as a MIDI FX (#132).
        midiOut = component->getBusCount(Vst::kEvent, Vst::kOutput) > 0;
        if (midiOut && !succeeded(component->activateBus(Vst::kEvent, Vst::kOutput, 0, true))) {
            return core::fail(core::ErrorCode::InvalidData,
                              QCoreApplication::translate("Engine", "%1 refused to activate its MIDI output").arg(name));
        }
        Vst::ProcessSetup setup{.processMode = Vst::kRealtime,
                                .symbolicSampleSize = Vst::kSample32,
                                .maxSamplesPerBlock = block,
                                .sampleRate = sampleRate};
        if (processor->setupProcessing(setup) != kResultOk) {
            return core::fail(core::ErrorCode::InvalidData,
                              QCoreApplication::translate("Engine", "%1 does not support %2 Hz / %3-sample blocks")
                                  .arg(name)
                                  .arg(sampleRate)
                                  .arg(block));
        }

        data.prepare(*component, block, Vst::kSample32);
        context.sampleRate = sampleRate;
        setTime(TimeInfo{.tempo = 120.0,
                         .sampleRate = sampleRate,
                         .samplePosition = 0,
                         .ppqPosition = 0.0,
                         .barStartPpq = 0.0,
                         .timeSigNumerator = 4,
                         .timeSigDenominator = 4}); // until the first block says otherwise
        data.inputEvents = &events;
        data.outputEvents = midiOut ? &outputEvents : nullptr;
        data.inputParameterChanges = &parameterChanges;
        data.outputParameterChanges = &outputChanges;
        data.processContext = &context;

        if (!succeeded(component->setActive(true))) {
            data.unprepare();
            return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 failed to activate").arg(name));
        }
        if (!succeeded(processor->setProcessing(true))) {
            if (!succeeded(component->setActive(false))) {
                qCWarning(lcEngine).noquote() << name << "also failed to deactivate after a failed start";
            }
            data.unprepare();
            return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 failed to start processing").arg(name));
        }
        active = true;
        maxBlock = block;
        return {};
    }

    // Main thread. Failures here cannot be undone, but they are logged.
    void deactivate()
    {
        if (!active) return;
        if (!succeeded(processor->setProcessing(false))) {
            qCWarning(lcEngine).noquote() << name << "reported an error when stopping processing";
        }
        if (!succeeded(component->setActive(false))) {
            qCWarning(lcEngine).noquote() << name << "reported an error when deactivating";
        }
        data.unprepare();
        active = false;
    }
};

core::Result<std::shared_ptr<Vst3Node>> Vst3Node::loadUnlogged(const QString& bundlePath, double sampleRate, int maxBlock)
{
    if (!QFileInfo::exists(bundlePath)) {
        return core::fail(core::ErrorCode::FileNotFound, QCoreApplication::translate("Engine", "Plugin not found: %1").arg(bundlePath));
    }
    if (!bundlePath.endsWith(u".vst3"_s, Qt::CaseInsensitive)) {
        return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 is not a .vst3 plugin").arg(bundlePath));
    }
    try {
        const platform::SilentLoaderErrors silent;
        hostContext();
        auto impl = std::make_unique<Impl>();

        std::string error;
        impl->module = PluginModules::get(bundlePath, error); // shared with its other instances
        if (!impl->module) {
            return core::fail(core::ErrorCode::InvalidData,
                              QCoreApplication::translate("Engine", "Not a loadable VST3 plugin: %1 (%2)")
                                  .arg(bundlePath, QString::fromStdString(error)));
        }

        const auto factory = impl->module->getFactory();
        for (const auto& info : factory.classInfos()) {
            if (info.category() != kVstAudioEffectClass) continue;
            impl->name = QString::fromStdString(info.name());
            impl->bundlePath = bundlePath;
            impl->instrument = QString::fromStdString(info.subCategoriesString()).contains(u"Instrument"_s);
            impl->provider = owned(new DirectPlugProvider(factory, info, true));
            break;
        }
        if (!impl->provider) {
            return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 contains no audio processor").arg(bundlePath));
        }
        if (auto set = impl->provider->setUp(impl->name); !set) return tl::unexpected(set.error());

        impl->component = impl->provider->getComponentPtr();
        impl->controller = impl->provider->getControllerPtr();
        impl->processor = FUnknownPtr<Vst::IAudioProcessor>(impl->component);
        if (!impl->component || !impl->processor) {
            return core::fail(core::ErrorCode::InvalidData,
                              QCoreApplication::translate("Engine", "%1 has no audio processor interface").arg(impl->name));
        }

        // Some plugins only finish initialising once the controller has seen
        // the component's state (Muse notes crashes in editors without this).
        if (impl->controller) {
            if (impl->controller->setComponentHandler(&impl->componentHandler) != kResultOk) {
                qCInfo(lcEngine).noquote() << impl->name << "did not accept a component handler";
            }
            MemoryStream state;
            if (impl->component->getState(&state) == kResultOk && state.getSize() > 0) {
                state.seek(0, IBStream::kIBSeekSet, nullptr);
                if (!succeeded(impl->controller->setComponentState(&state))) {
                    // Not fatal (the plugin still plays), but recorded.
                    qCWarning(lcEngine).noquote() << impl->name << "rejected its own default state";
                }
            }
        }
        impl->mapMidiControllers();
        impl->makeEchoMailboxes();

        if (auto activated = impl->activate(sampleRate, maxBlock); !activated) {
            return tl::unexpected(activated.error());
        }
        return std::make_shared<Vst3Node>(Token{}, std::move(impl));
    } catch (const std::exception& e) {
        return core::fail(core::ErrorCode::InvalidData,
                          QCoreApplication::translate("Engine", "Loading %1 failed: %2").arg(bundlePath, QString::fromUtf8(e.what())));
    } catch (...) {
        return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "Loading %1 failed").arg(bundlePath));
    }
}

core::Result<std::shared_ptr<Vst3Node>> Vst3Node::open(const QString& bundlePath, double sampleRate, int maxBlock)
{
    GC_ONLY_MAIN_THREAD();
    auto node = loadUnlogged(bundlePath, sampleRate, maxBlock);
    if (node) {
        qCInfo(lcEngine).noquote() << "Loaded plugin" << (*node)->name() << "from" << bundlePath;
    } else {
        qCWarning(lcEngine).noquote() << node.error().message;
    }
    return node;
}

Vst3Node::Vst3Node(Token, std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

Vst3Node::~Vst3Node()
{
    // Reverse order of creation; provider termination releases component and
    // controller, and the module is unloaded last.
    m_impl->deactivate();
    m_impl->processor = nullptr;
    m_impl->controller = nullptr;
    m_impl->component = nullptr;
    m_impl->provider = nullptr;
    m_impl->module = nullptr;
}

core::Result<void> Vst3Node::prepare(double sampleRate, int maxBlock)
{
    GC_ONLY_MAIN_THREAD();
    m_impl->deactivate();
    auto activated = m_impl->activate(sampleRate, maxBlock);
    if (!activated) {
        // The node stays inactive and process() outputs silence.
        qCWarning(lcEngine).noquote() << activated.error().message;
    }
    return activated;
}

void Vst3Node::queueParameter(uint32_t id, double value, int32_t sampleOffset) noexcept
{
    Impl& impl = *m_impl;
    const double clamped = std::clamp(value, 0.0, 1.0);
    impl.setParameter(id, clamped, sampleOffset);
    impl.echo(id, clamped);
}

bool Vst3Node::holdsNotes() const noexcept
{
    return m_impl->heldNotes.any();
}

double Vst3Node::parameterValue(uint32_t id) const
{
    GC_ONLY_MAIN_THREAD();
    const Impl& impl = *m_impl;
    if (!impl.controller) return -1.0;
    // (An unknown id reads as the plugin answers it; knobs map known ones.)
    return std::clamp(impl.controller->getParamNormalized(static_cast<Vst::ParamID>(id)), 0.0, 1.0);
}

void Vst3Node::showParameterChanges()
{
    GC_ONLY_MAIN_THREAD();
    Impl& impl = *m_impl;
    if (!impl.controller) return;
    for (std::size_t i = 0; i < impl.echoValues.size(); ++i) {
        const uint64_t packed = impl.echoValues.at(i).exchange(0, std::memory_order_relaxed);
        if (packed == 0) continue;
        const auto value = static_cast<double>(std::bit_cast<float>(static_cast<uint32_t>(packed & 0xFFFFFFFFU)));
        impl.controller->setParamNormalized(impl.echoIds.at(i), value); // what the knob shows; the sound already changed
    }
    if (const uint64_t missed = impl.echoValues.empty() ? 0 : impl.droppedEchoes.exchange(0); missed > 0) {
        qCInfo(lcEngine).noquote() << impl.name << "moved" << missed << "time(s) a parameter it does not list: its window was not told";
    }
}

void Vst3Node::process(std::span<const MidiEvent> events, AudioBlock io, const TimeInfo& time)
{
    Impl& impl = *m_impl;
    const auto frames = static_cast<std::size_t>(std::max(io.frames, 0));
    if (!impl.active || io.frames <= 0 || io.frames > impl.maxBlock) {
        if (io.frames > impl.maxBlock) impl.oversizedBlocks.fetch_add(1, std::memory_order_relaxed);
        impl.parameterChanges.clearQueue();
        std::fill_n(io.left, frames, 0.0F);
        std::fill_n(io.right, frames, 0.0F);
        return;
    }

    impl.events.clear();
    impl.setTime(time);
    // Knobs turned in the plugin's own window reach its sound engine.
    for (std::size_t slot = 0; slot < ComponentHandler::kEditSlots; ++slot) {
        Vst::ParamID id = Vst::kNoParamId;
        Vst::ParamValue value = 0.0;
        if (impl.componentHandler.takeEditForProcessor(slot, id, value)) impl.setParameter(id, value, 0);
    }
    if (impl.releaseRequested.exchange(false, std::memory_order_acquire)) {
        for (std::size_t i = 0; i < impl.heldNotes.size(); ++i) {
            if (!impl.heldNotes.test(i)) continue;
            Vst::Event off = noteOffEvent(0, static_cast<int>(i / 128), static_cast<int>(i % 128), 0);
            if (impl.events.addEvent(off) != kResultOk) impl.droppedEvents.fetch_add(1, std::memory_order_relaxed);
        }
        impl.heldNotes.reset();
        // The sustain pedal up too, on every channel: the plugin keeps the
        // pedal it last heard, so a pedal down at a panic would hold every note after it.
        for (int channel = 0; channel < 16; ++channel) impl.sendController(channel, Vst::kCtrlSustainOnOff, 0.0, 0);
    }
    for (const MidiEvent& e : events) {
        const int type = e.status & 0xF0;
        const int channel = e.status & 0x0F;
        Vst::Event event{};
        if (type == 0x90 && e.data2 > 0) {
            event = noteOnEvent(e.sampleOffset, channel, e.data1, e.data2);
            const std::size_t held = (static_cast<std::size_t>(channel) * 128) + e.data1;
            // Pressed again while it still holds the note (its key-up lost on the way: a
            // keyboard's firmware, a USB hiccup): the old one ends first. Some instruments
            // keep a voice for each press, and the one key-up to come would end only one (#53).
            if (impl.heldNotes.test(held)) {
                Vst::Event off = noteOffEvent(e.sampleOffset, channel, e.data1, 0);
                if (impl.events.addEvent(off) != kResultOk) impl.droppedEvents.fetch_add(1, std::memory_order_relaxed);
            }
            impl.heldNotes.set(held);
        } else if (type == 0x80 || type == 0x90) {
            impl.heldNotes.reset((static_cast<std::size_t>(channel) * 128) + e.data1);
            event = noteOffEvent(e.sampleOffset, channel, e.data1, e.data2);
        } else if (type == 0xA0) {
            event = polyPressureEvent(e.sampleOffset, channel, e.data1, e.data2);
        } else if (type == 0xB0) { // controller: sustain pedal (64), mod wheel (1), ...
            impl.sendController(channel, e.data1, static_cast<double>(e.data2) / 127.0, e.sampleOffset);
            continue;
        } else if (type == 0xD0) { // channel pressure
            impl.sendController(channel, Vst::kAfterTouch, static_cast<double>(e.data1) / 127.0, e.sampleOffset);
            continue;
        } else if (type == 0xE0) { // pitch bend: 14 bits, centre 8192
            const int bend = (e.data2 << 7) | e.data1;
            impl.sendController(channel, Vst::kPitchBend, static_cast<double>(bend) / 16383.0, e.sampleOffset);
            continue;
        } else {
            continue; // program change: not a note or controller
        }
        if (impl.events.addEvent(event) != kResultOk) impl.droppedEvents.fetch_add(1, std::memory_order_relaxed);
    }

    // Effects read their input from the main input bus.
    const std::span<Vst::AudioBusBuffers> inputs(impl.data.inputs, static_cast<std::size_t>(std::max(impl.data.numInputs, 0)));
    if (!inputs.empty() && !channels32(inputs.front()).empty()) {
        Vst::AudioBusBuffers& bus = inputs.front();
        const auto in = channels32(bus);
        std::copy_n(io.left, frames, in.front());
        if (in.size() > 1) std::copy_n(io.right, frames, in.subspan(1).front());
        bus.silenceFlags = 0;
    }

    impl.data.numSamples = static_cast<int32>(io.frames);
    impl.outputEvents.clear(); // what it sends this block (takeMidiOut)
    if (impl.processor->process(impl.data) != kResultOk) {
        impl.processFailures.fetch_add(1, std::memory_order_relaxed);
    }
    // Taken by the plugin; the next block's changes start from empty.
    impl.parameterChanges.clearQueue();
    // What it moved itself: its window follows (each parameter's last value this block).
    for (int32 i = 0; i < impl.outputChanges.getParameterCount(); ++i) {
        Vst::IParamValueQueue* queue = impl.outputChanges.getParameterData(i);
        if (queue == nullptr || queue->getPointCount() <= 0) continue;
        int32 offset = 0;
        Vst::ParamValue value = 0.0;
        if (queue->getPoint(queue->getPointCount() - 1, offset, value) == kResultOk) impl.echo(queue->getParameterId(), value);
    }
    impl.outputChanges.clearQueue();

    const std::span<const Vst::AudioBusBuffers> outputs(impl.data.outputs,
                                                        static_cast<std::size_t>(std::max(impl.data.numOutputs, 0)));
    if (!outputs.empty() && !channels32(outputs.front()).empty()) {
        const auto out = channels32(outputs.front());
        std::copy_n(out.front(), frames, io.left);
        std::copy_n(out.size() > 1 ? out.subspan(1).front() : out.front(), frames, io.right);
    } else {
        std::fill_n(io.left, frames, 0.0F);
        std::fill_n(io.right, frames, 0.0F);
    }
}

bool Vst3Node::sendsMidi() const noexcept
{
    return m_impl->midiOut;
}

MidiOutTaken Vst3Node::takeMidiOut(std::span<MidiEvent> into) noexcept
{
    Impl& impl = *m_impl;
    MidiOutTaken taken;
    const int32 count = impl.midiOut ? impl.outputEvents.getEventCount() : 0;
    if (impl.midiOut) taken.dropped = static_cast<std::size_t>(impl.outputEvents.refused()); // (sent past the list's room)
    for (int32 i = 0; i < count; ++i) {
        Vst::Event event{};
        if (impl.outputEvents.getEvent(i, event) != kResultOk) continue;
        const std::optional<MidiEvent> midi = midiFromVst3(event);
        if (!midi) continue; // not a MIDI message (note expression, a chord's name)
        if (taken.count == into.size()) {
            ++taken.dropped;
            continue;
        }
        into.subspan(taken.count++).front() = *midi; // (room checked above)
    }
    impl.outputEvents.clear(); // taken once
    return taken;
}

std::vector<Vst3Node::Parameter> Vst3Node::parameters() const
{
    GC_ONLY_MAIN_THREAD();
    std::vector<Parameter> list;
    const Impl& impl = *m_impl;
    if (!impl.controller) return list;
    const int32 count = impl.controller->getParameterCount();
    list.reserve(static_cast<std::size_t>(std::max(count, 0)));
    for (int32 i = 0; i < count; ++i) {
        Vst::ParameterInfo info{};
        if (impl.controller->getParameterInfo(i, info) != kResultOk) continue;
        if ((info.flags & Vst::ParameterInfo::kCanAutomate) == 0 || (info.flags & Vst::ParameterInfo::kIsReadOnly) != 0) {
            continue;
        }
        list.push_back(Parameter{.id = info.id,
                                 .name = QString::fromUtf16(reinterpret_cast<const char16_t*>(info.title))}); // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast): VST3 String128 is UTF-16
    }
    return list;
}

std::optional<uint32_t> Vst3Node::controllerParameter(int midiChannel, int controller) const
{
    GC_ONLY_MAIN_THREAD();
    if (midiChannel < 0 || midiChannel >= 16 || controller < 0 || controller >= Vst::kCountCtrlNumber) return std::nullopt;
    const Vst::ParamID id = m_impl->midiMapping.at(static_cast<std::size_t>(midiChannel)).at(static_cast<std::size_t>(controller));
    if (id == Vst::kNoParamId) return std::nullopt;
    return id;
}

std::optional<uint32_t> Vst3Node::takeTouchedParameter()
{
    GC_ONLY_MAIN_THREAD();
    const Vst::ParamID id = m_impl->componentHandler.takeTouched();
    if (id == Vst::kNoParamId) return std::nullopt;
    return id;
}

void Vst3Node::releaseAllNotes()
{
    m_impl->releaseRequested.store(true, std::memory_order_release);
}

Vst3Node::Problems Vst3Node::takeProblems()
{
    return Problems{.processFailures = m_impl->processFailures.exchange(0),
                    .droppedEvents = m_impl->droppedEvents.exchange(0),
                    .oversizedBlocks = m_impl->oversizedBlocks.exchange(0)};
}

namespace {

QByteArray streamBytes(MemoryStream& stream)
{
    return {stream.getData(), static_cast<qsizetype>(stream.getSize())};
}

} // namespace

namespace {

constexpr QByteArrayView kStateMagic = "GCS1";
// A plugin's settings, uncompressed, larger than this are not believed (the
// largest measured: Synclavier V, 628 KB).
constexpr quint32 kMaxRawStateBytes = 256U * 1024 * 1024;

} // namespace

QByteArray Vst3Node::State::encode() const
{
    // Arturia gives two identical copies (component and controller): kept once.
    const bool controllerIsComponent = controller == component;
    QByteArray raw;
    QDataStream out(&raw, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_0);
    out << controllerIsComponent << component;
    if (!controllerIsComponent) out << controller;
    return kStateMagic.toByteArray() + qCompress(raw, 9);
}

core::Result<Vst3Node::State> Vst3Node::State::decode(const QByteArray& bytes)
{
    const auto damaged = [](const QString& why) {
        return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "The saved plugin settings are damaged (%1)").arg(why));
    };
    if (!bytes.startsWith(kStateMagic)) return damaged(u"not in the expected format"_s);
    const QByteArray packed = bytes.mid(kStateMagic.size());
    // qCompress puts the uncompressed size first; check it before inflating.
    if (packed.size() < 5) return damaged(u"too short"_s);
    const auto rawSize = qFromBigEndian<quint32>(packed.constData());
    if (rawSize == 0 || rawSize > kMaxRawStateBytes) return damaged(u"impossible size"_s);
    const QByteArray raw = qUncompress(packed);
    if (raw.size() != static_cast<qsizetype>(rawSize)) return damaged(u"could not be unpacked"_s);

    State state;
    bool controllerIsComponent = false;
    QDataStream in(raw);
    in.setVersion(QDataStream::Qt_6_0);
    in >> controllerIsComponent >> state.component;
    if (controllerIsComponent) state.controller = state.component;
    else in >> state.controller;
    if (in.status() != QDataStream::Ok || !in.atEnd()) return damaged(u"unreadable contents"_s);
    return state;
}

bool Vst3Node::takeEdited()
{
    GC_ONLY_MAIN_THREAD();
    return m_impl->componentHandler.takeEdited();
}

bool Vst3Node::takeSoundChanged()
{
    GC_ONLY_MAIN_THREAD();
    return m_impl->componentHandler.takeSoundChanged(kPresetBurst);
}

core::Result<Vst3Node::State> Vst3Node::saveState() const
{
    GC_ONLY_MAIN_THREAD();
    // A plugin's code may throw; that must not end the app (as Audacity 4
    // guards its state calls).
    try {
        return saveStateUnguarded();
    } catch (const std::exception& e) {
        return core::fail(core::ErrorCode::InvalidData,
                          QCoreApplication::translate("Engine", "%1 failed giving its state: %2").arg(m_impl->name, QString::fromUtf8(e.what())));
    } catch (...) {
        return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 failed giving its state").arg(m_impl->name));
    }
}

core::Result<Vst3Node::State> Vst3Node::saveStateUnguarded() const
{
    State state;
    MemoryStream component;
    if (m_impl->component->getState(&component) != kResultOk) {
        return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 did not give its state").arg(m_impl->name));
    }
    state.component = streamBytes(component);
    if (m_impl->controller) {
        MemoryStream controller;
        // Controllers without their own state say so; that is not a failure.
        if (m_impl->controller->getState(&controller) == kResultOk) state.controller = streamBytes(controller);
    }
    return state;
}

core::Result<void> Vst3Node::restoreState(const State& state)
{
    GC_ONLY_MAIN_THREAD();
    try {
        return restoreStateUnguarded(state);
    } catch (const std::exception& e) {
        return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 failed taking its saved state: %2")
                                                            .arg(m_impl->name, QString::fromUtf8(e.what())));
    } catch (...) {
        return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 failed taking its saved state").arg(m_impl->name));
    }
}

core::Result<void> Vst3Node::restoreStateUnguarded(const State& state)
{
    if (state.component.isEmpty()) return {};
    // The plugin gets its own copies: a stream is writable, and a plugin that
    // wrote to one would otherwise change the saved state it was given.
    QByteArray componentBytes(state.component.constData(), state.component.size());
    MemoryStream component(componentBytes.data(), componentBytes.size());
    if (m_impl->component->setState(&component) != kResultOk) {
        return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1 rejected its saved state").arg(m_impl->name));
    }
    if (m_impl->controller) {
        component.seek(0, IBStream::kIBSeekSet, nullptr);
        if (!succeeded(m_impl->controller->setComponentState(&component))) {
            return core::fail(core::ErrorCode::InvalidData,
                              QCoreApplication::translate("Engine", "%1's editor rejected its saved state").arg(m_impl->name));
        }
        if (!state.controller.isEmpty()) {
            QByteArray controllerBytes(state.controller.constData(), state.controller.size());
            MemoryStream controller(controllerBytes.data(), controllerBytes.size());
            if (!succeeded(m_impl->controller->setState(&controller))) {
                return core::fail(core::ErrorCode::InvalidData,
                                  QCoreApplication::translate("Engine", "%1's editor rejected its saved settings").arg(m_impl->name));
            }
        }
    }
    return {};
}

core::Result<QByteArray> Vst3Node::saveEncodedState() const
{
    auto state = saveState();
    if (!state) return tl::unexpected(state.error());
    return state->encode();
}

core::Result<void> Vst3Node::restoreEncodedState(const QByteArray& bytes)
{
    auto state = State::decode(bytes);
    if (!state) return tl::unexpected(state.error());
    return restoreState(*state);
}

QString Vst3Node::bundlePath() const
{
    return m_impl->bundlePath;
}

QString Vst3Node::name() const
{
    return m_impl->name;
}

bool Vst3Node::isInstrument() const
{
    return m_impl->instrument;
}

// ---------------------------------------------------------------- editor

namespace {

// The SDK has no ViewRect comparison (editorhost defines its own).
bool sameRect(const ViewRect& a, const ViewRect& b)
{
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

// Same width-to-height ratio, within 1% (sizes are whole pixels).
bool sameShape(const ViewRect& a, const ViewRect& b)
{
    const double left = static_cast<double>(a.getWidth()) * b.getHeight();
    const double right = static_cast<double>(b.getWidth()) * a.getHeight();
    return left > 0 && right > 0 && std::abs(left - right) <= 0.01 * std::max(left, right);
}

// Hosts one IPlugView. Implements IPlugFrame so the plugin can ask for a
// resize. Not reference-counted by the plugin: this object is owned by the UI
// (unique_ptr) and clears the frame pointer before it goes away.
class Vst3Editor final : public IPluginEditor, public IPlugFrame
{
public:
    Vst3Editor(std::shared_ptr<Vst3Node> node, IPtr<IPlugView> view, QString title)
        : m_node(std::move(node)), m_view(std::move(view)), m_title(std::move(title))
    {
    }

    ~Vst3Editor() override { detach(); }

    Vst3Editor(const Vst3Editor&) = delete;
    Vst3Editor& operator=(const Vst3Editor&) = delete;
    Vst3Editor(Vst3Editor&&) = delete;
    Vst3Editor& operator=(Vst3Editor&&) = delete;

    [[nodiscard]] QString title() const override { return m_title; }

    [[nodiscard]] QSize preferredSize() const override
    {
        ViewRect rect{};
        if (m_view->getSize(&rect) != kResultOk) return {};
        return {rect.getWidth(), rect.getHeight()};
    }

    [[nodiscard]] bool isAttached() const override { return m_attached; }

    core::Result<void> attach(NativeParent parent) override
    {
        if (m_attached) return {};
        if (parent.handle == 0) {
            return logged(core::fail(core::ErrorCode::InvalidData,
                                     QCoreApplication::translate("Engine", "%1: no window to attach the editor to").arg(m_title)));
        }
        if (parent.kind == platform::NativeWindowKind::None) {
            return logged(core::fail(core::ErrorCode::InvalidData,
                                     QCoreApplication::translate("Engine", "%1's window cannot open here: plugin windows need X11 "
                                                                           "(the app runs without it, on Wayland). Start the app "
                                                                           "with QT_QPA_PLATFORM=xcb")
                                         .arg(m_title)));
        }
        // VST3's name for the kind of window, and ours for a message.
        const auto [type, kindName] = [&parent]() -> std::pair<FIDString, QString> {
            switch (parent.kind) {
            case platform::NativeWindowKind::Win32: return {kPlatformTypeHWND, u"Windows"_s};
            case platform::NativeWindowKind::X11: return {kPlatformTypeX11EmbedWindowID, u"X11"_s};
            case platform::NativeWindowKind::Cocoa: return {kPlatformTypeNSView, u"macOS"_s};
            case platform::NativeWindowKind::None: break; // refused above
            }
            return {kPlatformTypeHWND, u"Windows"_s};
        }();
        if (m_view->isPlatformTypeSupported(type) != kResultTrue) {
            return logged(core::fail(core::ErrorCode::InvalidData,
                                     QCoreApplication::translate("Engine", "%1's editor does not support %2 windows").arg(m_title, kindName)));
        }
        m_view->setFrame(this);
        // VST3 takes every kind of window as a void*: a Windows handle, an X11
        // window id, an NSView pointer.
        if (m_view->attached(reinterpret_cast<void*>(parent.handle), type) != kResultOk) { // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr): VST3 takes the window as a void*
            m_view->setFrame(nullptr);
            return logged(core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "%1's editor failed to open").arg(m_title)));
        }
        m_attached = true;
        // The plugin's own size: what it is fitted from, every time.
        if (m_view->getSize(&m_natural) != kResultOk) {
            qCWarning(lcEngine).noquote() << m_title << "did not give its size";
        }
        qCInfo(lcEngine).noquote() << "Editor opened:" << m_title << m_natural.getWidth() << "x" << m_natural.getHeight();
        return {};
    }

    void detach() override
    {
        if (m_attached) {
            if (m_view->removed() != kResultOk) {
                qCWarning(lcEngine).noquote() << m_title << "reported an error when closing its editor";
            }
            m_attached = false;
        }
        m_view->setFrame(nullptr);
        // Whatever timers and handlers it left: nothing calls into a closed editor.
        if (m_runLoop) m_runLoop->clear();
    }

    void setFitter(Fitter fitter) override { m_fitter = std::move(fitter); }

    void setContentScale(double scale) override
    {
        FUnknownPtr<IPlugViewContentScaleSupport> scaling(m_view);
        if (!scaling || scaling->setContentScaleFactor(static_cast<float>(scale)) != kResultOk) return;
        // A plugin that follows the screen's scaling grows or shrinks with it.
        if (m_attached && m_scale > 0) {
            const double change = scale / m_scale;
            m_natural = ViewRect(0, 0, static_cast<int32>(std::lround(m_natural.getWidth() * change)),
                                 static_cast<int32>(std::lround(m_natural.getHeight() * change)));
        }
        m_scale = scale;
    }

    // Fits the plugin to its room again: after attach, when the room changes,
    // on another screen.
    void updateGeometry() override { fit(); }

    // IPlugFrame: the plugin asks for a new size (its resize handle, its size
    // menu). That becomes its own size; it is shown as big as the room allows.
    // Without a fitter (a window of its own), the sequence of Steinberg's
    // reference host (editorhost, WindowController::resizeView): onSize only
    // if the plugin has not applied the size already.
    tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* newSize) override
    {
        if (view == nullptr || newSize == nullptr || view != m_view.get()) return kInvalidArgument;
        if (m_inResize) {
            qCInfo(lcEngine).noquote() << m_title << "asked for" << newSize->getWidth() << "x" << newSize->getHeight()
                                       << "while being sized: refused";
            return kResultFalse; // re-entered while resizing (editorhost's guard)
        }
        qCInfo(lcEngine).noquote() << m_title << "asks for" << newSize->getWidth() << "x" << newSize->getHeight();
        if (m_fitter) {
            // A plugin that cannot be resized freely (canResize false) keeps
            // its shape: a request of another shape is its reaction to our
            // sizing (measured: Analog Lab V answers a new size with our width
            // and its own height), not a size of its own. Fitted again.
            if (m_view->canResize() == kResultTrue || sameShape(*newSize, m_natural)) {
                m_natural = *newSize;
            } else {
                qCInfo(lcEngine).noquote() << m_title << "keeps its own size" << m_natural.getWidth() << "x"
                                           << m_natural.getHeight() << "(it cannot be resized freely)";
            }
            fit();
            return kResultTrue;
        }
        m_natural = *newSize;
        ViewRect current{};
        if (m_view->getSize(&current) != kResultOk) return kInternalError;
        if (!sameRect(current, *newSize)) {
            m_inResize = true;
            m_view->onSize(newSize);
            m_inResize = false;
        }
        return kResultTrue;
    }

    tresult PLUGIN_API queryInterface(const TUID requested, void** object) override
    {
        // The SDK's macro compares interface ids, which are char arrays.
        QUERY_INTERFACE(requested, object, FUnknown::iid, IPlugFrame) // NOLINT(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
        QUERY_INTERFACE(requested, object, IPlugFrame::iid, IPlugFrame) // NOLINT(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
        // Linux plugins run their timers and events through the host's loop.
        if (m_runLoop && m_runLoop->answers(requested, object)) return kResultOk;
        *object = nullptr;
        return kNoInterface;
    }
    // Lifetime is managed by the owner, not by reference counting.
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }

private:
    static core::Result<void> logged(core::Result<void> result)
    {
        if (!result) qCWarning(lcEngine).noquote() << result.error().message;
        return result;
    }

    // The plugin, whole, as big as its room allows (the fitter decides the
    // size, from the plugin's own size). A plugin that will not take the size
    // is shown at the size it keeps, and said so.
    void fit()
    {
        if (!m_fitter || !m_attached) return;
        // The plugin's size requests while we size it (Arturia's follow its
        // window being resized: our width with its own height) are reactions,
        // not a new size of its own: refused, as editorhost does.
        const QScopedValueRollback<bool> sizing(m_inResize, true);
        const QSize shown = m_fitter(QSize(m_natural.getWidth(), m_natural.getHeight()));
        if (shown.isEmpty()) return; // no room yet: fitted when it gets one
        ViewRect wanted(0, 0, shown.width(), shown.height());
        if (m_view->canResize() == kResultTrue) m_view->checkSizeConstraint(&wanted);
        ViewRect current{};
        if (m_view->getSize(&current) != kResultOk) {
            qCWarning(lcEngine).noquote() << m_title << "did not give its size";
            return;
        }
        if (!sameRect(current, wanted)) {
            if (m_view->onSize(&wanted) != kResultOk) {
                qCWarning(lcEngine).noquote() << m_title << "refused the size" << wanted.getWidth() << "x"
                                              << wanted.getHeight();
            }
            if (m_view->getSize(&current) != kResultOk) return;
        }
        const QSize kept(current.getWidth(), current.getHeight());
        if (kept != shown) {
            // Its rounding is left alone; a size of its own becomes its size, and the
            // window follows it once: never the endless resizing of #59.
            const KeptSize after = afterAskingSize(QSize(m_natural.getWidth(), m_natural.getHeight()), shown, kept);
            m_natural = ViewRect(0, 0, after.natural.width(), after.natural.height());
            if (after.follow) {
                qCInfo(lcEngine).noquote() << m_title << "keeps" << kept.width() << "x" << kept.height() << "for"
                                           << shown.width() << "x" << shown.height() << ": shown at the size it keeps";
                m_fitter(kept);
            }
        }
    }

    std::shared_ptr<Vst3Node> m_node; // keeps the plugin alive while its editor exists
    // Before m_view: outlives it (a view going away may still unregister its timers).
    std::unique_ptr<Vst3RunLoop> m_runLoop = makeVst3RunLoop();
    IPtr<IPlugView> m_view;
    QString m_title;
    Fitter m_fitter;
    ViewRect m_natural;  // the plugin's own size (at open, or as it last asked)
    double m_scale = 0;  // the content scale it was last given (0: none)
    bool m_attached = false;
    bool m_inResize = false;
};

} // namespace

core::Result<std::unique_ptr<IPluginEditor>> Vst3Node::createEditor(const std::shared_ptr<Vst3Node>& node)
{
    GC_ONLY_MAIN_THREAD();
    if (!node) return core::fail(core::ErrorCode::InvalidData, QCoreApplication::translate("Engine", "No plugin to open an editor for"));
    Impl& impl = *node->m_impl;
    if (!impl.controller) {
        qCInfo(lcEngine).noquote() << impl.name << "has no editor";
        return std::unique_ptr<IPluginEditor>();
    }
    IPtr<IPlugView> view = owned(impl.controller->createView(Vst::ViewType::kEditor));
    if (!view) {
        qCInfo(lcEngine).noquote() << impl.name << "has no editor";
        return std::unique_ptr<IPluginEditor>();
    }
    return std::unique_ptr<IPluginEditor>(std::make_unique<Vst3Editor>(node, std::move(view), impl.name));
}

core::Result<std::unique_ptr<IPluginEditor>> Vst3Node::makeEditor(const std::shared_ptr<PluginNode>& self)
{
    return createEditor(std::static_pointer_cast<Vst3Node>(self));
}

} // namespace gigchain::engine
