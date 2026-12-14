#pragma once

#include "gigchain/core/Error.h"
#include "gigchain/core/Model.h"
#include "gigchain/core/Navigation.h"

#include <functional>
#include <map>

// Setlist edits. Each function validates its input and leaves the setlist
// unchanged when it returns an error. Names are trimmed.
namespace gigchain::core {

Result<int> addSong(Setlist& setlist, const QString& name);
Result<int> addPatch(Setlist& setlist, int songIndex, const QString& name);
Result<void> renameSong(Setlist& setlist, int songIndex, const QString& name);
Result<void> renamePatch(Setlist& setlist, Cursor cursor, const QString& name);
// Every channel of the sound plays together, or only the selected one.
Result<void> setPatchPlayMode(Setlist& setlist, Cursor cursor, PlayMode mode);
// The hardware sounds (Program Change, bank) the patch calls up when it comes up.
Result<void> setExternalPrograms(Setlist& setlist, Cursor cursor, const std::vector<ExternalProgram>& programs);
// The song's chart (ChordPro). Refused when longer than limits::kMaxChartLength.
Result<void> setSongChart(Setlist& setlist, int songIndex, const QString& chart);
// The song's key ("" = not set) and tempo in BPM (0 = not set).
Result<void> setSongKeyAndTempo(Setlist& setlist, int songIndex, const QString& key, double tempo);

// The song's time signature (numerator beats of a 1/denominator note).
Result<void> setSongTimeSignature(Setlist& setlist, int songIndex, int numerator, int denominator);
// Sections switch a beat early (true) or just before their first beat.
Result<void> setSongSwitchEarly(Setlist& setlist, int songIndex, bool early);
// The song's chart with a section renamed (renameSection()'s result): its
// flow and its sections' instruments keep to each section, by its place.
Result<void> renameSongSection(Setlist& setlist, int songIndex, const QString& chart);
// The song's chart with the title at `line` taken out (removeSectionTitle():
// its lines join the section above). Each other section keeps its place in
// the flow and its instruments under its new name or number (a second
// chorus is the first now); the parts that played the one taken out leave
// the flow, and its instruments go.
Result<void> removeSongSection(Setlist& setlist, int songIndex, int line);
// The order a song is played in (its sections, by name); empty: the chart's order.
Result<void> setSongFlow(Setlist& setlist, int songIndex, const std::vector<SectionRef>& flow);
// The song's chart with its sections written in the order its flow first
// plays them, each once (those the flow leaves out after them, as written);
// the gaps between sections stay where they are, and the flow and the
// sections' instruments keep to each section. No flow, or already in its
// order: the chart is left as it is.
Result<void> arrangeSongChart(Setlist& setlist, int songIndex);
// A song's section as it is copied into another song (#100): its lines
// (title, words, chords) as ChordPro, its length and what it plays, by the
// instruments' names (another song has other channels).
struct SectionCopy
{
    QString label;    // its title, as written
    QString chordPro; // from its title to its last line (the blank lines after it left out)
    int bars = 0;     // 0: guessed from the chart
    bool assigned = false;
    std::vector<QString> channels; // the names of the channels it plays (assigned)
};
// Section `section` of a song's chart (chartSections()' order) copied.
Result<SectionCopy> copySongSection(const Setlist& setlist, int songIndex, int section);
// A copied section put into a song at place `at` of its flow (0: first; -1
// or past the end: last); with no flow, at that place in the chart's own
// order, and the song still has no flow. Its instruments are the song's
// channels of the same names; none of them there: it plays the default.
// Refused (the song as it was) when the chart would be too long.
Result<void> pasteSongSection(Setlist& setlist, int songIndex, const SectionCopy& copy, int at);
// The inversion chosen for chord `chord` of a song (0 to 3); -1 forgets it.
Result<void> setChordInversion(Setlist& setlist, int songIndex, const QString& chord, int inversion);
// Loops start and stop on the bars (true) or press to press.
Result<void> setSongLoopSync(Setlist& setlist, int songIndex, bool sync);
// A synced loop's length in bars (0 = open).
Result<void> setSongLoopBars(Setlist& setlist, int songIndex, int bars);
// The looper's keyboard controls (validated).
Result<void> setLoopControls(Setlist& setlist, const LoopControls& controls);
// The mixer's keyboard knobs (validated).
Result<void> setMixerControls(Setlist& setlist, const MixerControls& controls);
// The panel's keyboard buttons (validated).
Result<void> setPanelControls(Setlist& setlist, const PanelControls& controls);
// Stores what one section plays and how long it is, replacing the setup of
// the same section (same name ignoring case, same occurrence).
Result<void> setSectionSetup(Setlist& setlist, int songIndex, const SectionSetup& setup);

// Inserts the copy directly after the original and returns its index.
Result<int> duplicateSong(Setlist& setlist, int songIndex);
Result<int> duplicatePatch(Setlist& setlist, Cursor cursor);

Result<void> removeSong(Setlist& setlist, int songIndex);
// A song keeps at least one patch; removing the last one is refused.
Result<void> removePatch(Setlist& setlist, Cursor cursor);

// `to` is the final index of the moved item.
Result<void> moveSong(Setlist& setlist, int from, int to);
Result<void> movePatch(Setlist& setlist, int songIndex, int from, int to);

// The song's backing track: a plain file name in the setlist's folder, or
// "" for none.
Result<void> setSongBackingTrack(Setlist& setlist, int songIndex, const QString& fileName);
// The song's stems (files in the setlist's folder, with their levels and outputs).
Result<void> setSongStems(Setlist& setlist, int songIndex, const std::vector<BackingStem>& stems);
// The song's markers (names trimmed; kept in the track's order).
Result<void> setSongMarkers(Setlist& setlist, int songIndex, std::vector<TrackMarker> markers);

// New channel named after the instrument. Returns its index.
Result<int> addChannel(Setlist& setlist, Cursor cursor, const PluginSlot& instrument);
// The channels (a saved group, #127) added after the sound's own, each as
// it is (its plugins' settings, effects, zone, levels) but its own copy: a
// new id, its plugins linked to nothing (share ids cleared), a name taken in
// the sound told apart by a number. All or none: past the sound's channel
// limit, or with a channel that is not valid, nothing is added. Returns the
// first one's index.
Result<int> addChannels(Setlist& setlist, Cursor cursor, const std::vector<Channel>& channels);
// New channel playing an audio input (1-based; `inputRight` 0 = mono)
// through its effects, instead of an instrument. Returns its index.
Result<int> addInputChannel(Setlist& setlist, Cursor cursor, const QString& name, int inputLeft, int inputRight);
Result<void> removeChannel(Setlist& setlist, Cursor cursor, int channelIndex);
// Moves a channel of the sound so it ends at `to` (#94: strips in the order
// played on stage). Every slot keeps playing its own plugin instance (its
// settings): a plugin's instances go by their order in a sound, so when the
// move would hand one to another slot (the same plugin on two strips), the
// song's slots are linked for sharing first (sharing what they shared) and
// the keys that changed are returned, old -> new, for the engine
// (IEngine::renameInstances). Usually nothing changes: empty.
Result<std::map<QString, QString>> moveChannel(Setlist& setlist, Cursor cursor, int from, int to);
Result<void> addEffect(Setlist& setlist, Cursor cursor, int channelIndex, const PluginSlot& effect);
Result<void> removeEffect(Setlist& setlist, Cursor cursor, int channelIndex, int effectIndex);
// A channel's MIDI FX (#132): one more after those it has (the keys go
// through them in order); one taken out by its place. LimitExceeded past
// limits::kMaxMidiPluginsPerChannel.
Result<void> addMidiPlugin(Setlist& setlist, Cursor cursor, int channelIndex, const PluginSlot& midi);
Result<void> removeMidiPlugin(Setlist& setlist, Cursor cursor, int channelIndex, int midiIndex);

// Applies `edit` to a copy of the channel and commits it only if the result
// validates, so a bad value from the UI can never enter the model.
Result<void> updateChannel(Setlist& setlist, Cursor cursor, int channelIndex,
                           const std::function<void(Channel&)>& edit);

} // namespace gigchain::core
