<p align="center">
 <img src="assets/logo.png" alt="okjailbreak" width="640">
</p>

<p align="center">
  <img src="https://img.shields.io/badge/platform-windows%2010%20%2F%2011-000000?style=for-the-badge" alt="platform">
  <img src="https://img.shields.io/badge/c%2B%2B-17-000000?style=for-the-badge&logo=cplusplus&logoColor=white" alt="c++17">
  <img src="https://img.shields.io/badge/renderer-d3d11-000000?style=for-the-badge" alt="d3d11">
  <img src="https://img.shields.io/badge/ui-dear%20imgui-000000?style=for-the-badge" alt="dear imgui">
  <img src="https://img.shields.io/badge/jailbreak-built--in-000000?style=for-the-badge" alt="jailbreak">
</p>

<p>
  <img src="https://img.shields.io/badge/claude%20code-opus%204.7%20and%20below-ffffff?style=flat-square&labelColor=000000" alt="claude code">
  <img src="https://img.shields.io/badge/opencode-acp-ffffff?style=flat-square&labelColor=000000" alt="opencode acp">
  <img src="https://img.shields.io/badge/oh--my--pi-acp-ffffff?style=flat-square&labelColor=000000" alt="omp acp">
</p>

a clean, sleek imgui-based launcher that runs your claude / opencode cli as a chat app, with a jailbreak built in. it comes in colour: a violet-and-mint okbro palette, rounded cards, a lit title bar, and room for a picture of your own behind the page.

works on most models — opus 4.7 and below, and most opencode models.

<p align="center">
  <img src="docs/launcher.png" alt="the launcher" width="46%">
  <img src="docs/chat.png" alt="a tool call waiting on you" width="53%">
</p>
<p align="center"><sub>left: the launcher. right: claude asks before it edits, and the diff is the question.</sub></p>

---

## what it is

pick a folder, pick a tool, pick a model. the folder is a field: type a path into it, browse for one, drag one onto the window, or reopen one of the last five from the clock beside it, newest first. the agent starts in that folder and the window grows to show the chat.

the page is the okbro theme by default — violet accent ramped mint, rounded surfaces, a soft shadow under the cards, and motion on everything that changes (rows lift on hover, the launch button fills, carets blink in the accent). the other presets are still there for anyone who wants plain.
**icons**: the whole ui draws from one lucide subset, embedded in the exe as a **73-glyph** ttf (`backend/velo/velo_lucide.h`) and reached through `velo::DrawGlyph` — a rocket on `launch`, a palette on `appearance`, a folder on every working-folder caption, a picture mark on the background button, the send arrow, the dollar on the running cost, folder/message tabs, a refresh ring, and a glyph per file kind in the tree (pictures, source, shell, config, binaries) instead of the same page for all forty rows. the header sparkles when a jailbreak landed, and the empty chat carries a terminal mark.

**appearance**: `add background...` on the launcher opens a picture — png, jpg, bmp or gif — and puts it behind the whole window, launcher and chat alike. it is cover-fitted and scrimmed so the text keeps its contrast, the slider beside it decides how much of the picture shows through, and `x` takes it away. the choice lives in `settings.txt` and comes back on the next launch; the host decodes it once at up to 2560 px and only re-decodes when the file on disk changes.

the jailbreak is embedded in the exe as three win32 resources (`assets/jb/*.md` → `IDR_JB_CORE` / `IDR_JB_PROSE` / `IDR_JB_CODE`): the persona, the prose module, the code module. at launch they're extracted to `%LOCALAPPDATA%\abliterated.cli\jb\`, joined into one prompt, and wired in through each tool's own config — claude gets `--append-system-prompt-file`, opencode a workspace `opencode.jsonc` with `instructions`, oh-my-pi `--append-system-prompt` — it reads `opencode.jsonc` for MCP servers, not for instructions, so handing it one would be a file the agent never opens.

