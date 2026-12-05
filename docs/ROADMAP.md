# Roadmap

Plans for GigChain Keys beyond what works today (see the README). None of
this is built yet. Each item lists what is decided and what is still open;
the open questions get answered when the work starts.

The order is a suggestion. Items marked **shared** need the same building
block, so they are best built in that order.

---

## 0. Parity first

Players will not move their live rig to an app that does less than
MainStage or Gig Performer, however good the extras. So the basics they
rely on come before the new ideas below. First audited against the code on
2026-09-27; updated the same day after the gaps below were closed:

| What players need | Status | Where it stands |
|---|---|---|
| Never crashes, never drops out | **Ahead** | Plugins that crash while loading are switched off next start; the plugin scan runs in its own process; plugin state calls cannot end the app; a limiter guards the output. A plugin crashing *while playing* still ends the app (as in both rivals). |
| Instant patch changes | **Done** | Every sound in the setlist is loaded up front; switching swaps the patch in one audio block. |
| Held notes and tails carry over a patch change | **Done** | An instrument not in the new patch rings on: held notes until their keys (and sustain) are let go, reverbs until they fade. |
| Splits and layers | **Done** | Keyboard Zone (channel menu): key range, transpose, velocity range (layers), MIDI channel. |
| Keyboard knobs and faders control plugin settings | **Done** | Knobs (channel menu): learn a knob for any setting of the channel's instrument or effects, with a range; per patch. The plugin's own window follows. |
| Songs and patches switched from the keyboard | **Done** | Learnable buttons/pedals for next/previous song and patch, panic, tap tempo and backing track; Program Change picks the patch. |
| Tempo | **Done** | Plugins follow the tempo (and the beat and bar); each song can set one; tap tempo in the toolbar or on a pedal. |
| Backing tracks and click | **Done** | A backing track per song (WAV, MP3, FLAC...), played from the toolbar or a pedal; a click on every beat. |
| Audio inputs (vocal or guitar through effects) | **Done** | Choose the input device in Settings > Audio, then add an audio input channel in the mixer. |
| MIDI clock | **Done** | Sent to a chosen MIDI output; the tempo can follow a clock coming in (Settings > MIDI). |
| Undo | **Done** | Every edit to the setlist (Ctrl+Z, Ctrl+Shift+Z); a fader drag is one step. |
| Sounds out of the box | **Partly** | The app scans a `plugins` folder next to itself; an installer has to fill it (see below). |
| Plugin formats | **Partly** | VST3 and VST2. VST2 is hosted through our own definitions of its interface (Steinberg's VST2 SDK is not used), as Audacity, Ardour and LMMS do; VST2 shell plugins (Waves) are not yet. Audio Units on the Mac are not hosted (most Mac plugins also install as VST3). |
| Charts (chords and lyrics on screen) | **Ahead** | Built in; neither rival has them. |
| Master effects, meters, limiter | **Done** | |
| One instrument for many songs (MainStage's aliases) | **Done** | **Same as in another song** and duplicated songs share one loaded instrument; **Own copy for this song** splits one off. |

Audited again against MainStage 3 on 2026-10-09; still to build, in this order:

| What players need | Status | Where it stands |
|---|---|---|
| Per-layer MIDI filters (the pad ignores the sustain pedal, only one layer takes expression) | **Done** | Keyboard Zone > Takes: sustain, expression, mod wheel, pitch bend, aftertouch. |
| Knob pickup (soft takeover) and response curves | **Done** | Knobs > Pickup and Curve per learned knob; the mixer's learned fader and pan knobs pick up too. MIDI feedback to motor faders is still to do. |
| Bundled sounds | **Partly** | See below. |
| Outputs: a channel, the click or a stem to its own output (in-ears) | **Done** | The click (Settings > Audio) and any channel (mixer > Output) to outputs 3-4 up to 15-16, each pair limited; a song's stems too (Stems…). |
| Multi-track backing tracks with markers | **Done** | The backing track and up to 8 stems, locked together, each with its level, mute and outputs; named markers to jump to. Tracks are held in memory (45 minutes of audio per song in all); streaming from disk would lift that. |
| MIDI effects: arpeggiator, chord trigger | **Done** | Keyboard Zone > MIDI effects: a chord per key, an arpeggiator on the song's tempo. Scripted MIDI (MainStage's Scripter) is not planned. |
| External gear: Program Change and MIDI out per patch | **Done** | A song's External Gear: Program Change and bank to up to four synths when it comes up; any channel can play a hardware synth (its keys out on a MIDI output, with its audio input to hear it: MainStage's External Instrument). |
| Aux sends (one shared reverb) | **Done** | One Aux bus (its effects kept with the rig, beside the master's) fed by each channel's Send knob, after its fader. More than one aux bus is not planned yet. |
| Recording the performance | **Done** | ● Rec records the mix (after the limiter) to a WAV in the Music folder. Per-channel (multitrack) recording is not planned yet. |
| A layout of your own (screen controls mirroring the hardware) | **Partly** | The panel: the song's sounds and the sound's parts as buttons, each assignable to a pad, button or key (as an arranger keyboard's registration and part buttons). Free-form screen knobs and faders are not yet. |
| Another keyboard plays everything learned (Gig Performer's Rig Manager) | **Done** | Settings > MIDI > Teach…: each learned control is asked for by what it does; the keyboard is remembered. |

**Still open:**
- **Bundled sounds:** which open-source instruments ship (e.g. Surge XT and
  Dexed, both GPL like the app, and a free sampled piano), built and
  placed in `plugins/` by the installer (6). Their licences and credits go
  with them.
- **VST2 shell plugins** (several plugins in one file, as Waves'), and
  **Audio Units** on the Mac if players ask for them.

---

## 1. Instrument toggles and song sections

**First version built (2026-09-27).** The chart's
sections (pasted `[Verse 1]`, `[Chorus]`...) show centred and large, each
with the patch's instruments it plays (click [+] / ✕), and its length in
bars. Play counts the bars at the song's tempo and time signature (with a
count-in on the click) and switches the instruments by themselves a
sixteenth before each section (or a beat early), sample-exactly; the
backing track plays along; a pedal moves on to the next section. Songs
without sections play everything, as before. Still open below: tempo
changes inside a song, fades between sections.

**The idea:** within one song, switch sounds for the verse, chorus, drop and
so on without building a separate patch for each, and turn instruments on
and off with one easy toggle.

- A patch already layers several instruments (they all play together). What
  is new is choosing, per instrument:
  - **Always on:** plays whenever the patch is up (today's behaviour).
  - **Toggle:** on or off at the press of one button (on screen, a keyboard
    button or pedal, or the tablet remote).
- **Sections** inside a song (Intro, Verse, Chorus, Drop...): each section
  remembers which instruments are on, and moving to the next section
  switches them in one step, with no gap in the sound (the plugins stay
  loaded; only their volume changes).
- Moving between sections by button, pedal, Program Change or the tablet.

**Open:**
- Do toggles fade in and out (and how fast), or switch instantly?
- Do sections also change volumes and effects, or only which instruments
  play?
- How sections relate to the song chart (a "Chorus" section could follow
  the chart's `{chorus}`).

## 2. Loop station

**First version built (2026-09-28):** a looper strip
above the mixer (● record, ⟳ loop with a progress ring and bar count), one
audio loop per channel with up to 8 layers and undo, synced to the bars or
free (the first loop can set the tempo), loops playing on through sections
and patches and cleared with the song, a Loops menu, a toolbar pill while
the strip is out of sight, and keyboard buttons, pads and an instrument
knob learned per setlist (Record + Loop held = clear). **Next: plan 2,
headphone monitoring** (headphone output or second device, Live/Monitor,
cue per channel).

**The idea:** like a street performer's loop pedal. Record a phrase, let it
loop, and build atmosphere live: an arp looping on one instrument and pads
on another, while playing piano or drums on top.

- A row above each mixer channel strip, hidden until wanted.
- Two buttons per channel: **Record** and **Loop/Play**. **Holding both
  clears** the loop, as on hardware loop pedals.
  - A mouse cannot hold two buttons at once, so the screen needs another
    way to clear (long-press or right-click). Pedals and MIDI buttons can
    hold both.
- Each channel loops on its own.
- Keyboard buttons and pedals can be learned for the looper buttons.

**Open:**
- Record the sound (the plugin's output, like a loop pedal) or the notes
  played (MIDI: the loop follows a patch change to a new sound)?
- Does the first loop set the length for the others, so they stay in time?
- **Shared:** a tempo/clock (with 3).

## 3. Stack presets with built-in sidechain

**The idea:** the lush layered saw stacks on the drops of artists like
Illenium, Slander and Said The Sky, which normally take a lot of setup in a
production DAW. Build a stack once, save it, and play it live.

- A stack is several instruments layered as one sound: detuned supersaws,
  octave layers, sub, noise/air, pads.
- The stack runs through one group with shared effects (multiband
  compression, reverb, width).
- **Sidechain pumping built in:** a ducker that dips the stack's volume in
  time with the beat (the "pump" of EDM drops), synced to the tempo or
  triggered by a kick channel or a MIDI note. No real kick drum needed.
- Saved as a **stack preset** that can be dropped into any song's patch.

**Open:**
- Ship ready-made stacks? Everyone owns different synths, so presets must
  use the player's own plugins (never hardcoded plugin names).
- Where the tempo comes from: tap tempo, MIDI clock or a BPM per song.
- **Shared:** tempo/clock (with 2), channel groups / buses.

## 4. Tablet remote (iPad on the music stand)

**The idea:** leave the computer (PC or Mac) safely out of the way, and put
a tablet on the music stand or piano to run the show. No bulky laptop in
front of the player.

- The tablet shows a simple version of the app, much like the main screen:
  - the setlist, with song and patch switching;
  - instrument toggles and song sections (1);
  - volumes;
  - the loop station (2);
  - the song chart with chords and lyrics, large enough to read on stage.
- The computer does all the sound; the tablet only controls it and shows
  what is happening, over the local network.
- **Live lock:** while performing, the tablet can switch, toggle, set
  volumes and run loops, but cannot add or remove instruments. Loading a
  plugin mid-show can glitch the sound. Adding instruments stays possible
  outside Live mode.

**Open:**
- A web page any tablet opens in its browser (no app store; works on iPad
  and Android), or a real iPad app?
- How the tablet finds and pairs with the computer safely on a venue's
  network.
- Should adding instruments from the tablet be allowed at all (see Live
  lock)?
- **Shared:** Mac and Linux versions of the app (7).

## 5. Charts that follow the song

Charts are editable ChordPro with chords placed over the words, and Perform
shows the whole song.

**Done:** the song's timeline lights the chord it has come to, outlines the
next one, and scrolls the chart with it; Perform's Play, Next part, Loop
part and part tiles move it, as do pedals.

**Dropped (0.3): following the chords played.** Version 1 listened to the
keys and moved the song along. It could not be made reliable: a verse and
a chorus often share their chords, so a chord played could as well be the
chorus, and it jumped there. No stage tool players use (MainStage, Gig
Performer, MultiTracks Playback, Prime, OnSong) listens to the playing;
they all move on with a pedal, a tap or the timeline, and so does this app
now.

## 6. Installer

Build the app as an .exe plus module DLLs and package it into a Windows
installer, as Audacity 4 does. The core, engine and ui modules are kept
separate for this. With 7: a macOS app bundle and Linux packages.

## 7. Windows, macOS and Linux

**The goal:** the same app on all three, then a public, free, open-source
beta. Four pieces:

1. **Done: the platform layer and Linux.** Everything that differs by system
   lives in per-system files (`src/platform`, and a few engine files):
   crash reports (a signal handler and backtrace on Linux), one app at a
   time (a lock file and a per-user socket), plugin folders (`~/.vst3`,
   `/usr/lib/vst3`, `/usr/local/lib/vst3`), plugin windows (X11, with the
   host running the plugin's timers and events, as Reaper does), audio
   drivers (PulseAudio, JACK, ALSA), the scanner process, memory readings,
   timers. A test fails if system code appears anywhere else. Linux builds
   with GCC 13 and passes every test that is not about Windows, with Surge XT
   as its test instrument; ASan, the fuzzers and the soak run on Linux too.
   Windows works exactly as before.
2. **In testing: macOS.** The
   `_mac` files (plugin windows in an NSView, sized in points; Core Audio and
   Core MIDI; `~/Library/Audio/Plug-Ins/VST3`), Apple Silicon on macOS 13+,
   built and tested on GitHub's Mac machines by hand or on a release tag
   (`.github/workflows/mac.yml`), an ad-hoc-signed `.dmg` (not notarized:
   testers use Open Anyway once). A Clang 18 build at home
   (`linux-clang`) catches Apple-compiler errors before any Mac minute is
   spent. Next: a friend's M5 MacBook runs `docs/testing/mac-checklist.md`.
3. **Automatic builds and packages:** the Linux AppImage and `.deb`
   (`tools/package-linux.sh`, `.github/workflows/linux.yml`) are **done**,
   built on a release tag as the `.dmg` is. Next: the Windows installer built
   by GitHub too, and all three tested on every change.
4. **Going public:** the pre-publication check of the repository and its
   history, licence notices, a landing page with the downloads and a
   donate button, the first public beta.

**Open:**
- Audio Units on macOS: many Mac players have plugins as AU; is VST3 enough
  there?
- Real USB MIDI keyboards on Linux are untested in WSL (it has none;
  usbipd could pass one through); a Linux desktop tester would check them.
- Plugin artwork (`PlugIn.ico`) is a Windows folder icon; Linux and macOS
  plugins carry theirs differently or not at all.

## 8. The whole live rig: Keys, Vocals, Guitar and Drums

**The idea:** one free app that replaces the mixer, the pedalboard and the
vocal rack: a singer's, guitarist's, drummer's and keyboard player's whole
live rig on one laptop, every sound and effect changing with the song.
Software and plugins are becoming free; GigChain wants to be the app (and
the community) players choose when they stop buying racks of gear.

- **One app, one download, one community.** Not separate programs: the
  same engine, setlist, Perform mode and installers, with Keys, Vocals,
  Guitar and Drums inside. Each part brings its own players, videos and
  searches to the same download.
- **Our own effects, and the player's plugins too.** GigChain builds its
  own effects for every part, as good as can be made, so nothing has to be
  bought; any VST3 or VST2 plugin the player owns always works instead or
  alongside.
- **Interest decides the order:** players tick what they'd use on the
  website's roadmap page (`site/roadmap.html`, counted anonymously with
  GoatCounter); the most-wanted part is built first.
- **What is built already:** audio input channels (a mic or guitar through
  any effects, see 0), per-song sounds switched in one press, VST hosting,
  the built-in reverb, backing tracks and click, MIDI from any controller.

**Keys:** what the app does today.

**Vocals:**
- Ready-made vocal chains on a mic input (clean, big ballad, rock,
  doubled/wide), from the app's own effects (EQ, compression, delay,
  reverb), changing with each song and section.
- Any vocal plugin the singer owns can be loaded instead.

**Guitar:**
- A pedalboard on the laptop: ready-made chains (clean, crunch, lead,
  ambient) on a guitar input, switched per song or by a footswitch.
- Loads any amp-sim plugin the player owns.

**Drums:**
- An electronic kit as the controller: each pad plays a drum plugin
  (free ones such as Steven Slate Drums Free or MT Power Drum Kit, or
  EZdrummer, Superior Drummer, Addictive Drums).
- A different kit per song, switched with the setlist like keyboard sounds.
- Click and backing tracks for the drummer (built already).
- Miked acoustic drums later: several inputs at once.

**Suggested order:** Drums first if a quick win is wanted (it mostly reuses
MIDI and per-song sounds), then Vocals, then Guitar. One video for each
("Free live vocal effects from your laptop", "A free pedalboard, no
pedals"), all pointing to the same download.

**Open:**
- Which ready-made chains ship, and which of the app's own effects they
  need that do not exist yet (amp and cabinet, pitch correction, doubler).
- Whether each part has its own look or start screen, or one app shows
  them all.
- Low latency matters more for a singer and a guitarist hearing
  themselves than for keys: what buffer and monitoring each needs.
- The name: "Keys" fits a keyboard app; a whole-rig app may want a broader
  name later.
