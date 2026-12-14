# Splits, layers and knobs

When a song has more than one instrument you decide **which keys** each one
plays and **how hard** you must play to hear it. And the knobs and sliders on
your keyboard can move any setting of any plugin.

## All together, or one at a time

Each sound has a **play mode**, switched with the **layers** button in the top
bar (next to **Keys** and **Mixer**; hover over it to see which mode is on). It
shows three layers for all together, one layer, lit, for one at a time:

- **All together** (the usual): every instrument plays on every note. A piano,
  a pad and a synth stack into one big sound. Mute or solo strips to choose,
  and let the song's sections change it per part (piano alone in the verse,
  the synth in the chorus: see [Sections, tempo and backing tracks](sections-and-tempo.md)).
- **One at a time:** only the **selected** strip plays. Click another strip
  to switch: the change is instant, and notes you are holding ring on.

A strip that would be silent if you played now is **dimmed**. Hover over it
to see why: *Muted*, *Another channel is soloed*, *Not in Chorus*, or
*One at a time*.

## The panel: sounds, parts and your pads

The bar above the mixer works like the front panel of a Yamaha, Casio, Korg
or Nord (show or hide it with the **grid** button in the top bar):

- **SOUNDS:** the song's sounds as buttons, like registration memory or
  program buttons. The one playing is lit; click another to switch. Notes you
  are holding and reverbs ring on. **+** adds a sound after the others: a
  **copy** of the one playing (same instruments, ready to change) or an
  **empty** one; type its name straight away. Double-click a sound to rename
  it; right-click to rename, duplicate or delete it.
- **PARTS:** the instruments in the sound playing, like *Right 1 / Right 2 /
  Left* or a Nord's section buttons. Lit means on: click to take the strings
  out, again to bring them back. A split part shows its keys (*Bass C1–B2*).
  **+** adds an instrument to the sound.

The panel shows in Edit, and in Perform when you show it (the grid button in
the top bar); on a small screen it steps aside so the chart and mixer fit.
Your pads work either way.

**Your pads (or any button, footswitch or spare key) on the panel:** click
**Assign**, tap a sound or a part, then press the pad on your keyboard that
should do it. Its name appears under the button. Tap the next one, and so on;
**Done** when finished. A sound's pad picks the sound in that place in every
song (pad 1 always the first sound), and a part's pad turns that part on and
off. A pad you assign is never played as a note. Right-click a button to
forget its pad.

A typical setup, as on an arranger keyboard: sound 1 *Piano*, sound 2 *Piano
+ Strings*, sound 3 *Organ*, sound 4 *Bass + Piano* split; pads 1–4 pick
them, pad 5 brings the strings in and out.

## Keyboard zones (splits)

Right-click a channel strip and choose **Keyboard Zone…**.

- **Lowest key** and **Highest key:** the keys this instrument plays. Bass on
  the left hand and piano on the right: set the bass to *C1–B2* and the piano
  to *C3–C7*.
- **Set by playing:** no notes to type. Click it, press the lowest key it
  should play, then the highest (as holding *Split* and pressing a key on an
  arranger keyboard). It works for your pads too: press the first and last
  pad, and a drum kit or a sound effect plays on the pads while the keys play
  the rest. If the other parts would hear the pads as well, **Keep them on the
  keys** leaves the pads to this part alone.
- **Transpose:** shift it up or down in semitones (+12 is an octave up). Handy
  to play a bass line an octave higher than it sounds.
- **MIDI: Keyboard:** *Every keyboard*, or one of your keyboards only. With
  two keyboards, give the organ the top one and the piano the bottom one.
  It is kept by the keyboard's name: unplug it and plug it back in (any USB
  port) and it plays its sound again. While it is not plugged in (or is set
  to buttons and knobs only), the channel plays from every keyboard, so a
  keyboard swapped in on stage plays it and it is never silent; the box
  says so. The on-screen keyboard plays every channel.
- **MIDI: Listens to:** *All channels*, or one channel only when your
  keyboard sends its zones on different channels.
- **Whole keyboard** resets it.

The strip then shows where it plays, for example *C2–B3 +12*.

## Chords and arpeggios from one key

In a channel's **Keyboard Zone**, under **MIDI effects**:

- **One key plays:** a major, minor, power (fifth and octave), sus2, sus4 or
  seventh chord, or octaves, built on the key you press. Big stabs and
  pads from one finger.
