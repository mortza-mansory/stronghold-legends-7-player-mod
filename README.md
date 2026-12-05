# Stronghold Legends — 7-player Skirmish mod + map tool

This build extends the working 6-player F1 mod to **7 castles: you + 6 AI**.
It also includes a Go map analyzer/customizer for making 5-, 6-, and
7-player versions of editor maps.

The runtime mod does not modify the game executable or the installed game
folder. Closing the game removes the injected DLL and its patch.

## Included files

| File | Purpose |
|---|---|
| `shl6.dll` | 32-bit injected mod with the F1 graphical popup, now up to 7 players |
| `inject.exe` | Go injector; finds `StrongholdLegends.exe` and loads `shl6.dll` |
| `maptool.exe` | Go map analyzer/customizer |
| `run.bat` | Injects the mod |
| `maptool.bat` | Opens the interactive map tool |
| `maps/qw_5.slm` | Your qw map customized to 5 starts |
| `maps/qw_6.slm` | Your qw map customized to 6 starts |
| `maps/qw_7.slm` | Your qw map customized to 7 starts |
| `source/` | Go injector/map-tool source and the C DLL source |
| `build.bat` | Rebuilds the Go tools and DLL |

## Test 7 players

1. Copy `maps\qw_7.slm` into `Documents\Stronghold Legends\Maps`.
   - Do not overwrite the original `qw.slm`.
2. Start Stronghold Legends and stay at the main menu.
3. Alt-tab to Windows and run `run.bat`.
   - Expected: `LoadLibraryA returned 0x... - injection OK`.
4. Return to the game. Open **Skirmish** and select **qw_7**.
5. Leave the lobby with only yourself.
6. Press **F1**.
7. Set **Total players** to **7 players**.
   - The default AI legend IDs are six different valid IDs:
     `1, 2, 3, 4, 6, 7`.
   - Only ID 1 is confirmed by name as Arthur; the others are labelled
     generically because their exact ID-to-name mapping was not proven.
8. Leave **Also apply these choices when Start is clicked** checked.
9. Click **Fill lobby now**. The status should report 7 players.
10. Close the popup with F1 or **Close (F1)**, then click the game's **Start**.

Expected result: the match loads with seven occupied castles — you plus six AI.

If it crashes or does not load, close the game completely, preserve
`shl6.log`, and do not retry in the same process. As a diagnostic second run,
use a fresh game process and set every AI legend to Arthur. That separates a
seat-7/world problem from a problem with one of the distinct legend IDs.

For 5 or 6 players, copy and select `qw_5` or `qw_6`, then choose the same
total in the F1 popup. The map total and popup total must match.

## Map tool

Create the map in the editor first, including its border/estate layout, and
save it. Then analyze or customize a copy with the tool. The tool never
overwrites its input map.

### Interactive mode

Run:

```bat
maptool.bat
```

Enter the saved `.slm` path. The tool analyzes it, asks for the target player
count and output path, and can automatically choose the best-spaced extra
estate markers.

### Analyze a map

```bat
maptool.exe analyze "C:\path\to\map.slm"
```

The analysis shows:

- header `maxplayers`
- map size
- the three zlib streams and their hashes
- every non-empty EstateMarker, its coordinates and tag
- player starts
- candidate estate markers ranked by distance from existing starts
- border margins
- warnings for candidates that are probably part of an existing estate
- whether enough markers exist for 7 players

Marker tags used by the tool:

- `0` = other/estate marker
- `1` = capturable marker
- `2` = player start
- `3` = sentinel/end marker

### Customize automatically

```bat
maptool.exe customize -players 7 -in "C:\path\to\map.slm" -out "C:\path\to\map_7.slm"
```

Automatic mode repeatedly chooses the candidate marker with the greatest
minimum distance from the existing and already chosen starts. For your
original qw map it chooses:

- 5 players: marker 1 at `(6,108)`
- 6 players: markers 1 and 3 at `(6,108)`, `(10,59)`
- 7 players: markers 1, 3, and 4 at `(6,108)`, `(10,59)`, `(42,36)`

Markers 2 and 5 are deliberately avoided by automatic selection because they
are only 4.5 and 13.3 units from existing starts and may belong to those
estates.

### Customize with exact markers

```bat
maptool.exe customize -players 7 -in "C:\path\to\map.slm" -out "C:\path\to\map_7.slm" -add 1,3,4
```

The tool changes only:

- header `maxplayers`
- the selected EstateMarker tags to player-start tag `2`
- stream 0's zlib compression

Streams 1 and 2 remain byte-identical. Before writing, the tool reparses its
own output and verifies the start count, `maxplayers`, and unchanged streams.

