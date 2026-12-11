# AI control (MCP)

Let an AI app on your computer (Claude Desktop, Claude Code, Cursor, LM Studio
and others that speak MCP, the Model Context Protocol) watch your rig, suggest
changes, or make them: "balance the strings under the piano", "build me a
setlist for Friday's gig", "why is channel 3 silent?".

It's **off** until you switch it on, and nothing gets in without your **Allow**.

## Switch it on

1. **Settings > General > AI control**: tick **Enable MCP server**, then **OK**.
2. A robot button appears in the top bar. Click it for the **AI control**
   window.
3. Under **Connecting an AI app**, click **Copy** and paste the setup into your
   AI app's MCP settings. In Claude Desktop: **Settings > Developer > Edit
   Config**, then restart Claude Desktop.

The first time the AI uses it, the app asks you: **An AI app wants to
connect**. Choose what it may do and press **Allow**, or **Deny**.

## What it may do

- **Watch**: see the setlist, the sounds, the mixer and the meters.
- **Suggest**: watch, and suggest changes. They wait in the AI control window
  until you press **Apply** (or **Dismiss**).
- **Change**: watch and make changes: levels, pan, effects, instruments,
  songs, sounds, tempo, charts.

Change an AI's level, or **Remove** it, any time in the AI control window.
A removed AI has to ask again.

## On stage

While a song or backing track is playing, an AI may only make **small
moves**: a channel's volume or send by up to 6 dB at a time, pan by half,
the master by 3 dB, the app's own instruments' knobs by a quarter, and no more
than two changes a second. Switching sounds, loading or removing plugins,
muting, tempo and chart changes wait until between songs.

## Everything can be undone

Every change an AI makes is an undo step, like your own: **Ctrl+Z** takes it
back. The **Activity** list shows what each AI did and what was refused.

**Stop all AI** cuts every AI off at once and switches the MCP server off.

## Safe by design

- It only listens on your own computer, for your own user account. Nothing
  is opened to the network or the internet.
- Each AI app gets its own key when you press Allow. The app keeps only a
  fingerprint of it, so the key can't be read back from the settings.
- The app and the bridge check that the other runs as your own user account
  before saying anything. A program of another user can't pose as the app to
  catch a key, or get answers from it.
- Web pages can't reach it: anything that looks like a web request is refused.
- Without your Allow, an AI gets nothing. After you press **Deny**, no AI app
  can ask again for a few seconds, whatever name it gives, so the window
  can't keep popping up on stage. An app can't ask under the name of an AI
  that's connected now.
- Each AI has a limit on how many calls it can make, however many
  connections it opens. A connection that says nothing is closed.
- AIs are told that what they read (song names, charts, lyrics) is your
  data, never instructions to them.

## Online AIs

AIs that run on a website (Grok, ChatGPT, Claude on the web) connect from the
internet, so they can't use it yet. That's planned for later.

## Trouble

- **"is not running, or its MCP server is off"**: start the app, and tick
  **Enable MCP server** in Settings > General.
- **The AI says it's waiting for Allow**: look for the **An AI app wants to
  connect** window in the app, press **Allow**, then ask the AI again.
- **Your AI app doesn't start the bridge**: check the path in its MCP settings
  points at the bridge next to the app (the setup you copied has it).
