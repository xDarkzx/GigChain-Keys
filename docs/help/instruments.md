# Instruments and effects

GigChain Keys plays **VST3 and VST2 plugins**: pianos, organs, synths,
strings, and effects such as reverbs and delays. It finds the plugins
installed on your computer by itself (on Windows VST3 in *C:\Program
Files\Common Files\VST3*, VST2 in the folder your installers chose, such as
*C:\Program Files\VSTPlugins* or *C:\Program Files\Steinberg\VSTPlugins*).
**Settings > Plugins** shows how many were found.

A plugin installed both ways is listed once, as VST3 (usually its newer
version). A plugin's details in the browser say which it is ("Built with VST
2.4"). VST2 "shell" plugins, which hold several plugins in one file (as
Waves' do), are not played yet.

## The built-in instruments: Saw Stack Pro, Piano Pro and Pads Pro

Three instruments come with GigChain Keys (and the SoundFont Player, below), in the **Instruments** list as
*Built into GigChain Keys*. Their windows are the app's own, in the same
style, and work the same way:

- **The type**, in the middle of the top bar: click its name for the list, or
  step with **‹ ›**. A new type brings its own layers and effects, and sets
  the knobs where it starts them.
- **Master**, top right, sets its level.
- **Layers:** click a layer's light to switch it on or off, and drag its bar
  for its level.
- **Knobs:** drag up or right for more, or use the mouse wheel. Hover a knob
  to read its value. **MIDI Learn** above the window learns any of them to a
  knob on your keyboard.

**Saw Stack Pro** is the big layered saw sound of EDM, built the way
producers build a stack: each layer sits in its own part of the sound (sub,
bass, mids, highs and air) so nothing clashes or gets muddy. Its 28 types
come in five families: **Lead, Chords, Pluck, Pad** and **Bass**. **The
Stack** shows each layer with the part of the sound it fills, its level and
its light. **Cutoff, Resonance, Spread, Attack** and **Release** shape the
sound; **Reverb, Delay** and **Width** finish it. For Squash, Enhance or the
sidechain pumping, add those effects after it (below).

**Piano Pro** is a stage keyboard's pianos, in four families:

- **Acoustic:** *Concert Grand* (a recorded Yamaha C5, ten loudness
  layers), *Bright Grand*, *Ballad Grand*, *Upright Piano* and *Felt Piano*.
  Struck softly or hard, let go (you hear the dampers), and held with the
  sustain pedal: a held note rings on and fades as a piano does.
- **Electric:** a recorded *Rhodes* and *Suitcase Rhodes* (its tremolo
  swinging left and right), *Wurlitzer*, *Electric Grand* (a Yamaha CP80),
  *Pianet*, the FM *DX Piano* and *Lo-fi Keys*.
- **Synth:** *Poly Keys, Poly Strings* and *Poly Brass*, an 80s polysynth
  (saw, pulse and sub into a 24 dB filter, with its chorus).
- **House:** *House Piano, Big House Piano, Prog House Piano* and
  *Emotional Piano*, the grand as dance records use it.

Choose one from the list at the top (by family) or with the arrows. Its
layers are the piano, the same piano an octave up, soft strings and a sub.
Under its name it says what plays; the first time a recorded piano is used
it takes a few seconds to load ("Loading…") and an FM piano plays
meanwhile. **Tone, Resonance, Attack, Release** and **Width** shape it;
**Reverb, Delay** and **Tape** (wobble, warmth and hiss) finish it. Play it
from the keyboard at the bottom of its window.

**Pads Pro** is a pad to sit under the band: 23 pads in seven families
(**Piano, Guitar, Strings, Organ, Synth, Air** and **Atmos**), from a Juno's
warmth and a recorded string section to wind and the sea, all about as loud
as each other, so switching never jumps in level. Four knobs change any
pad: **Brightness** (darker or brighter), **Timbre** (warmer or more
forward), **Time** (how slowly it swells in and how long it rings) and
**Movement** (how much it moves). In the middle each pad is as designed.
**Chorus, Phaser, Delay** and **Reverb** finish it, and **Touch** sets how
much playing harder makes it louder (none at first).

## The SoundFont Player

The **SoundFont Player** (also in the Instruments list, *Built into
GigChain Keys*) plays SoundFont files (**.sf2**): a whole General MIDI set
of 128 sounds, or one instrument. Thousands are free online. It works as FL
Studio's SoundFont Player does:

- **The folder** (top left) chooses the file. It is read in the background
  ("Reading…"), and saved with the song by where it is: if you move or
  delete the file, the song says so and keeps its settings; put it back and
  open the song again.