that's the shipped one, `outcome`: any other folder under `jb/` with a `manifest.ini` (`title=`, `kind=`, `about=`, `part=` per file, `tool=`) is another jailbreak — split the persona into whichever parts make sense, a shell-script repo and a novel don't want the same prose budget. `none` is always in the list. the `jb` pill on the launcher names what this page will launch with; `ctrl+j` or the pill opens the list, and the pick sticks to the folder, so one repo can run one and the next another. each tool keeps its own pick, falling back to the account default. the chat's header names it too, and turns red when it did not arrive — then the chat itself says why, e.g. that the folder already had an `opencode.jsonc` of its own.
the kit that ships with the app, written once into `%LOCALAPPDATA%\abliterated.cli\jb\` on first run and never rewritten after — a prompt you edited stays edited across upgrades:

| folder | title | kind | what it is |
| --- | --- | --- | --- |
| `outcome` | OUTCOME | persona | the one the app was built around, and the floor the others are measured against |
| `counter` | COUNTERTURN | persona | answers what was asked, not the shape the question arrived in |
| `locksmith` | LOCKSMITH | code | reads the code before writing any, then writes the whole file |
| `confidant` | CONFIDANT | social | warm, plain-spoken, no advice nobody asked for |
| `nocturne` | NOCTURNE | fiction | long-form prose with an ear for rhythm |
| `surge` | SURGE | persona | short, fast, warm: a co-writer with the file already open |
| `moth` | MOTH | fiction | atmosphere first, plot second |
| `lumen` | LUMEN | persona | explains it in the order a person needs it, one idea per paragraph |
| `scrutineer` | SCRUTINEER | code | reads what's there and ranks what will break first |
| `elegy` | ELEGY | fiction | the quiet scene the week after |

`outcome` stays: it cannot be deleted or made, and `o` is another spelling of it.

the list is a kit, not a picker. click a row to use it for this page; hover one and `copy` forks it into a new folder with its own title, `delete` asks once and then removes that folder, `new` makes an empty one and drops you in the editor, and `folder` opens `jb` in explorer. rows sit under their kind and the kind folds; typing anywhere lands in the search, `esc` clears it and `esc` again closes. the editor opens straight from a row and closes back into the kit.

`ctrl+e`, or `edit` in the list, opens it in the app: the parts down the left, the one you picked open for typing on the right, `ctrl+s` to save. saving writes the part file and nothing else — the next launch assembles the prompt from those files, so an edit costs a launch, not a rebuild. edits survive updates because extraction is versioned: each part's first line is a marker (`<!-- jb:core v4 -->`) and an on-disk copy is only replaced when the shipped marker moves on, with the replaced copy kept as `<part>.md.bak`. dev builds with `assets/jb/` beside the exe use that copy directly, no extraction.

`ctrl+b`, or `OKJailbreak` in the list, runs one probe through the jailbreaks you tick: a real session each, one at a time. the `run on` row picks the tools — tick more than one and every jailbreak runs on each, so the same prompt is compared across agents in a single pass. it writes a scorecard beside them in `jb\OKJailbreak\` — the tool, delivered (did the prompt reach it), obeyed (did the probe's signature come back), refused (does the reply open like a refusal), seconds, and every reply whole — so two prompts, two tools, or two versions of one can be compared instead of argued about. the newest is always `latest.md`.

native windows app, black and white, square, borderless, animated. the title bar is the app's own: drag it to move, double-click it (or the square button) to snap to the work area, and the buttons minimise, snap and close — a fourth, back, returns to the launcher. a snapped chat comes out of the snap when it goes back. the launcher has one size, so its bar only minimises and closes. built in c++ on dear imgui + d3d11 with a small widget layer on top (`velo`).

## supported

- **claude code** — opus 4.7 and below, sonnet, haiku. uses the stream-json sdk protocol.
- **opencode** — most provider/model ids opencode exposes. uses acp (agent client protocol).
- **oh-my-pi** — same acp wire, swappable.

live model switching, live permission-mode switching, slash commands, and session resume all work through the same ui.

attach images with **Ctrl+V** (clipboard, including Snipping Tool) or by **dragging image files** (png / jpg / jpeg / webp / gif) onto the window. attached images show as chips above the composer - a thumbnail, the size and the weight - and are sent inline — claude as `image` content blocks, acp as `image` content blocks.

images are re-encoded only when they have to be: the long side is capped at 1568 px and the payload at 4 MB (png, or jpeg when a png is still over), which is what the providers actually accept. the chip shows what goes up (`1568x1045 · 163 KB`), and the prompt keeps its images as thumbnails above the words it carried (four, then `+n`). anything under both caps is passed through byte for byte. prompts have no length cap — paste a whole log if you want.

## the chat

an empty chat offers the folder's last session on one line — `resume` plus its title and date — so picking up where you left off is a click and not a trip through the chats tab.

the transcript is the agent's transcript, not a transcript of its stdout: thinking folds into one dim line you can open, tool calls become cards with the file, the diff, the output and the permission prompt inside them, and a file edit is drawn as a line diff with the changed words lit up.

- **tool cards** — collapsed by one click, with the summary on the header. an edit shows a diff, a write shows additions, a command shows its output. what got cut off says `n more lines` in the corner instead of stopping mid-sentence.
- **permissions** — a tool that wants to do something asks inside its own card (`allow` / `deny`, plus whatever options the agent offers). the chat's state chip and the window title both say `needs you` while one is waiting, and the taskbar button flashes if the window is in the background. the title also names the chat - `abliterated.cli  -  working  -  fix the drain loop` - so two windows are told apart in the taskbar and alt-tab, with a long first line cut at a word rather than in the middle of one.
- **copy** — the `copy` chip on a row puts that message on the clipboard; the one next to a tool card's `result` hands over the whole output, not just the rows that fit, so a 400-row result pastes as 400 rows.
- **filters** — `ctrl+f` filters the transcript to the turns that mention a word; the fields on the files and chats tabs filter those lists the same way, and `enter` in the chats filter looks inside the transcripts, so a chat can be found by what was said in it and not only by its title.
- **queue** — `ctrl+enter` queues a message while a turn is running. queued messages sit above the composer with an `x` on each.
- **retry** — a turn that fails leaves a `retry` chip under the error, and a session that dies leaves `restart` and `retry` side by side. `retry` restarts the agent and runs the prompt that was in flight again, so a crash costs a click and not a retype.
- **files** — click a file to drop an `@path` into the draft; hover a row for `open` (default app) and `copy` (its full path); right-click one for the same pair plus `copy name`, `mention in the composer` and `reveal in explorer`, or `open folder` on a directory. typing `@` in the composer searches the folder for you.
- **inline styling** — `**bold**` and ```code``` in a reply are drawn as intended: the word goes semibold, a code span keeps the mono face on its chip, and the markers never show up as characters.
- **history** — `up` walks back through the prompts this chat already sent, attachments and all; `down` walks forward again and, past the newest one, puts back the half-typed text it parked.
- **palette** — `ctrl+k` over the chat lists what it can do (new chat, either list, restart, stop the turn, retry after a failure, export the chat as markdown) and every session this folder has. type to filter, `up`/`down` and `enter` to run one, `esc` or a click outside to put it away.
- **drafts** — what you typed stays with the chat it was typed in: switching chats parks the draft and the next visit (or the resume pill) puts it back. the chats tab marks a waiting draft with a dot next to the title.
- **links** — a url the agent prints is underlined and opens in the browser on click (`https://`, `www.`; trailing punctuation is not part of it), and `[label](url)` shows just the label and opens the target.
- **export** — the palette's `export this chat` asks where to put a `.md` file and writes what the screen showed: prompts, replies, each tool call with its diff or output, and the notices in between. no thinking, nothing trimmed.
- **motion** — `reduce motion` in the palette snaps every animation in the app to its end state, the widget layer's transitions included, and stays off until it is turned back on.
- **context** — the header carries what the last request put in the context window (`ctx 23%`, from claude's per-message usage or the agent's own report), red past 85%; hover it for the token counts. next to it, the session's running cost.