The tool does not remove player starts. To make a lower-player version, start
from the original editor map rather than from an already customized higher
player map.

## About translating the project to Go

The injector and the complete map tool are now pure Go.

The injected DLL remains C for a technical reason: it runs inside the game,
patches an exact 5-byte call, uses naked assembly thunks for the game's
`__thiscall` functions, subclasses the game window, and fills seats on the
game thread. A Go `c-shared` DLL would still need cgo/C for those parts and
would load the Go runtime into the game, adding risk without removing the C
core. The safe architecture is:

- Go outside the game: injector + map analyzer/customizer
- Small C DLL inside the game: F1 popup + seat filling + Start hook

## Rebuilding

Requirements:

- Go
- A MinGW/TDM GCC that can build 32-bit Windows binaries

Run `build.bat`. It builds:

- `inject.exe` as Windows/386 Go
- `maptool.exe` as Windows/386 Go
- `shl6.dll` as a 32-bit Windows DLL
# Stronghold Legends — Breaking the Four-Castle Rule

> I was bored of always playing with four castles.
>
> So I decided to find out whether Stronghold Legends could be pushed past
> its own Skirmish rules.
>
> This project is the result.

This is an offline runtime mod and map tool for **Stronghold Legends Custom
Skirmish**. It adds an **F1 graphical menu** for choosing up to seven total
players, fills the extra AI seats before the match starts, and includes a
tool for converting editor maps into 5-, 6-, and 7-player versions.

The 6-player build is working in game. The first release also contains the
7-player build — you plus six AI — and ready-made 5-, 6-, and 7-player
versions of my `qw` map.

---

## Why I built it

Custom Skirmish always stopped at four castles: me and three AI opponents.

That limitation shaped everything:

- maps were designed around only four player starts;
- matches had less variety;
- I could never put all six AI legends into the same battle;
- bigger, more chaotic wars were impossible even when a map had enough
  estates and space for more castles.

At some point I stopped asking, “How do I play better inside this limit?”
and started asking a different question:

**What actually enforces the limit — the map, the lobby, the session, or the
game engine itself?**

That question gave birth to this project.

I did not want to damage the installed game or permanently edit its files.
The goal was an offline mod that could be injected at runtime, tested, and
removed simply by closing the game. Original maps would stay untouched;
customized maps would always be copies.

---

## Chapter 1: The map was not the real wall

My first suspect was the map.

My original `qw.slm` was a four-player map. Inside it, I found:

- a header value named `maxplayers`, set to `4`;
- an `EstateMarkers` block containing the map's estate and player-start
  markers;
- four markers tagged as player starts;
- other estate markers that could potentially become starts.

I made a copy, changed `maxplayers` to `6`, and converted two extra estate
markers into player starts.

Then something exciting happened: **six castles/seats appeared**.

For a moment it looked solved.

It was not.

The Skirmish opponent list still stopped at four. The map could describe six
starts, but the lobby would not let me create six players. Worse, if I left
only myself in the lobby, the game's **Start** button stayed disabled, so I
could not simply start first and add the missing AI later.

That was the first important discovery:

> The map was only one layer of the limit. The real fight was inside the
> lobby and session logic.

---

## Chapter 2: The first hook crashed

The next idea was a runtime hook.

When the player clicks Start, the game calls a function that counts how many
players are in the session. I patched that call so my DLL could add seats 5
and 6 before returning the new count.

Injection worked.

Then I clicked Start and the game crashed.

The log told an interesting story:

- before Start, the session contained four players;
- the hook attempted to add seats 5 and 6;
- after the attempt, the count was still four.

There were actually two separate problems.

First, my hook mechanics were wrong: the original five-byte `CALL`
instruction had been replaced with a `JMP`, while the hook returned with
`RET`. A return needs a matching call. The patch had to remain a `CALL`.

Second, fixing the crash mechanics still would not explain why the player
count refused to rise. Something else was rejecting the extra seats.

That crash was useful. It proved guessing was not enough.

---

## Chapter 3: Stop guessing, watch the game do it

Instead of making another blind attempt, I used a diagnostic build to watch
the live session while adding computer opponents normally:

```text
1 player -> 2 players -> 3 players -> 4 players
```

Comparing the session before and after adding the fourth player showed
exactly what the game changed:

- which legend occupied the seat;
- which colour belonged to the seat;
- which seat owned that colour;
- whether the colour was controlled by AI;
- the inline UTF-16 name record.

Only a small set of session fields changed.

The investigation also exposed the hidden cap: the game's normal
Add-Computer path ended in a protected routine that rejected seats above
four and reset them back to empty. Calling the game's own routine could
therefore never create seat 5 or 6.