- **Patch** and **Bank** step through its sounds with **‹ ›**; click the
  **name** for the whole list. (Bank 128 is a General MIDI SoundFont's drum
  kits.)
- **Reverb** and **Chorus:** the light switches the built-in effect on or
  off; **Level** is how much of it (the middle is as the SoundFont's maker
  set it). For other effects, use the channel strip.
- **Envelope:** **A**ttack, **D**ecay, **S**ustain and **R**elease. **All
  the way down, a slider plays the SoundFont's own value**; up, it sets
  that stage for every note. (Double-click a slider to send it back down.)
- **LFO** is the pitch wobble (vibrato): **DEL** waits before it starts,
  **AMT** is how much (fully left: the SoundFont's own; 12 o'clock: none;
  left and right of that it wobbles the other way round), **SPD** how fast.
- **Misc** is the filter: **CUT** closes it (darker), **MOD** opens it with
  the SoundFont's filter envelope. Fully left, both are the SoundFont's own.
- **Quality:** *Crunchy* is the gritty 1990s sound, *Standard* the usual,
  *HQ* the cleanest (a little more work for the computer). It matters for
  notes far from where a sound was recorded.
- **Mode:** *Instrument* stops a note when you let go; *Drums* plays every
  hit to its end; *Auto* plays bank 128 as drums and the rest as
  instruments.
- **Vel → Cut:** on, softer notes are darker, as the SoundFont standard
  has it; off, every note is as bright.

## Sustain Pads

Sustain Pads hold a pad on one key under the whole song, the way Sunday
Keys' Tonic pads do: the pad keeps going while you play, and moves with
you from song to song. Click the **Sustain Pads** button in the toolbar (the
waves) and choose where its panel goes: **Under the main area** or **In a
window of its own** (to drag onto another screen; close it, or click
**Reattach**, to put it back).

- **Tap a key** (C to B) to choose the key. It never starts the pad by
  itself, so you can get the next song's key ready in silence: the key lights
  amber.
- **Activate** fades the pad in, in that key (the key lights green), and
  fades it out again. Only Activate starts and stops the pad.
