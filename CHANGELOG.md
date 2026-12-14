# Changelog

What changed in each version of GigChain Keys, newest first. The format
follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions
are numbered as described in [docs/RELEASING.md](docs/RELEASING.md).
Downloads for every version are on the
[Releases](https://github.com/xDarkzx/GigChain-Keys/releases) page.

## [Unreleased]

### Fixed

- Two copies of one plugin on a strip or a bus (two reverbs set apart):
  removing or switching off the first no longer makes the second play the
  first one's settings, which a save then kept (#137).
- Touch screens: a finger on an effect's or MIDI FX's slot opens the plugin
  and never switches it off by its small power dot; switch it off from the
  slot's menu (hold a finger on it). The mouse keeps the dot (#138).
- The keyboard zone dialog is wide enough for the arpeggiator's lists:
  nothing is cut off at its right edge.

## [0.15.0] - 2026-12-14 (alpha)

### Added

- The top bar names the chord you play: hold keys and it shows *Cmaj7*,
  *Am7* or *D/F#*, as a chart writes it; let go and it stays, dimmed, until
  the next chord. See Help > Chord charts > The chord you play.
- **History: everything you played.** Played something great on stage and
  not sure what it was? Hover over the chord display for a picture of the
  keys you just played; click it for History. Every phrase you play is kept,
  with its date and time, the song, the sound and the chords: see its keys,
  play it back, or save it as a MIDI file. Find one by song, sound or chord.
  A gig log beside it lists the songs and sounds you switched to and any
  warnings, with their times. Kept only on your computer, for 90 days unless
  you choose otherwise; it can be switched off or cleared. See Help >
  History.
- **AI control (MCP).** AI apps on your computer that speak MCP (Claude
  Desktop, Claude Code, Cursor and others) can watch your rig, suggest
  changes, or make them: balance a layer, build a setlist, write a chart,
  find out why a channel is silent. Off unless you tick **Settings > General
  > Enable MCP server**; each AI app needs your **Allow** first, at the level
  you choose (watch, suggest or change). While a song plays it may only make
  small level and knob moves. Every change is an undo step and shows in the
  AI control window (the robot button), with **Stop all AI** to cut them all
  off. It only listens on your own computer: nothing is opened to the
  network. See Help > AI control.
- **MIDI FX plugins (#132).** Each channel has up to four **MIDI FX** slots
  above its instrument, for plugins that play MIDI: an arpeggiator, a guitar
  strummer, a chord plugin. Your keys go through them in order, and what they
  play comes out of the channel's instrument (and its hardware synth). Each
  can be bypassed, replaced, removed and opened in its own window, and keeps
  its settings with the sound. VST3 and VST2. See Help > Splits, layers and
  knobs > MIDI FX plugins.
- **Save instruments as a group (#127).** Pick some of a sound's strips,
  save them as a group with their plugins' settings, and add the group to
  any sound later.
- **Back where you left off (#131).** When the app reopens your last
  setlist at start (Settings: "Open the last setlist I used" and "…on the
  song and instrument I was on"), it goes back to the song, sound and instrument you were on.

### Fixed

- Touch screens: a tapped strip keeps its remove button, and a long press
  opens the menu a right-click opens, there under your finger (#120). The
  dividers and window buttons are big enough for a fingertip (#130), and
  dragging a divider on the Instrument tab works (#129).
- A double click on a strip's name renames it at once, even while a
  plugin's window has the keyboard (#126).
- Menus open above a plugin's window on the Instrument tab (#128).
- Linux: plugins built on a newer GLib load again (#122).
- A strip outside the playing song section stops its plugins' sequencers
  that follow the host's clock, so a looping effect no longer keeps playing
  (#133). A plugin set to its own internal clock still plays on.
- The first instrument added to an empty setlist, and the song made for
  it, undo in one step.

## [0.14.0] - 2026-12-07 (alpha)

One setlist that works on two computers; the app opening where you left it;
JACK buffer sizes that apply at once; and the fixes players reported on
GitHub.

### Added

- **One setlist for two computers.** A setlist now remembers what each
  plugin is (its VST3 class id), not only where it was installed. Opened on
  another computer with the same plugins in other folders (another home
  folder, another yabridge folder), every instrument and effect loads from
  where it is installed there. Older setlists gain this the next time they
  are saved, for each plugin installed on the computer saving them. Asked
  for on GitHub (#107).
- **JACK: a new buffer size applies at once.** With JACK (and PipeWire's
  JACK), Apply in Settings > Audio now asks the audio server for the size
  chosen, and the sound comes back a moment later at it: no restart, no
  reloading the setlist. The whole audio server changes size, so other
  programs playing through it follow too. If the server refuses or keeps
  another size, you are told why, and the size is asked for again at the
  next start. Asked for on GitHub (#109).
- **The app opens on the tab you last used**, Chart or Instrument. If you
  perform from the Instrument tab, the app now starts there, with the
  selected plugin's window open. With **Start in Perform** on, the app
  still opens in Perform, and the tab comes back when you leave it. Asked
  for on GitHub (#115).

### Fixed

- **Linux: Settings > General is kept after a restart.** The language,
  tuning, transpose, start in Perform, silence previous patch and autosave
  choices were saved but forgotten at the next start (since 0.11). They are
  kept now. Windows and Mac were not affected. Reported on GitHub (#114).

- **JACK on PipeWire: no more sound cut every second when the audio graph
  changes size** (an interface coming back, another app joining). The app
  now plays on at the server's new size instead of opening the sound again
  and again; if a server truly will not settle, it stops trying after a few
  times and says so. The log names the server's size. Reported on GitHub
  (#106).
- **An interface that is plugged in but will not open** no longer cuts the
  sound every few seconds while the app keeps trying. One set to a rate it
  cannot run at is found out before anything stops: the stand-in output
  plays on, uncut (with ASIO, which allows one driver open at a time, each
  try is a short gap). One that is busy is still tried (each try a short gap),
  but less and less often, at most once a minute, and at once when a device
  is plugged in. Either way you are told once.
- **A knob on your keyboard changes only the selected instrument.** A knob
  or fader the app has not learned used to reach every instrument in the
  sound, and each plugin moved whatever it maps that knob to (a piano's
  reverb jumped to full while you set up another instrument). Now it reaches
  only the selected channel (the strip you clicked). What you play on every
  layer still reaches every layer: keys, the sustain and other pedals, the
  mod wheel, pitch bend, aftertouch, volume and expression. A knob learned
  with MIDI Learn moves its parameter whichever channel is selected, as
  before. Reported on GitHub (#108).

## [0.13.0] - 2026-11-30 (alpha)

The app in ten more languages; a download for Intel Macs; strips you drag
into your own order; a screen that stays on mid-set; and the fixes Linux
players reported on GitHub.

### Added

- **Ten more languages.** GigChain Keys, its messages and its Windows
  installer now speak Hindi, Portuguese (Brazil), Spanish, Indonesian,
  German, French, Russian, Japanese, Korean and Chinese (Simplified). It
  starts in your computer's language when it has it; **Settings > General >
  Language** picks another (shown at the next start). The knob labels on
  the app's own instruments stay in English, as on hardware synths. The
  translations are new: if something reads wrong in your language, please
  say so on GitHub or Discord.
- **Intel Macs.** A download for Macs with an Intel processor (the file
  ending in `x86_64.dmg`, macOS 13 or later), next to the Apple Silicon one. It is the newest and least tested build, so reports
  are especially welcome. Asked for on GitHub (#79).
- **Strips in your order.** Drag a strip by the grip at its top left (the
  six dots), with the mouse or a finger, and drop it where you want it; a
  line shows where it will land. Near the edge of the mixer the strips
  scroll along. Every strip keeps its own plugins and settings (nothing
  reloads), the selected strip stays selected, and Undo puts the old order
  back. On stage there is no grip, so nothing moves by accident mid-song.
  Asked for on GitHub (#94).
- **The screen stays on while you play.** While the sound is running, the
  computer is kept awake and the screen on: no blanking, no lock, no sleep
  in the middle of a song. It lets go when the sound stops. **Settings >
  Audio > Keep the screen on while the sound is running** switches it off.
  On Windows, a screen saver you turned on yourself still starts: set it to
  (None) for gigs. Asked for on GitHub (#92).
- **An Apply button in Settings**: try a keyboard's mode, channel or touch
  and keep the window open. Asked for on GitHub (#85).
- **Hidden instruments one by one.** **Settings > Plugins** lists every
  instrument you hid, each with its own **Show again**; the browser offers
  **Show all hidden instruments** only when some are hidden. Asked for on
  GitHub (#84).
- **Copy a section into another song.** Right-click a part of the flow:
  **Copy section**. In another song, right-click a part: **Paste ... after
  this**, or the flow's **+** (or the chart's **⋯**): **Paste ... at the
  end**. It brings its words, chords and length, and plays that song's
  instruments of the same names. Ctrl+Z takes it out. Asked for on GitHub
  (#100).

### Changed

- **One at a time, on a touch screen:** the first touch on another strip's
  fader only selects that strip (and its sound); the fader moves once the
  strip is selected. Playing all together is unchanged. Asked for on
  GitHub (#86).
- **Linux: your desktop's own file and folder dialogs** (GNOME's, KDE's...),
  with their places, search and recent files, in your language. Without a
  desktop portal running, the app's dialog appears as before. Asked for on
  GitHub (#93).

### Fixed

- **Linux, JACK and PipeWire with yabridge plugins:** the app no longer
  closes by itself when the sound stops or restarts (quitting, Settings >
  OK, a MIDI port coming or going). Reported on GitHub (#81).
- **Linux, JACK:** when the server changes its buffer size, the sound
  comes back on its own instead of staying silent. Reported on GitHub
  (#82).
- **Linux, JACK on PipeWire:** the **Buffer size** you choose is used
  (it was ignored), and Settings shows the size you chose next to the
  server's. Reported on GitHub (#83).
- **The chart shows the song as its flow plays it.** A section added
  again with the flow's **+** (or played once more) now shows again in
  the Chart tab too, not only in Perform, marked "Played again". It is
  the same section: a word or chord changed in either copy changes both.
  A section the flow leaves out stays in the chart, marked "Not in the
  flow". Reported on GitHub (#99).
- **The mixer's faders on a 1080p screen.** With the mixer along the
  bottom and the loop station shown, a strip's fader was squeezed to a
  stub. A short strip now drops its section labels and the instrument's
  icon instead (the slot still names the instrument), so its fader has
  about twice the travel. A taller mixer looks as before.

## [0.12.0] - 2026-11-23 (alpha)

Two keyboards, two sounds; chords in the song's key; a welcome on the first
start and What's new after each update; JACK from the menu on Linux; and the
fixes players reported on GitHub.

### Added

- **A welcome, and What's new.** The first start shows three steps to your
  first sound, with the Getting started guide and the Discord. After each
  update, **What's new** lists what changed. At most twice in the app's life
  (after a real gig in Perform, and after a month) it asks whether you would
  like to support it, with **Don't ask again**.
- **A keyboard for each channel.** Two keyboards, two sounds: in a channel's
  **Keyboard Zone**, choose the **Keyboard** it plays from (organ on the top
  keyboard, piano on the bottom one), as in MainStage. It is kept by the
  keyboard's name, so unplug it and plug it back in, in any USB port, and it
  plays its sound again. While it is not plugged in, the channel plays from
  every keyboard, so another keyboard swapped in on stage plays it: never
  silence. **Every keyboard**, as before, is the default, and the on-screen
  keyboard plays every channel. Asked for on GitHub (#51).
- **Chords in the song's key** (like Sunday Keys' Easy Chord). In a
  channel's **Keyboard Zone**, **One key plays: Chords in the song's key**:
  each key plays the chord the song's key has on it (in D: E plays E minor,
  G plays G major). Low keys play an open, warm voicing; add the octave with
  your thumb for the chord an octave higher on top. With no key, a key plays
  itself and its octave. Give the pad the left hand and the right hand is
  free for the melody. A pedal or pad (**Settings > MIDI > Pedals and
  pads**) switches the chords on and off. Asked for on GitHub (#50).

### Changed

- **Settings > MIDI shows each device's whole name**, on a line of its own
  over its settings: a keyboard's two ports ("KeyLab mkII 88 MIDI" and
  "KeyLab mkII 88 DAW") no longer look the same. A name too long even for
  that shows in full when you point at it (#56).
- **Donate or sponsor.** **Help > Support GigChain Keys** now has
  **☕ Donate** (once, any amount, by card, Apple Pay or Google Pay through
  Buy Me a Coffee, no account needed) and **♥ Sponsor** (through GitHub
  Sponsors). **♥ Support** in What's new opens the new
  [Support page](https://xdarkzx.github.io/GigChain-Keys/support.html), with
  both side by side. The first goal is code signing (and Apple's
  notarisation), so Windows and Mac warn less when you install it.
- **Linux: JACK works from the menu on PipeWire.** The menu entry, the
  `gigchain-keys` command and the AppImage start the app through `pw-jack`
  when it is installed and PipeWire runs, so a JACK device chosen in
  Settings is there without a wrapper of your own (it was missing, and the
  app played through the system driver, with far more delay). The .deb now
  recommends the package that has `pw-jack` (`pipewire-jack`, or
  `pipewire-audio-client-libraries` on Ubuntu 22.04) (#70).
- **Linux: the app says when the session's realtime priority limit is 0.**
  Then the audio, and plugins running through Wine (yabridge) above all, can
  drop out about five times as often, and nothing said why. The app now
  tells you at start, and how to fix it: join the `pipewire` (or `audio`)
  group, then log in again (#71).

### Fixed

- **Messages from the start are seen.** What the app had to say while it was
  starting (no audio output, a crash last time) went by behind the splash
  screen, unseen. Each message now stays its full time once the main window
  is up.
- **Linux, JACK: the app no longer hangs at start** (or on a panic, or when
  a keyboard is plugged in) when PipeWire runs at another buffer size than
  the one asked for. The audio now stops at once instead of waiting for
  blocks that never come (#54).
- **A key pressed again before its key-up arrived no longer leaves a note
  ringing.** A lost key-up (a keyboard's firmware, a USB hiccup) made some
  instruments (Analog Lab among them) keep a voice nothing could end: the
  held note now ends before it plays again (#53).
- **Closing or killing the app while a plugin loads no longer switches the
  plugin off.** Only a real crash does; a load cut short twice in a row
  still does, so a plugin that takes the app down is never loaded at every
  start (#55).
- **A plugin switched back on (Settings > Plugins) loads at once** in the
  song and the effects that use it, without having to add a track first (#57).
- **Opening a plugin's window no longer freezes the app.** A plugin that keeps
  its window a pixel or two off the size asked (Surge XT on Linux), or keeps a
  size of its own (Analog Lab V), set off endless resizing: the app stopped
  responding every second, for minutes. The window now settles at once (#59).
- **Linux: a detached plugin window shows the plugin** (it was empty, for
  every plugin): the plugin now opens once its window is on the screen, and
  opens again if the system replaces that window (#59).
- **Analysers show the sound going through them** (FabFilter Pro-Q 3's
  spectrum was empty, so there was nothing to see where to cut). What a
  plugin measures while playing now reaches its window (#61).
- **A plugin's own window follows your keyboard's knobs.** Knobs a plugin maps
  to its own controls (Analog Lab with an Arturia KeyLab, out of the box) moved
  the sound while the knob on screen stood still; the window now moves with
  them, and with any change the plugin makes itself (#60).

## [0.11.0] - 2026-11-16 (alpha)

The settings a live keyboard player needs, MainStage's and more: your own
plugin folders, each keyboard's touch, tuning, transpose everything,
autosave with backups, and Linux downloads again.

### Added

- **Your own plugin folders, and Rescan.** Settings > Plugins lists every
  folder plugins are found in; add your own (another drive, a folder of
  your own) and remove them again, and click **Rescan plugins** after
  installing one: no restart. Asked for on GitHub (#42).
- **Touch per keyboard** (Settings > MIDI): Normal, Light touch, Heavy
  touch or Fixed, for every note that keyboard plays.
- **Tuning** (Settings > General): A4 from 415.3 to 466.2 Hz for the app's
  own instruments, to play with a piano or a recording that isn't at 440.
- **Transpose everything** (Settings > General): every keyboard moves
  together, even mid-song; a badge in the toolbar shows it while it is on
  (click it to change it or turn it off).
- **Autosave and backups** (Settings > General): a changed setlist is saved
  by itself every few minutes, never while you perform (going into Perform
  saves it first), and every save keeps the version before it (the last 10).
- **Start in Perform**: with "Open the last setlist I used", go straight
  into Perform.
- **Stop the previous sound at once** (Settings > General), for clean cuts
  between songs; by default it still rings out.
- **Dropout warnings** (Settings > Audio): when the audio clicks or drops
  out you are told, with what usually fixes it.
- **Middle C as C3 or C4** (Settings > MIDI).
- **⭐ Star on GitHub** in Help and About, and one friendly ask, once ever
  (never while you perform).

### Changed

- The plugin page shows the folders really looked in (it showed the Windows
  folder on every computer).
- Pads Pro takes less of the computer: FM Crystal Bells a quarter less,
  and every pad a little less, sounding exactly as before.

## [0.10.0] - 2026-11-14 (alpha)

The sound update: real pianos in Piano Pro, every Pads Pro knob on every
pad, and Squash, Enhance and Sidechain as effects of their own.

### Added

- **Piano Pro: real recorded pianos and electric pianos, and a new window.**
  A concert grand (the Salamander Yamaha C5, ten loudness layers), an
  upright, a Rhodes and a suitcase Rhodes, a Wurlitzer, a CP80 electric
  grand and a Pianet, all recorded; held and pedalled notes ring on and fade
  as a piano's do. Three 80s polysynth sounds (Poly Keys, Strings, Brass).
  The window is laid out as Pads Pro's: a browser by family, a picture for
  each piano, its layers, its knobs and a keyboard to play it.
- **Squash, Enhance and Sidechain: effects of their own,** each with its own
  window, to load on any channel.

### Changed

- Piano Pro's and Pads Pro's recordings now come as one 110 MB sound pack
  (was a 650 MB download), and the installers include Pads Pro's string
  section and piano.
- Saw Stack Pro and Piano Pro no longer carry their own OTT, Enhance and
  sidechain (use the effects instead).
- Pads Pro: Brightness, Timbre, Time and Movement now change every pad;
  its Grand Piano rings on while held; Orchestra Strings and Twin Horizon
  are in tune; Nebula takes half the computer it did.

## [0.9.0] - 2026-11-11 (alpha)

The SoundFont Player: GigChain Keys now plays SoundFonts (.sf2).

### Added

- **The SoundFont Player: play .sf2 SoundFonts.** A built-in instrument
  that works as FL Studio's SoundFont Player does: choose a SoundFont file,
  step through its sounds by patch and bank or pick one from the list, and
  shape them with the same controls: Reverb and Chorus (built in, with their
  level), the envelope's four sliders, the pitch LFO, the filter's cutoff
  and modulation, and the quality, mode (instrument or drums) and
  velocity-to-cutoff options. Every slider and knob all the way down plays
  the SoundFont as it was made. The file is saved with the song; a moved or
  missing one is named, and its settings kept. Played by FluidSynth.
  Asked for on YouTube.

## [0.8.4] - 2026-11-10 (alpha)

A Linux fix: the downloads use your own PulseAudio again.

Thanks to **GrgMdmn** for the report, which traced it to the exact
library.

### Fixed

- **Linux: the app no longer runs out of memory on PipeWire**
  ([#37](https://github.com/xDarkzx/GigChain-Keys/issues/37)). The 0.8.3
  AppImage and .deb carried their own copy of PulseAudio's library, older
  than the system's. Playing through PulseAudio (or PipeWire, which stands
  in for it), the two mixed in one app: sound was queued without end until
  the system closed the app, about half a minute after it started. The same
  copy made the app freeze for up to two minutes at start, even with JACK.
  The downloads now use the system's own PulseAudio, D-Bus and systemd
  libraries, and the build refuses to package a copy of a sound or graphics
  system again.
- **Linux: the .deb installs JACK's library.** The app needs it to start,
  even when JACK is not used, and a system without it could not start the
  app.

### Added

- **Using JACK on PipeWire** in the help (Settings > Audio) and the README:
  start the app with `pw-jack`, or JACK's devices are not there. A JACK
  device found missing at start now says so in its message.

## [0.8.3] - 2026-11-08 (alpha)

The chart moves with the flow, menus that open clean, Perform's parts take
the chart there, and editing a long chart no longer freezes the screen.

Thanks to **riversongswgs-glitch** for testing the releases and reporting
these (and #25, #27-#30) with videos and logs.

### Fixed

- **The chart moves with the flow** ([#32](https://github.com/xDarkzx/GigChain-Keys/issues/32)).
  A part dragged along the Flow bar now moves its section in the chart too:
  the chart's sections are written in the order the flow first plays them.
  Playing, the chart no longer jumps to the bottom and back for a section
  written at the end. The flow and each section's instruments go with it,
  and one **Ctrl+Z** puts both back.
- **A chord's menu opens on its own** ([#33](https://github.com/xDarkzx/GigChain-Keys/issues/33)).
  A right-click on a chord opened the chord's menu and the line's menu, one
  over the other.
- **Editing a long chart no longer freezes the screen.** Each edit built
  the whole chart again with a menu for every chord and a box to type in
  for every word, and Practice, while shut, drew every note of the song
  again: about a second's freeze for each chord changed in a full song. Menus
  and boxes are now made when they are opened, and Practice draws only when
  it is on screen: an edit is about four times faster, opening a song's
  chart too.
- **A chart typed with no song yet** (⋯ > **Edit as text**, in a new
  setlist) makes the first song, as a paste does. It said *Song 0 does not
  exist* and the text was lost. A chart that cannot be saved now keeps the
  editor open with the text in it, and no song at all is said as *There is
  no song yet*.
- **A chart's text stays with its own song.** With ⋯ > **Edit as text**
  open, a song changed by a pedal, a program change or the setlist, **Done**
  wrote the text over the song then shown. It now goes into the song it was
  opened on (that song removed meanwhile: said, and the text stays). The
  same for **Import file…** and **Add stems…**: what is picked goes to the
  song it was picked for, even when the song changed while choosing.
- **A chord or word being typed stays with its own song.** A song changed
  with no click while a chord or a word was half typed put it into the next
  song's chart, at the same place. It is now let go, as **Esc** does.
- **Removing a section's title keeps the others' instruments.** In a chart
  with two choruses, removing the first one's title gave the second one the
  first one's instruments, and its places in the flow. Each section now keeps
  its own; the one removed leaves the flow. The same for a note made a
  section in the middle of a chart.
- **Save As keeps the backing tracks and stems.** Saved into another folder
  (a USB stick for the gig), a setlist played none of them: they stayed in
  the old folder. They are copied with it now; anything that cannot be is
  said.
- **Practice keeps each song's tempo.** Practising slower and then picking
  another song left that song at the last one's tempo. Changing sound while
  practising no longer stops Practice and sends it back to the start.
- **Perform keeps your place when the sound changes.** A sound picked with a
  pedal threw the chart back to the top of the song.
- **Quitting no longer freezes while a piano is being read.** Now and then
  the audio decoder stopped answering partway through a file, mostly on a
  Mac. Piano Pro's recorded piano then never arrived, and quitting waited for
  it forever. A file the decoder stops on is now tried once more (it reads
  the second time), and a read is let go at once when the app quits. The
  same goes for backing tracks.

### Added

- **Perform's parts take the chart there** ([#34](https://github.com/xDarkzx/GigChain-Keys/issues/34)):
  tap a part's tile and the chart goes to it, at once when stopped, and
  when the part comes in while playing.
- **Cancel** beside **Done** in ⋯ > **Edit as text**: out of the text
  without saving it.

## [0.8.2] - 2026-11-06 (alpha)

Practice in time with the click, the flow you can drag, chord lengths, and a
big count-in.

### Fixed

- **Practice now plays in time with the click, and matches Perform**
  ([#30](https://github.com/xDarkzx/GigChain-Keys/issues/30)). Practice kept
  its own time, apart from the click, and counted chords its own way: the
  same chord twice in a row (*Am Am*) became one, and a section played twice
  had its chords halved, so chords fell between the clicks. Now Practice
  goes by the click's own clock: its bars start on the click's accented beat,
  its notes play on the beat to the sample, the song's tempo is set on the
  click (and slowed with **Speed**, then put back), and each chord lasts as
  long as Perform's timeline gives it, changing on bar lines (or beats).
- A song without a tempo of its own is practised at the tempo playing, the
  click's, not at 120.

### Added

- **The Flow bar, by hand** ([#27](https://github.com/xDarkzx/GigChain-Keys/issues/27)):
  drag a part along the bar to move it; click a part to go to it in the
  chart; right-click it for its menu; click or right-click an arrow between
  two parts to put a section in there.
- **On stage the chart follows the flow:** Perform shows the song in the
  order it is played, each section as many times as it is played, the part
  playing lit.
- **Chord lengths:** right-click a chord in a row of chords, **Length**: half
  a bar, or 1 to 4 bars. Written as the row's bar lines (`| Am |  | C G |`),
  played so by Practice and the song's timeline.
- **A big count-in** ([#28](https://github.com/xDarkzx/GigChain-Keys/issues/28)):
  *1 2 3 4* large in the middle of the screen while a song counts in, and in
  Practice's count-in bar. Turn it off in the click's menu.
- **Practice: the song's parts** ([#29](https://github.com/xDarkzx/GigChain-Keys/issues/29))
  under the toolbar, the one playing lit and filling; click one to go there,
  or click along the song's line under them.
- **The click's menu** (right-click the metronome button): its **Volume**,
  **Only while a song or Practice plays**, and the big count-in. Remembered.

## [0.8.1] - 2026-11-05 (alpha)

Fixes: Sustain Pads wait for Activate, chords drag anywhere in a chart, and
the window's buttons always stay in sight.

### Added

- **Drag chords anywhere in a chart** ([#25](https://github.com/xDarkzx/GigChain-Keys/issues/25)).
  A chord dragged from the palette or the chart lands in the nearest
  sensible place, marked before you let go: on the nearest word, between the
  chords of a row, on an empty line, or on a new row under a section's title.
  The chart scrolls when you drag near its edge.
- **Rows of chords for intros and solos:** a part with no words is a row of
  chords in order, with bar lines; drag them along the row to reorder, type
  one at its end with **+**.
- **Delete a whole line** of a chart in one click: the **✕** at its right end
  when the mouse is over it (or from its right-click menu).

### Fixed

- **Sustain Pads: a key tapped no longer starts the pad.** Tapping a key
  only chooses the key (it lights amber, ready), so you can pick the next
  song's key in silence; **Activate** starts and stops the pad. While it
  plays, a new key still fades over to it, and tapping the key that is
  playing no longer stops it.
- **Recent setlists that were moved or deleted** show as *Moved or deleted*
  on the start screen, and opening one says so in plain words and takes it
  off the list (it used to say only "File not found").
- **The window's minimise, maximise and close buttons always stay in sight**,
  however narrow the window: the toolbar measures itself and its least needed
  parts step aside one at a time (the CPU and memory display first, then
  Undo/Redo, Tap, the song and track readouts, Rec, the Loops label), never
  Panic, the modes, the tempo, Settings or Help.
- **Notes in a chart** get the same ✕ to delete them in one click.
- A chord dropped back where it was no longer marks the setlist as changed.
- Every message that pops up is now also written to the log, word for word.

## [0.8.0] - 2026-11-04 (alpha)

Sustain Pads under every song, with your own pad plugin and effects, and the
mixer where you want it.

### Added

- **The mixer where you want it:** the toolbar's Mixer button now drops
  down every place for it: hidden, along the bottom (as before), down the
  left or right side (the same strips at the window's full height, so the
  faders are longer), or in a window of its own for another screen
  (Ctrl+Shift+M). It is remembered, in Edit and Perform.
- **Pads Pro,** a third built-in instrument: lush worship pads in the spirit
  of the classic analog synths (*Warm, Lush, Dark, Air, Shimmer, Choir,
  Strings* and *Organ*), all equally loud. A square moves the tone and the
  shimmer; Motion, Bloom, Tail, Width, Touch and Reverb shape it.
- **Sustain Pads,** like Sunday Keys' Tonic: a pad held on one key under the
  song. Tap a key to play it, tap another to fade over to it, tap it again to
  fade it out. Choose the pad, the filter and shimmer, motion, fade time and
  octave, and let it follow each song's key. Its panel goes under the main
  area or into a window of its own, from the toolbar's Sustain Pads button.
  It has **its own channel strip** in the mixer: drag **your own VST
  instrument** onto it to play the pad (a new sound chosen in its window plays
  at once on the held chord, and is remembered), add your **reverbs, delays
  and EQs** in its FX, with its fader, meter and mute. Panic stops it too.

### Fixed

- **A section renamed to any name stays a section** ([#23](https://github.com/xDarkzx/GigChain-Keys/issues/23)).
  Renaming one to a name that didn't start with *Intro, Verse, Chorus…*
  turned it into a note: the section disappeared and the line couldn't be
  removed. Now any name works. Right-click a section's title to **Remove** it
  (its lines stay), and right-click a note to **Make it a section** or
  **Remove** it, which also fixes charts saved before.
- A song's key taken from a pasted or imported chart now updates everything
  that shows it at once.

## [0.7.0] - 2026-11-03 (alpha)

Your instrument on a second screen, and one knob for a bigger sound.

### Added

- **Instruments on a second screen:** **Detach** takes the instrument out of
  the main window into a window of its own, to drag to another screen;
  **Reattach** (or closing it) puts it back. Ctrl+Shift+D does both. With
  **Link** lit, the window follows the channel you select; with it off, the
  window stays on its instrument, and each instrument can have its own window
  (right-click a channel strip: **Open … in its own window**). A pin keeps
  it above other windows. The window opens where you left it next time,
  unless that screen is gone. Works with VST3 and VST2 plugins, Saw Stack Pro
  and Piano Pro.
- **Enhance in Saw Stack Pro and Piano Pro,** next to the OTT: one knob that
  makes a sound fuller and more finished, the way FL Studio's Soundgoodizer
  does. Click it to open its dial, then choose one of four settings (**A**
  punchy and bright with mono lows, **B** warm and gritty, **C** compressed
  with the middle forward, **D** a compressor into a limiter) and set how much.
  It keeps the sound at the same volume. It starts off, so songs you have
  already made sound exactly as before.

## [0.6.0] - 2026-10-23 (alpha)

Two instruments of its own, so the sounds of EDM need no paid plugin.

### Added

- **Saw Stack Pro:** a built-in saw-stack synth for the big layered EDM saws.
  Pick a type: *Supersaw Lead, Supersaw Chords, Future Bass Chords, Melodic
  Dubstep Lead, Trance Lead, Anthem Lead, Big Room Lead, Supersaw Pad,
  Supersaw Pluck* or *Reese Bass*. Behind each type are up to eight layers
  (sub, low saw, main, wide, octave up, body, pluck and air noise), each with
  up to 16 detuned saws, finished with the type's own drive, OTT, chorus,
  width, delay and reverb. Shape it with **Cutoff, Resonance, Spread, Attack**
  and **Release**, and finish it with **Reverb, Delay, OTT** and **Width**.
  Each knob can be learned to a knob on your keyboard. It is under
  **Instruments**, by *GigChain*.
- **A sidechain in both,** the way Kickstart does it. Choose from 12
  curves: duck, sub, reverse "suction" and rhythm. Set the length from 1/16 to
  a whole bar, including dotted and triplet lengths. Use **Mix** for how hard it
  ducks, and **Slope** (drag the display) for how long each dip lasts. It can
  follow the song's beat (**Sync**) or restart on every note you play
  (**Note**). A live display shows the curve with a moving playhead. A light
  by its name switches it off and on, keeping its settings.
- **Piano Pro:** a built-in EDM piano, with the same window, effects and
  sidechain as Saw Stack Pro. It has ten types: *House Piano, Big House
  Piano, Prog House Piano, Emotional Piano, Felt Piano, Grand Piano, Upright
  Piano, Electric Piano, DX Piano* and *Lo-fi Keys*. The acoustic types play
  a real recorded Kawai grand or Yamaha upright from Versilian Studios' VCSL,
  which is free to use (CC0). They play with loudness layers, the release
  sound when you let go, and the sustain pedal. The electric types are FM
  pianos in the Rhodes and DX7 style. Each piano can add an octave-up copy,
  soft strings and a sub, as big house pianos do. The knobs are **Tone,
  Resonance, Attack, Release, Width, Reverb, Delay, OTT** and the new
  **Tape** (wobble, warmth and hiss), and each can be learned to a knob on
  your keyboard. It is under **Instruments**, by *GigChain*.
- **Their windows** are the app's own, flat and modern: every layer shown at
  once with its light and level bar, the sound knobs, the effects and the
  sidechain each on its own card. The user guide (Help) has a page on both.

### Fixed

- **Panic** no longer resets the instruments when the audio would not pause
  first (that could crash the app); it still lets every note go.

## [0.5.0] - 2026-10-16 (alpha)

### Added

- **The panel:** the song's sounds and the playing sound's parts as buttons
  above the mixer, like a Yamaha's registration and part buttons or a Nord's
  program and section buttons. **Assign**, tap a button, press a pad (or any
  button, footswitch or spare key): that pad then picks the sound, or turns
  the part on and off, in every song. **+** adds a sound (a copy of the one
  playing, or an empty one) or an instrument right there; double-click a
  sound to rename it. New sounds are named *Sound 1, Sound 2…*.
- **Splits set by playing:** in **Keyboard Zone**, **Set by playing**, then
  press the lowest and highest key or pad it should play. Pads can play a
  drum kit or a sound of their own while the keys play the rest.
- **Teach another keyboard:** playing a backup keyboard, or the one at the
  venue? **Settings > MIDI > Teach…** asks for each knob and button you
  learned, one at a time, by what it does; move the one on this keyboard
  that should do it. Then every song, the mixer, the looper and your
  buttons work on it as on yours, and it is remembered for next time (as
  Gig Performer's Rig Manager).

### Fixed

- **No clicks when the sound changes:** a fader, pan, mute, solo or aux
  send moved while you play (the master's and the backing track's and stems'
  too), and a patch or song change that keeps an instrument at another
  level, now glide there in a few milliseconds instead of jumping, so
  nothing clicks or pops.
- **Reverbs and delays ring out when an instrument plays on:** when the next
  patch keeps an instrument but not one of its effects, that effect's tail
  now rings out to the end instead of stopping dead.
- **Panic stops everything:** the backing track, its stems and the looper
  stop too, and so does the song; a sustain pedal held down no longer keeps
  notes ringing after it.

## [0.4.0] - 2026-10-10 (alpha)

### Added

- **VST2 plugins:** older and free plugins that only ever came as VST2 now
  play too, found in the usual VST2 folders (on Windows the one your
  installers chose, *VSTPlugins*, and the common ones). They load, play, keep
  their settings and open their own windows like VST3 ones; a plugin
  installed both ways is taken as VST3. Hosted through our own definitions of
  the VST2 interface, not Steinberg's (no longer licensed) SDK.
- **Stems and markers:** a song can play up to eight stems with its backing
  track (right-click it, **Stems…**), locked together, each with its own
  level, mute and outputs: the click and the guide to the in-ears, out of the
  main mix. The flag button by the track's time jumps to named markers
  (**Add Marker at…** marks where the track is).
- **One instrument for many songs:** the mixer's **Instrument** slot offers
  **Same as in another song**, and a duplicated song shares its original's
  instruments. A shared instrument is loaded once, however many songs play
  it (a big sampled piano used all night no longer fills the memory once per
  song), and a change to it changes all of them, as MainStage's aliases do.
  **Own copy for this song**, above its window, gives one song its own.
- **What a channel takes from the keyboard:** in its **Keyboard Zone**, a
  channel can ignore the sustain pedal, the expression pedal, the mod wheel,
  pitch bend or aftertouch. Layer a piano and strings, and only the piano
  holds with the pedal.
- **Knobs that don't jump:** a learned knob (in a plugin, or a fader or pan)
  takes over only once it reaches the setting (pickup), so the sound never
  jumps when you first touch it after a song change. Each learned knob can
  also have a curve: straight, gentle start (for expression pedals) or quick
  start.
- **More outputs:** with an interface that has more than two outputs, send
  the click to a pair of its own (your in-ears, never the audience), and any
  channel to its own outputs (a guide or a pad to the sound desk). Each pair
  has the safety limiter.
- **Chord trigger and arpeggiator:** per channel (Keyboard Zone > MIDI
  effects), one key can play a chord (major, minor, power, sus, seventh,
  octaves), and held keys can play as an arpeggio (up, down, up and down, as
  played; 1/4 to 1/16 at the song's tempo, up to 3 octaves).
- **Hardware synths:** a song can call up a sound on up to four hardware
  synths (Program Change and bank select on their MIDI outputs) when it comes
  up: right-click the song, **External Gear…**.
- **Record the gig:** **● Rec** in the toolbar records what the audience
  hears to a WAV file in your Music folder.
- **One shared reverb (aux send):** the mixer's **Aux** strip holds effects
  every channel can share (one reverb, one delay, loaded once). Each
  channel's **Send** knob, above its pan, sets how much of it goes there;
  each song keeps its own send levels.
- **Play a hardware synth from a channel:** right-click a strip, **Play
  Hardware Synth**: its keys go out to the synth on a MIDI output, through
  the channel's split, transpose and MIDI effects. Add the synth's audio
  input to the same channel to hear it through the mixer.

### Changed

- **A new look:** the whole app now looks like a piece of stage gear, in the
  style of MainStage and Logic: channel strips in framed sections with real
  knobs and meters, a backlit display for the song, tempo and part, and
  recessed panels for the setlist and the chart.

### Fixed

- **The toolbar on a narrower screen:** the setlist's name no longer runs
  over the Panic and Undo buttons when the window is less than about 1,700
  pixels wide.
- **A short window:** the mixer no longer runs off the bottom of the window;
  it shrinks to fit and its strips stay whole, so the faders and buttons stay
  in sight.
- **Scrolling by touch:** on a touch screen, swiping the setlist or the
  instrument list scrolls it again instead of starting a drag.

## [0.3.0] - 2026-10-08 (alpha)

### Linux

- **Linux downloads:** an **AppImage** (one file for most distributions:
  make it executable and run it) and a **.deb** for Ubuntu, Debian and Mint
  (installs with a menu entry and opens `.gigchain` setlists). No more
  building from source.

### On stage

- **You move the song:** the song no longer listens to the chords you play
  to guess where you are (a verse and a chorus often share chords, so it
  jumped to the wrong part). It moves with Play (at its tempo along its
  flow), Next part, a tap on a part, a pedal, or your keyboard's buttons, as
  MainStage and Gig Performer do.
- **Perform's transport:** big **Play / Stop**, **Next part** and **Loop
  part** buttons, made for a finger on a touch screen, with the bar you are
  on and what is coming. A tap on a part's tile goes there at the next bar
  line. Stopped, Next part chooses where Play starts.
- **Touch screens:** a finger slid over the chart or the setlist scrolls it;
  taps press the buttons.

### Your keyboard's knobs and buttons

- **MIDI Learn:** right-click a channel's fader, its pan knob or the master
  fader and choose **MIDI Learn**, then turn a knob or fader on your
  keyboard. For a knob inside a plugin, click **MIDI Learn** above the
  plugin, move the knob there, then the one on your keyboard. Each time it
  says what was learnt. **Forget MIDI Learn** undoes it.
- **Transport buttons that just work:** keyboards sending MIDI Start/Stop,
  MMC or **Mackie Control** (the DAW mode of Korg nanoKONTROL, M-Audio,
  Arturia, Novation, Akai and others) play and stop the song, move by part
  (◀◀ ▶▶; with Shift, by song), loop the part and switch the click. A
  keyboard's second "DAW" port is opened for its buttons and knobs only, so
  it never plays a note twice (Settings > MIDI: **Plays**, **Buttons and
  knobs**, **Off**).
- **More to learn:** Play the song, Stop the song, Previous part and Click
  on / off join the pedal and pad actions in Settings.
- Expression, the mod wheel, breath, foot pedal and sustain go straight to
  the instruments.

### Instruments

- **Name an instrument after its sound:** double-click its name at the foot
  of its strip (or right-click > Rename…, or F2). The same plugin twice is
  numbered (*Analog Lab V 2*) until you name it.

### Practice

- **Warm-up:** Practice > **Warm-up** runs a daily warm-up at your level
  (Beginner, Intermediate, Pro): each exercise right hand, left hand, then
  both, with the finger to use on every note. Each run is scored (notes,
  timing, evenness, hands together, one tip); three clean runs with both
  hands raise the tempo, and passing a level opens the next.

## [0.2.2] - 2026-10-06 (alpha)

### Getting started

- **Free instruments to get:** no instruments installed? The Instruments tab
  (and Help > Get free instruments) lists free ones for pianos, synths and
  pads (Splice INSTRUMENT with the LABS sounds, Surge XT, Vital, Dexed, the
  Salamander Grand Piano), each a click from its download page.

## [0.2.1] - 2026-10-06 (alpha)

### Sounds

- **All together or one at a time:** each sound now plays **every**
  instrument together by default (layers: piano, pad and synth on every
  chord); mute, solo or the song's sections choose per part. Or switch it to
  **One at a time** (the layers button in the top bar): only the selected strip
  plays, and clicking another switches at once, held notes ringing on.
- **Fixed:** in a song with chart sections, only the first instrument played
  in every section not set up by hand. Every instrument plays there now.
- A strip that would be silent if played now is dimmed, and says why on
  hover (muted, another soloed, not in this section, one at a time).

### The song's timeline

- **Songs run on a timeline:** Play (or Space, your keyboard's Play/Stop
  buttons, a pedal, or optionally two quick presses of the sustain pedal)
  runs the song at its tempo along its **flow** (the chorus twice when the
  Flow bar says so). Instruments change at each part, the current chord
  lights in the chart and Perform's tile shows how far through the part you
  are.
- **Live controls on the bar line:** Next part (**N**, a tile), Repeat this
  part (**Shift+N**), Hold this part (**H**), Stop at its end
  (**Shift+Space**); pedals can learn them too. What is queued shows by the
  song display.
- **Chord follow** is now the option for free-time songs (Tempo… > Follow
  the chords I play). Songs from older files with a tempo run on the
  timeline; songs without one still follow their chords.
- The same chord twice in a row is two chords, each lit (and outlined as
  next) in its own place. Following chords by ear, the second is reached by
  striking it again at least 1.5 s after the first (comping on the first
  stays on it).
- A chart without section titles plays on its timeline too: one part, a bar
  per chord.
- Pedal names: "Next part" / "Previous part" were the sounds: now "Next
  sound" / "Previous sound".

## [0.2.0] - 2026-10-05 (alpha)

### Charts

- **The chart edited as cells.** Click a line: each word has a chord box
  above it (a bar where there is none yet). Type a chord in a box (Tab: the
  next word), click a chord to change it, drag chords between words and
  lines, double-click a word to change it. Chords are always drawn over
  their word.
- **Pasted chords land on their words.** A chord a chord site placed a
  letter or two into a word goes on the word's start.
- **A paste is one undo step** (the chart, the song's name, key, tempo and
  time together). The separate "Undo paste" bar is gone: Ctrl+Z does it.
- The chart scrolls with the mouse wheel again.

### Playing

- **How to play a chord:** tap a chord on stage (or right-click it in the
  editor, or tap its name in Practice): a keyboard with a dot on each key to
  press, ringed blue for the left hand and gold for the right, its notes by
  name, and its inversions. Keep the one you like for the song.
- **The song's flow:** the Flow bar over the chart sets the order the song
  is played in (a chorus three times, a verse after a verse…). Perform's
  part tiles and Practice follow it.
- **Chord follow keeps to the flow:** it only moves forward (the next chord,
  one missed chord caught up, the next part's opening). It no longer jumps
  to another part that opens with the same chords.

### Keyboard shortcuts

- **Space plays and stops the song** (its count and backing track; in
  Practice, play and pause). Next sound is **→**, as before.
- **↑ / ↓** change songs; **N** next section, **T** tap tempo, **C** click,
  **M** mute everything, **P** panic.
- Loop station: **R** records on the selected channel, **L** plays or stops
  its loop, **Shift+L** stops them all.
- A clicked song: **Delete** removes it, **F2** renames it, **Ctrl+D**
  duplicates it; **Ctrl+Shift+N** adds one. A clicked channel strip:
  **Delete** removes the channel. Never in Perform; Ctrl+Z brings it back.

### Practice

- **Left hand:** the bass note, an octave, root and fifth, or the full chord.
- **Right hand:** smooth, root position, or the inversions you chose.

### Fixed

- A MIDI clock test failed on machines that list a MIDI output they cannot
  open (no sound hardware); it now says so and skips.
- Perform's part tiles lit one too early after a part with no chords (a
  spoken intro).
- Tapping a part tile goes to that very part (the second chorus, or the
  chorus being played again), not the next time that section comes round.
- Renaming a section keeps its place in the flow and its instruments; a flow
  part whose section is gone from the chart is shown dimmed with a "?" and
  dropped at the next change to the flow.

## [0.1.0] - 2026-10-05 (first public alpha)

The first version for players to try and test: Windows 10 and 11 (64-bit),
and Apple Silicon Macs. An alpha: please report what works and what breaks.

### Sounds

- Plays the **VST3 instruments and effects** on your computer, found by
  themselves in the usual VST3 folders, each with its own window.
- **Instruments list** with each maker's artwork, search, favourites,
  ratings and hiding; details for every plugin (maker, version, website).
- **Mixer:** channel strips with an instrument, effects (bypass, replace,
  remove), pan, fader, meters, mute and solo; a **master strip** with its own
  effects; a **safety limiter** before your speakers.
- **Audio inputs:** a mic or a guitar through its own channel and effects.
- **Keyboard zones** (splits, transpose, MIDI channel) and **velocity layers**.
- **Knobs:** learn any knob, fader or pedal on your keyboard to any plugin
  setting, per song.

### Setlists and songs

- A **setlist** holds the night's songs, each with its own sounds, saved as
  one file; the last one can open at start, with every sound ready.
- **Instant song changes:** every sound is loaded up front; held notes and
  reverb tails ring on across a change.
- Change songs from the keyboard, **pedals and pads** (learned in Settings),
  or MIDI Program Change.
- **Undo and redo** for every edit.

### Charts

- **Chord charts:** paste a song from any chord website (cleaned up and
  placed over the words), import a chord sheet (ChordPro, OnSong and text),
  or type it in.
- **Edit where you read:** click above a word to add a chord, drag chords
  onto words, a chord palette, sections you add and rename in place, and the
  raw ChordPro text when you want it.
- **Sections that change the sound:** each part of the song picks which
  instruments play; they change by themselves, counted in bars or **following
  the chords you play**.

### On stage

- **Perform mode:** full screen, the chart big and clear (A−/A+ text size),
  the song's parts as tiles, Panic always at hand.
- **Tempo** per song, tap tempo, a **click**, **MIDI clock** in and out.
- **Backing tracks** (WAV, MP3, FLAC, M4A, AAC, OGG, AIFF) per song, in time
  with the song's sections.
- **Loop station:** a loop per instrument with layers, in time with the song
  or free; a loop shorter than the set length plays over and over to fill it,
  and what rings on past the end carries smoothly over the start. Record,
  play and clear from buttons and pedals on your keyboard.

### Practice

- **Practice mode:** the song's chords fall as glowing notes onto a piano
  keyboard, played the way a pianist would (bass note in the left hand,
  the chord in the right). **Listen**, **Play along** or **Wait for me**;
  slow it down to 25%; loop a section. Keys light up and turn green or red
  as you play.

### Help

- A **user guide** inside the app (**F1**): getting started, every part of
  the app, shortcuts and troubleshooting, with search. The same pages are
  in [`docs/help`](docs/help/README.md).
- **About** shows the version, the licence and the credits.

### Built not to fail

- Plugins are scanned in a separate process, and remembered until they change
  (start-up in moments, not seconds).
- A plugin that crashes while loading is switched off next time, and listed
  in Settings to try again.
- An unplugged MIDI keyboard or audio interface comes back by itself when
  plugged in again.
- A crash saves a report and says so at the next start.
