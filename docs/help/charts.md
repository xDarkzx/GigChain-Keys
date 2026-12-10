# Chord charts

Every song can show its **chords and lyrics**, with each chord sitting over
the word it changes on. You edit the chart right where you read it, in the
**Chart** tab of the Edit view. On stage the same chart fills the screen
([Perform mode](perform.md)), and [Practice mode](practice.md) turns its
chords into notes to learn.

## Get the chords in

Any of these works:

- **Paste:** copy a song's chords and lyrics from a chord website (Ultimate
  Guitar and the like) or a document, then click **Paste chords** (or press
  **Ctrl+V** in the Chart tab). The site's extras (ads, tabs, menus) are
  cleaned out and each chord is put on the word it sat over. Chord sites
  often place a chord a letter or two into a word; it goes on the start of
  that word. Not happy? **Ctrl+Z** takes the whole paste back in one go.
- **Import file…** reads a chord sheet: *.txt*, *.cho*, *.chopro*,
  *.chordpro*, *.crd*, *.pro*, *.onsong*.
- **Type:** click **+ Click to type a new line** at the bottom and type the
  lyrics. Then add the chords as below.

## Each line is a row of cells

Each word of a line is a cell, with a **chord box** above it. **Click a
line** to open it: a thin bar shows over every word that has no chord yet,
so you can see where chords can go.

```
   G      ▁▁▁▁▁   ▁▁▁    ▁▁▁▁     D     ▁▁▁
   I      found    a     love    for    me
```

### Chords

- **Add one:** click the bar over a word, type the chord (*G*, *Am7*, *D/F#*,
  *C#m7*) and press **Enter**. **Tab** saves it and moves to the next word's
  box, so you can type a whole line of chords in a row.
- **Change one:** click it, type the new name, press **Enter**. Leave it
  empty to take it off.
- **Move one:** drag it anywhere in the chart. A blue mark shows where it
  will land before you let go: over a line of words, on the nearest word;
  over a row of chords, between the two chords there; on an empty line, which
  becomes a row of chords; on a section's title or below the last line, on a
  new row there. Drag near the top or bottom edge and the chart scrolls.
- **Right-click** a chord for **How to play it** (its
  [chord diagram](#how-to-play-a-chord)) and **Remove**. You can also drag it
  onto **Remove** at the top.
- **The chord palette** at the top holds the song's chords: drag one anywhere
  in the chart, the same way. Type a new chord in **Chord…** to drag that in.

### Rows of chords (intros, solos, turnarounds)

A part with no words, such as an intro or a solo, is a **row of chords**:
the chords in order, a bar line between each, one bar each.

- **Start one:** drag a chord onto the empty line under the section's
  title, onto the title itself, or below the last line.
- **Change the order:** drag a chord along the row; the others make room.
- **Add one at the end:** click **+** at the end of the row and type it.
- **Change or remove one:** click it to type a new name, or right-click it.
- **Make one longer or shorter:** right-click it, **Length**: half a bar,
  1, 2, 3 or 4 bars. The row is written with bar lines the way chord charts
  write it (`| Am |  | C G |` is Am for two bars, then C and G half a bar
  each), and Practice and the song's timeline play each chord for that long.
  A chord set longer than a bar shows its length on it.

Chords over words are not given a length: they share their section's bars,
each changing on a bar line (or on a beat when there are more chords than
bars).

### Words

- **Change a word:** double-click it, type, press **Enter** (Tab goes on to
  the next word). The chords stay on their words.
- **Type a whole line:** right-click the line and choose **Edit the line as
  text**. **Enter** saves it and starts a new line after the caret; **Up**
  and **Down** move between lines; **Backspace** at the start joins it to the
  line above; **Esc** leaves it as it was.
- **Add a line below:** right-click the line, **Add a line below**.
- **Delete a whole line:** right-click it, **Delete this line** (or **Delete
  this row of chords**): its words and chords go in one step. Quicker: the
  **✕** at the right end of a line when the mouse is over it.

Every change is one step for **Ctrl+Z** (undo) and **Ctrl+Shift+Z** (redo).

## Sections and the song's flow

Songs are split into sections: *Intro, Verse, Pre-Chorus, Chorus, Bridge,
Solo, Outro*.

- **+ Section** adds one at the end (pick a name from the list).
- **Double-click a section's title** to rename it, to any name (*Verse 2*,
  *Big chorus*, *Vamp out*). **Right-click it** to rename it or **Remove** it
  (its lines stay, joining the section above).
- **Right-click a note** in the chart (a grey line in italics, such as *Capo
  2*) to **Make it a section** or **Remove** it.
- **Click a title** to go to that section.

Under each title you see which instruments play in it and how many bars it
lasts.

The **Flow** bar above the chart says the order the song is really played in,
for example *Verse 1 → Pre-Chorus → Chorus → Verse 2 → Chorus ×3 → Outro*.
It starts as the chart's order. A chord sheet often writes the chorus once,
though the band plays it three times.

- **Click a part** to go to it in the chart.
- **Drag a part** along the bar to move it; a line shows where it will go.
- **Right-click a part** for **Play it once more**, **Move earlier** or
  **later** and **Take it out**.
- **Click or right-click an arrow** (→) between two parts to put a section
  in there.
- **+** adds a section of the chart at the end, and **Chart order** goes back.

The chart follows the flow: change the flow and its sections move in the
chart to the order they are first played (a section the flow leaves out goes
after them). Each is written once here; a chorus played three times stays
one chorus to edit. **Ctrl+Z** puts the flow and the chart back together.

Play runs the song along this flow, and in Perform the chart is shown in
this order, each section as many times as it is played: see
[Sections, tempo and backing tracks](sections-and-tempo.md).

Renaming a section (double-click its title) keeps it in the flow. A part
whose section is no longer in the chart (changed in the ChordPro text) shows
dimmed with a **?**: it is skipped, and goes at your next change to the flow.

## How to play a chord

Forgot a chord? **Right-click it → How to play it** here, **tap it** in
Perform, or **tap its name** in Practice. A keyboard shows a dot on each key
to press, ringed **blue** for the left hand and **gold** for the right, with
the notes by name (*Left hand: D#, Right hand: E G# B*).

The buttons under it show the chord's **inversions** (root position, 1st, 2nd,
and 3rd for a four-note chord). **Use this one for … in this song** keeps the
one you like (marked ✓): the diagram opens on it next time, and Practice plays
it when its right hand is set to **My inversions**.

## The chord you play

The display in the top bar (gold, next to the song's Play) names the chord
the keys you hold make, as a chart writes it: *C*, *Am7*, *Csus4*, *Bb9*,
and *D/F#* when another of its notes is in the bass. Let go and the last
chord stays, dimmed, until you play the next. One note, or two that are not
a 5th, is no chord: the last one stays. The same notes can be two chords
(*C E G A* is *C6* or *Am7*): the one whose root is in the bass is shown.
It reads your keyboard and the on-screen keys, whatever sound is playing.

## Edit as text (ChordPro)

**⋯ > Edit as text (ChordPro)** shows the chart as plain text, for those who
like to type it all. Chords go in [brackets] right before the word they
change on, and a line like *{comment: Chorus}* starts a section:

```
{comment: Verse}
[G]Amazing [G7]grace, how [C]sweet the [G]sound
```

Click **Done** to go back. With no song yet (a new setlist), Done makes the
first song from what you typed, named from its *{title: …}*. **Cancel**
goes back without saving. The text belongs to the song it was opened on:
if the song shown changes before Done (a pedal, a program change), Done
still saves it into its own song.