So the mod stopped asking that routine for permission.

Instead, it writes the same session fields directly, in the same shape the
game itself uses for seats 2–4.

That was the turning point.

---

## Chapter 4: The F1 menu

There was still the lobby problem.

A Start-only hook was not enough because Start is disabled when the lobby
contains only the human player. I wanted an explicit menu — press a key,
choose the battle, add the legends, then start.

So the mod gained a graphical **F1 popup**:

- choose **2–7 total players**;
- choose a legend ID for every AI seat;
- click **Fill lobby now** to write the seats immediately;
- optionally reapply the choices when Start is clicked, in case the lobby
  resets anything;
- close the popup and use the game's normal Start button.

The fill runs on the game thread through the game window, rather than racing
the game from the popup thread. It validates the lobby first, refuses to
overwrite another human, never removes players, assigns colours, writes the
name records, and only marks a seat occupied after its supporting fields are
ready.

---

## Chapter 5: “JUST WORKING!”

Then came the test that mattered.

I opened the six-start map, left only myself in the lobby, pressed **F1**,
filled the lobby to six players, closed the popup, and clicked Start.

It worked.

After the map experiments, the crash, the protected routine, the disabled
Start button, and all the session-memory detective work, Stronghold Legends
accepted a battle beyond its normal four-castle Skirmish limit.

That moment is why this repository exists.

---

## Chapter 6: Seven castles and a map tool

Once six worked, the next question was obvious:

> There are six different AI legends. Why not me plus all six of them?

That means **seven castles**.

The F1 menu was extended to seven total players, with six different default
AI legend IDs:

```text
1, 2, 3, 4, 6, 7
```

Only ID `1` is confirmed by name as Arthur from the live session snapshot, so
the other IDs are labelled generically instead of guessing their names.

The map also needed a seventh start. For `qw`, the best extra estate marker
was marker 4 at `(42,36)`. Two other markers were rejected because they were
too close to existing starts and probably belonged to those estates.

That led to the second half of the project: a **map analyzer/customizer**.

Instead of manually disassembling every new map, the tool can now:

- read the map header and `maxplayers`;
- verify the three zlib streams;
- locate the `EstateMarkers` block;
- list player starts and candidate estate markers;
- measure candidate spacing and border margins;
- warn about markers that are probably part of an existing estate;
- automatically choose the best-spaced extra starts;
- create a 5-, 6-, or 7-player copy without overwriting the original;
- reparse and verify its own output before finishing.

The first release includes ready-made `qw_5.slm`, `qw_6.slm`, and
`qw_7.slm` maps. The generated `qw_6.slm` is byte-identical to the earlier
working `qw_copy.slm`, which was a satisfying check that the tool had learned
the manual conversion correctly.

Seven active castles are the next in-game proof. The package is structurally
verified, but I am not going to pretend a compile or a session count is the
same thing as seeing all seven castles alive in a match.

---

## What I expected vs. what actually happened

| What I expected | What I experienced |
|---|---|
| The map's `maxplayers=4` was probably the whole limit. | Changing the map exposed six starts, but the lobby still capped the match at four. |
| A Start hook alone would be enough. | Start is disabled with only the human in the lobby, so the seats had to be filled before Start through the F1 menu. |
| The game's Add-Computer routine could add seats 5 and 6. | A protected routine rejected seats above four and reset them to empty. |
| The first crash meant the whole idea was impossible. | Part of the crash was my own `JMP`/`RET` hook mistake; the rest exposed the hidden seat cap. |
| The session and world creation were probably hard-coded for four players. | The session had room for more, and the game accepted the working six-player battle. |
| Extra AI would fail because of colours, names, or missing presets. | Writing the same legend, colour, AI-control, and name fields used by the game worked for six players. |
| Every future map would need manual disassembly. | The map tool now analyzes estate markers and customizes copies automatically. |
| The whole project could simply become Go. | The injector and map tool are Go, but the injected DLL remains C because it needs exact patching and naked `__thiscall` assembly thunks inside the game. |

The biggest surprise was not that the game resisted. It was **where** it
resisted. The map and engine were more flexible than expected; the lobby,
Start state, and protected Add-Computer routine were the real gatekeepers.

---

## What the project does now

- Adds an **F1 graphical menu** inside Stronghold Legends.
- Supports **2–7 total players** in the menu.
- Fills AI seats before Start.
- Can reapply the selected seats when Start is clicked.
- Includes ready-made **5-, 6-, and 7-player** versions of the `qw` map.
- Includes a Go **map analyzer/customizer** for other editor maps.
- Includes a Go injector.
- Keeps original maps untouched; customization always writes a new file.
- Does not modify the installed game folder or executable.
- Disappears when the game closes because the patch exists only in memory.