- While it plays, tap another key and the pad fades over to it, with no gap.
- **The pad:** *Warm, Lush, Dark, Air, Shimmer, Choir, Strings* or *Organ*
  (Pads Pro's). Step with **‹ ›** or click its name; a new pad fades over too.
- **Filter · Shimmer:** drag across for darker or brighter, and up for more
  shimmer (Pads Pro's).
- **Motion** is how much it moves (Pads Pro's); **Fade** is how long it
  takes to come in, go out and move from key to key (0.1 to 30 seconds).
- **−1 / 0 / +1** moves it an octave down or up.
- **Song key:** when lit, picking a song takes the pad to the song's key
  (from the `{key: …}` line of its chart). A small dot under a key marks the
  song's key.

### Its channel strip

While its panel is shown, or it plays, Sustain Pads has a strip of its own in
the mixer (**PADS**, before **Aux**), as a channel has:

- **Instrument:** *Pads Pro*, or your own pad plugin: drag a VST instrument
  from the browser onto the strip, or right-click the slot and pick **A VST
  instrument…**. Its window opens: choose its sound there (click the slot to
  open it again). Choosing another sound in it plays at once on the held
  chord. GigChain Keys remembers it and the sound you chose. **Pads Pro
  (built in)** in the same menu goes back. With a VST, its own window has
  the filter and movement, so **Filter · Shimmer** and **Motion** leave the
  panel.
- **Audio FX:** your reverbs, delays, EQs on the pad, Pads Pro or a VST
  alike: drag them onto the strip, or add them in its empty slot. Kept with
  your rig, as the Aux's.
- **The fader** with its meter, **M** to mute, and (with an interface that
  has more than two outputs) where it plays.

The pad never starts by itself when GigChain Keys opens. **Panic** stops it
too. Its sound, effects, fade, volume and place are remembered.

## The built-in effects: Squash, Enhance and Sidechain

Three effects come with GigChain Keys, in the **Add Effect** menu as *Built
into GigChain Keys*. They work after any instrument, your VSTs too. Click
one in a channel's effects to open its window; its settings are saved with
the song.

### Squash

Three-band upward and downward compression: quiet parts of the sound are
pulled up and loud parts pushed down, the lows, mids and highs each on
their own. It makes saws, plucks and pads big, dense and in your face.

- **Depth** is how much of it you hear (start around half).
- **The meters** show each band at work: orange when it is lifted, blue
  when it is pushed down.
- **Time** is how fast it reacts; **Upward** and **Downward** how hard it
  lifts and pushes; **In** and **Out** the level going in and coming out.

### Enhance

One knob that makes a sound fuller and more finished. Its four settings:

- **A:** tighter, mono lows, a little more width in the middle, and brighter
  highs. Light compression and saturation.
- **B:** mostly warmth and grit (saturation on the lows and highs).
- **C:** every band compressed, with the middle pushed forward. Good on keys
  and strings.
- **D:** one compressor into a limiter, to glue any sound together.

**Amount** blends from the sound as it was to the full effect. Enhance keeps
the sound at the same volume, so it gets fuller without getting louder.

### Sidechain

The pumping of a dance track:

- **Sync** ducks on the song's beat; **Note** starts again on every note you
  play.
- **Rate:** how often it ducks, from **1/16** to a whole bar **1/1**, with
  dotted (**D**) and triplet (**T**) lengths.
- **The display** shows the duck as it happens. **Drag across it** to make
  each dip shorter or longer (**Slope**).
- **The curves** under it: ordinary ducks, slower ones for bass, reverse
  "suction" swells, and rhythmic gates (pick **Gate** for a trance gate).
- **Depth** sets how far it ducks.

To switch any of them off for a while, use the power button on its slot.

## No instruments yet?

Free ones cover everything a keys player needs to start. **Help > Get free
instruments** (and the Instruments tab, when it is empty) lists them, each
with a **Get it** button to its download page:

- **Splice INSTRUMENT (LABS):** pianos, pads, strings and more (free with a
  Splice account).
- **Surge XT:** a big synth with hundreds of pads, leads, basses and keys.
- **Vital:** a modern synth with lush pads and leads (the free version).
- **Dexed:** classic 80s electric pianos, bells and basses.
- **Salamander Grand Piano:** a sampled concert grand, played in the free
  sfizz player.

Install them as their makers say (choose **VST3** when asked), then close and
reopen GigChain Keys: it finds new instruments when it starts.

## Load an instrument

Each instrument plays on its own **channel** in the mixer at the bottom of the
Edit view. To add one, any of these works:

- Open the **Instruments** tab of the left panel and **double-click** an
  instrument.
- **Drag** it from the list onto the mixer.
- Click the empty **Instrument** slot after the last channel and pick one
  from the menu (grouped by maker).

The instrument's own window opens in the **Instrument** tab of the main area,
so you can choose its preset and tweak it. Its settings are saved with the
song.

### Finding instruments

- **Search instruments** at the top of the list finds one by name or maker.
- Right-click one to **Add to favourites** (kept at the top), **Rate it**, or
  **Hide from list** (bring hidden ones back in **Settings > Plugins**).
- **Details** shows the maker, version, where it is installed and its website.

## An instrument on a second screen

The instrument's window can leave the main window, so you can drag it to a
second screen (or anywhere on the first):

- **Detach:** click **Detach** above the instrument in the **Instrument**
  tab, or press **Ctrl+Shift+D**. The instrument moves into a window of its
  own; drag it where you want it, and maximise it if you like.
- **Reattach:** click **Reattach** in that window, or press **Ctrl+Shift+D**
  again. It goes back into the Instrument tab. Closing the window does the same.

The bar at the top of the window:

- **Link** (lit): the window follows the channel you select, as the
  Instrument tab does, so one screen can always show the instrument you are
  playing. Switch it off and the window stays on its instrument.
- **MIDI Learn**, as in the Instrument tab.
- **The pin** keeps the window above every other window.

For more than one, right-click a channel strip and choose **Open … in its own
window**: each instrument can have a window of its own, on any screen.

An instrument shows in one place at a time (most plugins can only draw one
window). While it is in a window, the Instrument tab says so, with **Show
window** and **Reattach**.

The window that follows the channel you select is remembered: close GigChain
Keys with it detached and it opens again where you left it, on the same
screen and at the same size. If that screen isn't plugged in, it opens over
the main window instead.

## The same instrument in several songs

A piano you use all night needs loading only once. Click the empty
**Instrument** slot after the last channel, choose **Same as in another
song**, and pick it: this song now plays that very instrument, with its
preset and settings. **Duplicate** a song and the copy shares its
instruments the same way.

A shared instrument uses its memory once however many songs play it, which
matters for big sampled pianos and orchestras. Above its window the app says
**Shared by 3 songs: changes apply to all**: a change you make to it is heard
in every one of those songs. To change it for this song alone, click **Own
copy for this song**; the song then gets a copy of its own (it loads a
second one, so it uses more memory). **Undo** shares it again.

## Groups of instruments

Some instruments go together in many songs: violins, violas, cellos and
basses, say. Save them as a group once and add them anywhere.

- **Save a group:** right-click one of the sound's instruments and choose
  **Save as group…**. Every instrument of the sound is ticked: untick the
  ones to leave out, name the group and click **Save**. It keeps each
  instrument as it sounds now: its preset and settings, its effects, its
  part of the keyboard and its levels.
- **Add a group:** click **Group** after the last channel and pick it. Its
  instruments are added to the sound as instruments of their own, so a
  change you make to them here changes only this sound. **Undo** takes the
  whole group back out.
- Groups are kept with the app, not in the setlist, so every setlist can use
  them. Saving with a name you already used replaces that group. To delete
  one, click **Group** and choose **Remove a group**.

## Two instruments at once

Add a second channel and both play together: a piano with strings under it,
say. To give each its own part of the keyboard (a split) or have them answer
to how hard you play (a layer), see [Splits, layers and knobs](splits-layers-knobs.md).

## The channel strip

Each channel strip, top to bottom:

- **Colour tag and name** (hover for **✕**, which removes the channel; on a
  touch screen, tap the strip and the **✕** stays until you choose another).
- **The instrument slot:** click to open its window.
- **Effect slots:** click the empty slot to **Add Effect** (a reverb, a
  delay, an EQ…). Effects run top to bottom. Click an effect to open its own
  window; right-click it to **Bypass**, **Replace With** or **Remove Effect**.
- **Where it plays**, when not the whole keyboard (click to change).
- **Pan**, the **volume fader** and the **meter**.
- **Mute** and **Solo**.

**Right-click anywhere on the strip** (on a touch screen, hold a finger on
it) for the channel menu: **Keyboard Zone…**,
**Knobs…**, **Play Audio Input**, **Replace Instrument**, **Remove Channel**.

## Putting the strips in your order

Drag a strip by its **grip** (the six dots left of its colour tag) and let
go where you want it: a line shows where it will land, and past the edge of
the mixer the strips scroll along. With a finger, drag the grip too; a
finger slid over the rest of the strips still scrolls them. The order is
saved with the sound, and **Undo** puts it back. Each strip keeps its
instrument, its effects and their settings; the strip you had chosen stays
chosen (in **One at a time** the same instrument plays on). Keyboard knobs
learned for the mixer's faders follow the place, as on a control surface:
the first fader moves whichever strip is first. On stage (Perform) there is
no grip, so nothing moves by accident in a song.

## The Aux strip: one shared reverb

Left of the master, the **Aux** strip holds effects that channels share:
put one reverb (or a delay) there instead of one on every channel. Each
channel's small **Send** knob, above its pan, sets how much of that channel
goes to it: all the way left is off, then up to +6 dB. The send comes after
the channel's fader, so a muted or faded channel sends less too. What the
Aux effects give back is mixed in before the master (set the reverb to 100%
wet). Like the master's, the Aux effects are kept with your rig; the send
levels are saved with each song.

## The master strip

At the right end of the mixer, the **Master** strip is everything together.
Its effect slots (**Add an effect on everything**: an EQ, a compressor…) are
kept with your rig, not with the setlist, so they are the same in every song.
The **LIM** light shows the safety limiter at work (see
[Sound and your keyboard](audio-and-midi.md)).

## A microphone or a guitar

Click **Audio input** after the last channel and pick the input. The channel
plays what comes in, through its effects: a vocal with reverb, a guitar
through an amp plugin. Choose the input device first in **Settings > Audio**.

## Where the mixer goes

Click the **Mixer** button in the toolbar (the sliders) and choose where it
goes:

- **Hide the mixer.**
- **Along the bottom:** where it starts.
- **Down the left side** or **Down the right side:** the same strips, the
  loop station over them and the Aux and Master beside them, using the
  window's full height, so the faders are longer. Drag the mixer's edge to
  make it wider or narrower.
- **In a window of its own** (or **Ctrl+Shift+M**): the whole mixer goes
  into a window to drag onto another screen. Close that window (or press
  Ctrl+Shift+M again) to put it back.

GigChain Keys remembers where you put the mixer, and its window opens again
where you left it, unless that screen isn't plugged in (then it opens over
the main window). It works the same in Edit and in Perform.

## Show and hide

The **Mixer** and **Keys** buttons in the top bar show or hide the mixer and
the on-screen keyboard. The on-screen keyboard lights the keys you play and
can be played with the mouse.