- **One key plays: Chords in the song's key:** each key plays the chord the
  song's key has on it. In D: D plays D major, E plays E minor, G plays G
  major, A plays A major, B plays B minor. Keys below C3 play an open, warm
  voicing (root, fifth and the third above); higher ones a close chord. Add
  the octave above with your thumb and its chord sounds an octave higher,
  over the first. A key outside the song's key, or a song with no key, plays
  itself and its octave. The key is the song's (the `{key: …}` line of its
  chart, or *Key:* in a pasted one), and moves with **Transpose everything**.
  Give the pad a zone on the left hand (see above) and your right hand is
  free for the piano part, while the pad plays the chords.
  A pedal or pad learned to **Chords in the song's key: on / off**
  (**Settings > MIDI > Pedals and pads**) switches those channels between
  the chords and single keys.
- **Arpeggiator:** hold keys and they play one after another, **Up**,
  **Down**, **Up and down** or **As played**, every **1/4**, **1/8**,
  **1/8 triplet** or **1/16** at the song's tempo, over **1 to 3 octaves**.
  The first note plays as you press; the rest land on the beat. Let go and it
  stops.

Both together arpeggiate the chord. They are kept per sound, like the zone.

## MIDI FX plugins

A plugin that plays MIDI rather than sound (an arpeggiator, a guitar
strummer, a chord plugin) goes in the channel's **MIDI FX** slots, above its
instrument. Click the empty slot and pick it: most list under
**Instruments**, some under **Effects**. (When the mixer is short, as on a
1080p screen, there is no empty slot, so the fader keeps its room:
right-click the channel and use **Add MIDI FX**.) Your keys go through it, and what it
plays comes out of the channel's instrument (and its hardware synth, if it
has one). Its own sound, if it has any, is not heard.

- Up to four per channel. The keys go through them top to bottom, after the
  chord and arpeggiator above, so each one plays what the one above it sent.
- Click one to open its window. Its power dot or right-click **Bypass**
  switches it off: the keys then pass it as they come. Right-click to
  replace or remove it.
- Its settings are saved with the sound, as an effect's are.
- A plugin that plays no MIDI can't be a MIDI FX: the app says so when it
  loads, and the channel plays your keys as they come.

A setlist with MIDI FX is saved as a newer file, so older versions of the
app refuse to open it rather than lose them.

## Velocity layers

Two channels on the **same keys** with different **How hard (velocity
layer)** ranges make a layer: play softly and you hear one, play hard and you
hear the other. For example a soft pad at velocity *1–80* and a brass stab at
*81–127*.

## Knobs, faders and wheels

Right-click a channel strip and choose **Learn a keyboard knob for a setting
of …**: move the setting in the plugin's own window, then the knob on your
keyboard. Done. Or choose **Knobs…** to pick the setting from a list:

1. Click **Learn a knob**.
2. Pick the setting it should move: choose the plugin, then search its
   settings (*Cutoff*, *Reverb mix*, *Drawbar 1*…). Or click **Learn** and
   move the setting in the plugin's own window.
3. Move a knob or slider on your keyboard. Done.

**Mapped knobs** lists what each knob moves; **✕** removes one. Knobs are kept
per song, so the same knob can be a filter in one song and a leslie speed in
the next.

Each knob there also has:

- **A curve:** **Straight**, **Gentle start** (fine control at the bottom,
  the way an expression pedal should feel) or **Quick start**.
- **Pickup** (on unless you turn it off): when you change song, the knob on
  your keyboard is rarely where the setting is. With pickup, turning it
  changes nothing until it reaches the setting, then it takes over, so the
  sound never jumps. The mixer's learned fader and pan knobs pick up too.

A channel's **fader** and **pan**, and the **master**, learn a knob from
their own right-click menu (see [Sound and your keyboard](audio-and-midi.md)).

## The pitch wheel, mod wheel, sustain and expression

These go to every instrument that is playing, as do breath, foot pedal and
expression (CC 2, 4 and 11). The on-screen keyboard (the
**Keys** button) shows **Pitch**, **Mod** and **Sus** as they move.

To keep one away from an instrument, open its **Keyboard Zone** (the
channel's menu) and untick it under **Takes**: **Sustain pedal**,
**Expression pedal**, **Mod wheel**, **Pitch bend** or **Aftertouch**. The
classic case is a piano and strings layered together: untick the sustain
pedal for the strings, and the piano holds while the strings stop when you
lift your hands. Or let only the lead synth take the pitch bend.

See also: [Instruments and effects](instruments.md) and
[Sections, tempo and backing tracks](sections-and-tempo.md), which change
the instruments as the song goes.