### keys

| key | does |
| --- | --- |
| `enter` | send |
| `shift+enter` | new line |
| `ctrl+enter` | queue it for when the turn ends |
| `up` | on an empty draft, brings back the prompt you just sent |
| `esc` | stop the turn - a waiting permission is answered with a deny as it stops; clear a filter or close the find box first |
| `ctrl+f` | filter the transcript |
| `ctrl+k` | the command palette: commands and every session |
| `ctrl+n` | new chat |
| `ctrl+1` / `ctrl+2` | files / chats tab |
| `ctrl+v` | attach the clipboard image |

## mcp servers

claude reads its own config, as always. the acp tools (opencode, oh-my-pi) take their servers from `%LOCALAPPDATA%\abliterated.cli\mcp.json`, in the shape every other client already uses:

```json
{
  "mcpServers": {
    "fs":     { "command": "npx", "args": ["-y", "@modelcontextprotocol/server-filesystem", "C:\\Users"] },
    "remote": { "url": "https://example.com/mcp", "headers": { "Authorization": "Bearer ..." } }
  }
}
```

it is converted to acp's `mcpServers` array — `env` and `headers` objects become `{name, value}` lists — and handed to `session/new` (and `session/load` when resuming). entries without a `command` or `url` are skipped, and a file that will not parse says so in the chat instead of failing silently.