---

## How to play

### Seven players

1. Copy `maps\qw_7.slm` into `Documents\Stronghold Legends\Maps`.
   - Do not overwrite the original `qw.slm`.
2. Start Stronghold Legends and stay at the main menu.
3. Alt-tab to Windows and run `run.bat`.
   - Expected: `LoadLibraryA returned 0x... - injection OK`.
4. Return to the game, open **Skirmish**, and select **qw_7**.
5. Leave only yourself in the lobby.
6. Press **F1**.
7. Choose **7 players**.
8. Leave **Also apply these choices when Start is clicked** checked.
9. Click **Fill lobby now**.
10. Close the popup with F1 or **Close (F1)**.
11. Click the game's **Start** button.

### Five or six players

Copy and select `qw_5` or `qw_6`, then choose the same total in the F1 menu.
The map total and popup total must match.

If a test crashes or does not load, close the game completely and preserve
`shl6.log`. Do not retry in the same process; the session may already contain
the added seats.

---

## Making your own 5-, 6-, or 7-player map

Create the map in the editor first, including its border and estate layout,
then save it. The tool works on a copy and never overwrites the input map.

### Interactive mode

```bat
maptool.bat
```

Enter the saved `.slm` path, choose the target player count, and let the tool
analyze the estate markers and select the best-spaced extra starts.

### Analyze a map

```bat
maptool.exe analyze "C:\path\to\map.slm"
```

### Customize automatically

```bat
maptool.exe customize -players 7 -in "C:\path\to\map.slm" -out "C:\path\to\map_7.slm"
```

### Customize with exact markers

```bat
maptool.exe customize -players 7 -in "C:\path\to\map.slm" -out "C:\path\to\map_7.slm" -add 1,3,4
```

For the original `qw` map, automatic selection chooses:

- 5 players: marker 1 at `(6,108)`;
- 6 players: markers 1 and 3 at `(6,108)` and `(10,59)`;
- 7 players: markers 1, 3, and 4 at `(6,108)`, `(10,59)`, and `(42,36)`.

The tool changes only the header `maxplayers`, the selected marker tags, and
stream 0's compression. Streams 1 and 2 remain byte-identical.

---

## How it works

The project is deliberately split into two parts:

- **Go outside the game:** injector and map analyzer/customizer.
- **Small C DLL inside the game:** F1 popup, lobby filling, game-window
  subclassing, and the Start hook.

The DLL verifies the expected executable base and the exact bytes at the
patch site before changing anything. If they do not match, it refuses to
patch. The original player-count `CALL` is replaced with another `CALL` to
the hook, so returning from the hook resumes at the correct instruction.

When filling a seat, the mod writes the legend, colour ownership, AI-control
flag, enabled state, and name record before finally marking the seat
occupied. That keeps the player count from increasing before the seat is
internally consistent.

---

## Included files

| File | Purpose |
|---|---|
| `shl6.dll` | 32-bit injected mod with the F1 graphical popup |
| `inject.exe` | Go injector |
| `maptool.exe` | Go map analyzer/customizer |
| `run.bat` | Injects the mod |
| `maptool.bat` | Opens the interactive map tool |
| `maps/qw_5.slm` | `qw` customized to 5 starts |
| `maps/qw_6.slm` | `qw` customized to 6 starts |
| `maps/qw_7.slm` | `qw` customized to 7 starts |
| `source/` | Go and C source |
| `build.bat` | Rebuilds the tools and DLL |
| `RELEASE_NOTES.md` | First-release notes |

---

## Status and limits

- **6 players:** working in game.
- **7 players:** packaged and structurally verified; awaiting final in-game
  confirmation of seven active castles.
- Offline Custom Skirmish only.
- The map and F1 total must match.
- The mod never removes players. To reduce the total after filling a lobby,
  recreate the lobby or restart the game.
- Legend ID 1 is confirmed as Arthur; other valid IDs are labelled
  generically until their exact names are proven.
- If exclusive fullscreen hides the popup, use windowed or borderless mode.

---

## Rebuilding

Requirements:

- Go
- MinGW/TDM GCC with 32-bit Windows support

Run:

```bat
build.bat
```

It builds the Windows/386 Go injector, the Windows/386 Go map tool, and the
32-bit injected DLL.

---

## Final word

This started because four castles had become boring.

It became a map-format investigation, a crash investigation, a session-memory
investigation, a graphical lobby menu, and finally a map tool.

The rule said four.

The game, once understood, could do more.
