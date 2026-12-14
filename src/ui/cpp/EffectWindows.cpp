#include "EffectWindows.h"

#include "DocumentController.h"
#include "FreezeWatchdog.h"

#include "gigchain/engine/IEngine.h"
#include "gigchain/engine/SidechainCurves.h"
#include "gigchain/core/Checks.h"
#include "gigchain/platform/Windows.h"

#include <QElapsedTimer>
#include <QEvent>
#include <QLoggingCategory>

#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

Q_DECLARE_LOGGING_CATEGORY(lcUi)

using namespace Qt::StringLiterals;

namespace gigchain::ui {
namespace {

// A top-level window that says when the user closes it.
class FloatingWindow final : public QWindow
{
public:
    std::function<void()> onClose;

protected:
    bool event(QEvent* e) override
    {
        if (e->type() == QEvent::Close && onClose) onClose();
        return QWindow::event(e);
    }
};

QSize toLogical(QSize physical, double ratio)
{
    return {static_cast<int>(std::ceil(physical.width() / ratio)), static_cast<int>(std::ceil(physical.height() / ratio))};
}

} // namespace

struct EffectWindows::Entry
{
    core::ChannelId channel;
    int effect = -1;
    QString pluginId;
    std::unique_ptr<engine::IPluginEditor> editor;
    QPointer<QWindow> window;
    double ratio = 1.0;
    int bus = -1;          // a bus's effect (EffectWindows::Bus; channel unused), -1 = a channel's
    bool midi = false;     // a channel's MIDI FX (#132; `effect`: its place among them)
};

namespace {

// The slots an entry's place is among on its channel: its effects, or its MIDI FX.
const std::vector<core::PluginSlot>& slotsOf(const core::Channel& channel, bool midi)
{
    return midi ? channel.midiPlugins : channel.effects;
}

} // namespace

EffectWindows::EffectWindows(engine::IEngine& engine, DocumentController& document, QObject* parent)
    : QObject(parent), m_engine(engine), m_document(document)
{
    connect(&m_document, &DocumentController::currentChanged, this, &EffectWindows::sweep);
    connect(&m_document, &DocumentController::channelsChanged, this, &EffectWindows::sweep);
    connect(&m_document, &DocumentController::channelUpdated, this, &EffectWindows::sweep);
    connect(&m_document, &DocumentController::currentChanged, this, &EffectWindows::channelsMoved);
    connect(&m_document, &DocumentController::channelsChanged, this, &EffectWindows::channelsMoved);
}

EffectWindows::~EffectWindows()
{
    for (const auto& entry : m_open) {
        entry->editor->detach(); // before its window goes
        delete entry->window.data();
    }
}

bool EffectWindows::open(int channel, int effect, QWindow* owner)
{
    GC_ONLY_MAIN_THREAD();
    const core::Patch* patch = m_document.currentPatch();
    if (patch == nullptr || channel < 0 || static_cast<std::size_t>(channel) >= patch->channels.size()) {
        // A click that arrived after the patch changed: nothing to open.
        qCWarning(lcUi) << "No effect window: channel" << channel << "is not in the current patch";
        return false;
    }
    const core::Channel& strip = patch->channels.at(static_cast<std::size_t>(channel));
    if (effect < 0 || static_cast<std::size_t>(effect) >= strip.effects.size()) {
        qCWarning(lcUi).noquote() << "No effect window: effect" << effect << "is not on" << strip.name << "("
                                  << strip.effects.size() << "effects)";
        return false;
    }
    const core::PluginSlot& slot = strip.effects.at(static_cast<std::size_t>(effect));

    // One of the app's own effects: its window is drawn by the app.
    if (slot.pluginId.startsWith(u"builtin:"_s)) {
        emit builtinEffectRequested(channel, effect, slot.pluginId, u"%1 — %2"_s.arg(slot.displayName, strip.name), owner);
        return true;
    }

    for (const auto& entry : m_open) {
        if (!entry->midi && entry->bus < 0 && entry->channel == strip.id && entry->effect == effect && entry->pluginId == slot.pluginId) {
            GC_IF_FAILED(entry->window) { break; } // an open entry always has its window
            entry->window->raise();
            entry->window->requestActivate();
            return true;
        }
    }

    QElapsedTimer timer;
    timer.start();
    FreezeWatchdog::mark(u"opening the window of %1"_s.arg(slot.displayName));
    auto created = m_engine.createEffectEditor(strip.id, effect);
    if (!created) {
        m_document.reportMessage(created.error().message); // logged where it failed, or a user matter
        qCInfo(lcUi).noquote() << "No window for" << slot.displayName << ":" << created.error().message;
        return false;
    }
    if (!*created) {
        m_document.reportMessage(tr("%1 has no window of its own").arg(slot.displayName), Notifications::Info);
        return false;
    }

    auto entry = std::make_unique<Entry>();
    entry->channel = strip.id;
    entry->effect = effect;
    entry->pluginId = slot.pluginId;
    entry->editor = std::move(*created);
    if (!show(std::move(entry), u"%1 — %2"_s.arg(slot.displayName, strip.name), owner)) return false;
    qCInfo(lcUi).noquote() << "Effect window" << slot.displayName << "on" << strip.name << "opened in" << timer.elapsed()
                           << "ms";
    return true;
}

bool EffectWindows::openMidi(int channel, int index, QWindow* owner)
{
    GC_ONLY_MAIN_THREAD();
    const core::Channel* strip = channelAt(channel);
    if (strip == nullptr || index < 0 || std::cmp_greater_equal(index, strip->midiPlugins.size())) {
        // A click that arrived after the patch changed: nothing to open.
        qCWarning(lcUi) << "No MIDI FX window: channel" << channel << "has no MIDI FX" << index;
        return false;
    }
    const core::PluginSlot& slot = strip->midiPlugins.at(static_cast<std::size_t>(index));
    for (const auto& entry : m_open) {
        if (entry->midi && entry->channel == strip->id && entry->effect == index && entry->pluginId == slot.pluginId) {
            GC_IF_FAILED(entry->window) { break; } // an open entry always has its window
            entry->window->raise();
            entry->window->requestActivate();
            return true;
        }
    }
    FreezeWatchdog::mark(u"opening the window of %1"_s.arg(slot.displayName));
    auto created = m_engine.createMidiPluginEditor(strip->id, index);
    if (!created) {
        m_document.reportMessage(created.error().message); // logged where it failed, or a user matter
        qCInfo(lcUi).noquote() << "No window for" << slot.displayName << ":" << created.error().message;
        return false;
    }
    if (!*created) {
        m_document.reportMessage(tr("%1 has no window of its own").arg(slot.displayName), Notifications::Info);
        return false;
    }
    auto entry = std::make_unique<Entry>();
    entry->channel = strip->id;
    entry->effect = index;
    entry->midi = true;
    entry->pluginId = slot.pluginId;
    entry->editor = std::move(*created);
    return show(std::move(entry), u"%1 — %2"_s.arg(slot.displayName, strip->name), owner);
}

bool EffectWindows::openBus(Bus bus, int effect, const std::vector<core::PluginSlot>& busSlots, QWindow* owner)
{
    GC_ONLY_MAIN_THREAD();
    const QString busName = bus == Bus::Master ? tr("Master") : bus == Bus::SustainPadsFx ? tr("Sustain Pads") : tr("Aux");
    if (effect < 0 || static_cast<std::size_t>(effect) >= busSlots.size()) {
        qCWarning(lcUi).noquote() << "No effect window:" << busName << "effect" << effect << "does not exist (" << busSlots.size() << "effects)";
        return false;
    }
    const core::PluginSlot& slot = busSlots.at(static_cast<std::size_t>(effect));
    for (const auto& entry : m_open) {
        if (entry->bus == static_cast<int>(bus) && entry->effect == effect && entry->pluginId == slot.pluginId) {
            GC_IF_FAILED(entry->window) { break; } // an open entry always has its window
            entry->window->raise();
            entry->window->requestActivate();
            return true;
        }
    }
    FreezeWatchdog::mark(u"opening the window of %1 (%2)"_s.arg(slot.displayName, busName));
    auto created = bus == Bus::Master          ? m_engine.createMasterEffectEditor(effect)
                   : bus == Bus::SustainPadsFx ? m_engine.createSustainPadsEffectEditor(effect)
                                               : m_engine.createAuxEffectEditor(effect);
    if (!created) {
        m_document.reportMessage(created.error().message);
        return false;
    }
    if (!*created) {
        m_document.reportMessage(tr("%1 has no window of its own").arg(slot.displayName), Notifications::Info);
        return false;
    }
    auto entry = std::make_unique<Entry>();
    entry->bus = static_cast<int>(bus);
    entry->effect = effect;
    entry->pluginId = slot.pluginId;
    entry->editor = std::move(*created);
    return show(std::move(entry), tr("%1 — %2").arg(slot.displayName, busName), owner);
}

bool EffectWindows::openSustainPads(const QString& pluginId, const QString& name, QWindow* owner)
{
    GC_ONLY_MAIN_THREAD();
    constexpr int kSustainPads = static_cast<int>(Bus::SustainPads);
    for (const auto& entry : m_open) {
        if (entry->bus == kSustainPads && entry->pluginId == pluginId) {
            GC_IF_FAILED(entry->window) { break; } // an open entry always has its window
            entry->window->raise();
            entry->window->requestActivate();
            return true;
        }
    }
    closeSustainPads(); // (another instrument's, still open)
    FreezeWatchdog::mark(u"opening the window of %1 (Sustain Pads)"_s.arg(name));
    auto created = m_engine.createSustainPadsEditor();
    if (!created) {
        m_document.reportMessage(created.error().message);
        return false;
    }
    if (!*created) {
        m_document.reportMessage(tr("%1 has no window of its own").arg(name), Notifications::Info);
        return false;
    }
    auto entry = std::make_unique<Entry>();
    entry->bus = kSustainPads;
    entry->pluginId = pluginId;
    entry->editor = std::move(*created);
    return show(std::move(entry), tr("%1 — Sustain Pads").arg(name), owner);
}

void EffectWindows::closeSustainPads()
{
    const auto it = std::ranges::find_if(m_open, [](const auto& e) { return e->bus == static_cast<int>(Bus::SustainPads); });
    if (it != m_open.end()) close(**it);
}

bool EffectWindows::show(std::unique_ptr<Entry> entry, const QString& title, QWindow* owner)
{
    GC_ONLY_MAIN_THREAD();
    GC_IF_FAILED(entry && entry->editor) { return false; }
    auto* window = new FloatingWindow;
    window->setFlags(Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint | Qt::WindowCloseButtonHint);
    if (owner != nullptr) window->setTransientParent(owner); // stays above the main window
    window->setTitle(title);
    window->create();
    entry->ratio = platform::pluginPixelRatio(*window); // (points on the Mac: 1.0)
    if (auto attached = entry->editor->attach({.handle = static_cast<quintptr>(window->winId()), .kind = platform::nativeWindowKind()});
        !attached) {
        delete window;
        m_document.reportMessage(attached.error().message); // logged by the editor
        return false;
    }
    entry->window = window;

    Entry* raw = entry.get();
    // The window is the size the plugin opened with; nothing resizes it.
    const QSize logical = toLogical(entry->editor->preferredSize(), raw->ratio);
    window->setMinimumSize(logical);
    window->setMaximumSize(logical);
    window->resize(logical);
    window->onClose = [this, raw] {
        const auto it = std::ranges::find_if(m_open, [raw](const auto& e) { return e.get() == raw; });
        if (it != m_open.end()) close(**it);
    };

    // Cascade from the middle of the main window.
    if (owner != nullptr) {
        const QPoint offset(28 * static_cast<int>(m_open.size() % 8), 28 * static_cast<int>(m_open.size() % 8));
        window->setPosition(owner->geometry().center() - QPoint(window->width() / 2, window->height() / 2) + offset);
    }
    window->show();
    window->requestActivate();
    m_open.push_back(std::move(entry));
    emit openCountChanged();
    return true;
}

void EffectWindows::closeAll()
{
    while (!m_open.empty()) close(*m_open.back());
}

void EffectWindows::close(Entry& entry)
{
    GC_ONLY_MAIN_THREAD();
    const int bus = entry.bus;
    entry.editor->detach(); // before its window goes
    entry.editor.reset();
    if (entry.window) {
        entry.window->hide();
        entry.window->deleteLater();
    }
    std::erase_if(m_open, [&entry](const auto& e) { return e.get() == &entry; });
    emit openCountChanged();
    if (bus >= 0) emit busWindowClosed(bus);
}

void EffectWindows::sweepBus(Bus bus, const std::vector<core::PluginSlot>& busSlots)
{
    GC_ONLY_MAIN_THREAD();
    std::vector<Entry*> gone;
    for (auto& entry : m_open) {
        if (entry->bus != static_cast<int>(bus)) continue;
        const bool stillThere = std::cmp_less(entry->effect, busSlots.size())
                                && busSlots.at(static_cast<std::size_t>(entry->effect)).pluginId == entry->pluginId
                                && !busSlots.at(static_cast<std::size_t>(entry->effect)).bypass;
        if (!stillThere) gone.push_back(entry.get());
    }
    for (Entry* entry : gone) close(*entry);
}

void EffectWindows::sweep()
{
    GC_ONLY_MAIN_THREAD();
    const core::Patch* patch = m_document.currentPatch();
    std::vector<Entry*> gone;
    for (auto& entry : m_open) {
        if (entry->bus >= 0) continue; // the buses are not in the setlist
        const core::Channel* channel = nullptr;
        if (patch != nullptr) {
            for (const core::Channel& c : patch->channels) {
                if (c.id == entry->channel) channel = &c;
            }
        }
        const std::vector<core::PluginSlot>* places = channel != nullptr ? &slotsOf(*channel, entry->midi) : nullptr;
        const bool stillThere = places != nullptr && std::cmp_less(entry->effect, places->size())
                                && places->at(static_cast<std::size_t>(entry->effect)).pluginId == entry->pluginId
                                && !places->at(static_cast<std::size_t>(entry->effect)).bypass;
        if (!stillThere) gone.push_back(entry.get());
    }
    for (Entry* entry : gone) close(*entry);
}

const core::Channel* EffectWindows::channelAt(int channel) const
{
    const core::Patch* patch = m_document.currentPatch();
    if (patch == nullptr || channel < 0 || std::cmp_greater_equal(channel, patch->channels.size())) return nullptr;
    return &patch->channels.at(static_cast<std::size_t>(channel));
}

QString EffectWindows::channelIdAt(int channel) const
{
    const core::Channel* strip = channelAt(channel);
    return strip != nullptr ? strip->id.value() : QString();
}

int EffectWindows::channelIndexOf(const QString& id) const
{
    const core::Patch* patch = m_document.currentPatch();
    if (patch == nullptr || id.isEmpty()) return -1;
    const auto found = std::ranges::find_if(patch->channels, [&id](const core::Channel& c) { return c.id.value() == id; });
    return found != patch->channels.end() ? static_cast<int>(found - patch->channels.begin()) : -1;
}

QString EffectWindows::effectPluginId(int channel, int effect) const
{
    const core::Channel* strip = channelAt(channel);
    if (strip == nullptr || effect < 0 || std::cmp_greater_equal(effect, strip->effects.size())) return {};
    return strip->effects.at(static_cast<std::size_t>(effect)).pluginId;
}

QVariantList EffectWindows::builtinEffectParameters(int channel, int effect) const
{
    QVariantList list;
    const core::Channel* strip = channelAt(channel);
    if (strip == nullptr || effect < 0) return list;
    for (const engine::PluginParameter& p : m_engine.pluginParameters(strip->id, effect)) {
        list.append(QVariantMap{{u"id"_s, static_cast<int>(p.id)}, {u"name"_s, p.name}, {u"choices"_s, p.choices}});
    }
    return list;
}

double EffectWindows::builtinEffectValue(int channel, int effect, int parameter) const
{
    const core::Channel* strip = channelAt(channel);
    if (strip == nullptr || effect < 0 || parameter < 0) return -1.0;
    return m_engine.pluginParameterValue(strip->id, effect, static_cast<uint32_t>(parameter));
}

void EffectWindows::setBuiltinEffectValue(int channel, int effect, int parameter, double value)
{
    const core::Channel* strip = channelAt(channel);
    if (strip == nullptr || effect < 0 || parameter < 0) return;
    // (The engine logs the cause.)
    if (auto set = m_engine.setPluginParameter(strip->id, effect, static_cast<uint32_t>(parameter), value); !set) {
        m_document.reportMessage(set.error().message);
    }
}

QVariantList EffectWindows::sidechainCurve(int curve, double slope, int points) const
{
    QVariantList levels;
    const int count = std::clamp(points, 2, 1024);
    for (int i = 0; i < count; ++i) levels.append(engine::sidechain::curveGain(curve, i / static_cast<double>(count - 1), slope));
    return levels;
}

} // namespace gigchain::ui