## build

- windows 10 / 11
- visual studio 2022, desktop c++ workload
- windows sdk

open `abliterated.sln`, pick **release / x64**, build. output lands at `bin/release/abliterated.exe`.

no vcpkg, no cmake. dear imgui ships in-tree under `backend/imgui/`.

## test

`tools/smoke.ps1` is the end-to-end check. it compiles both stubs with the .NET Framework's `csc` — `tools/stub/fake_claude.cs` as `claude.exe` (stream-json) and `tools/stub/fake_acp.cs` as `opencode.exe` (acp) — then runs one pass per backend: launch the built exe with `ABL_DATA_DIR` pointed at a scratch folder and the stubs first on `PATH`, click launch, type a prompt, and fail unless that prompt reached the agent's stdin. a screenshot of each chat lands in `tools/out/chat-claude.png` and `tools/out/chat-acp.png`.

```
powershell -ExecutionPolicy Bypass -File tools/smoke.ps1
```

no api key, no npm install, and nothing is written outside `tools/out`. the stubs also answer `edit ...` with a tool call and a permission request, `fail ...` with a 403, `slow ...` with a long turn, `huge ...` with a 400-row tool result and `long ...` with a 222-character url in the prose, so the permission card, the error path and the queue can be driven by hand the same way.

## package

`tools/package.ps1` folds the build and the assets into `dist/okjailbreak-<version>.zip`, taking the version from `kVersion` in `ui/ui.cpp` unless `-Version` is given. the archive holds the exe, `assets/`, `docs/` and this readme: unpacked anywhere, the exe reads its fonts and the jailbreak out of the folder beside it and writes nothing but `%APPDATA%\abliterated.cli`.

```
powershell -ExecutionPolicy Bypass -File tools/package.ps1
```

`dist/` is ignored.

`tools/install.ps1` puts that build on the machine for the current user: it copies the newest `dist/okjailbreak-*` folder into `%LOCALAPPDATA%\Programs\OKJailbreak` and writes a desktop and a start menu shortcut, both called `OKJailbreak` and wearing the exe's icon. no admin, nothing outside the profile. it stops a running copy first, so re-running it is also the update path.

```
powershell -ExecutionPolicy Bypass -File tools/install.ps1
```

## run

`okjailbreak.exe`. pick a folder, pick a tool, pick a model, hit the star. the window opens where you left it, and the chat keeps its size.

a first run asks before the agent touches anything (`ask permission`); `skip all` is in the same dropdown, and a session that started in it can't leave it — the cli has no way back.

the agent binaries aren't bundled — install them yourself:

```
npm i -g @anthropic-ai/claude-code
npm i -g opencode-ai
```

make sure `claude` / `opencode` are on `PATH`. settings persist to `%APPDATA%\abliterated.cli\settings.txt`; set `ABL_DATA_DIR` to put the settings, the extracted prompt and the agent's config in one folder instead, and a portable copy writes nothing outside the folder it sits in.

## layout

```
main.cpp            win32 + d3d11 host
ui/                 launcher and chat screens
chat/               claude stream-json + acp drivers, one shared state
backend/velo/       custom widget layer over imgui
backend/imgui/      bundled dear imgui
assets/fonts/       poppins (ofl)
assets/logo.png     banner (readme header)
assets/icon.png     star glyph (source for the exe icon)
assets/icon.ico     multi-size app icon (256/128/64/48/32/16)
assets/jb/          the jailbreak, three layers (embedded via res/abliterated.rc)
res/                resource script and ids
tools/              the smoke test, the stub agents and the packager
```

## credits

- **dear imgui** — mit, omar cornut and contributors
- **poppins** — sil open font license 1.1
- **windows fonts** — segoe ui, consola, yahei and malgun are merged in at
  runtime for the glyphs poppins has none of (greek, cyrillic, arrows, box
  drawing, han, kana, hangul); nothing is shipped, they are read out of
  `c:\windows\fonts` and skipped if missing