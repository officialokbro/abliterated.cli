//
// A coding-agent session shown as a chat. Two protocols feed one chat model:
//
//   Claude    `claude -p --output-format stream-json --verbose
//              --include-partial-messages --permission-prompt-tool stdio
//              --permission-mode p --input-format stream-json --model m
//              [--append-system-prompt-file f] [--resume id]`
//             Claude Code's SDK protocol (stream-json + control requests).
//             The initialize reply carries the slash commands; set_model and
//             set_permission_mode switch live. Checked against Claude Code 2.1.321.
//             The launcher's "Skip all" swaps the prompt tool for
//             --dangerously-skip-permissions; the CLI cannot leave bypass
//             afterwards, which is why that one is settled at launch.
//
//   ACP       `opencode acp` / `omp acp` — Agent Client Protocol: JSON-RPC 2.0,
//             one object per line on stdio. initialize -> session/new (or
//             session/load to resume, which replays the history as updates) ->
//             session/prompt, with session/update notifications and
//             session/request_permission. Model and mode go through
//             session/set_config_option; session/list gives past sessions.
//             Checked against OpenCode 2.0.32. oh-my-pi speaks the same protocol.
//
// Threading: reader threads only queue raw lines. Parsing and every change to
// State happen on the UI thread in Pump(), so the UI reads State without locks.

#pragma once
#include <string>
#include <vector>

namespace chat
{
    enum class Backend { Claude, OpenCode, Omp };
    enum class Perm { None, Pending, Allowed, Denied };

    // One choice on a permission request. `kind` is ACP's: allow_once,
    // allow_always, reject_once, reject_always.
    struct PermOption { std::string id, name, kind; };

    // An entry in a model or mode list: the id the agent wants, and its label.
    struct Choice { std::string value, name; };

    // A slash command the agent accepts, as it advertised it.
    struct Command { std::string name, desc, hint; };

    // A past session in the working folder.
    struct SessionInfo { std::string id, title, when; long long sortKey = 0; };

    // A past session whose messages mention a word, found by reading the
    // folder's transcripts. `snippet` is the first place it was said.
    struct TextHit { std::string id, snippet; int count = 0; };

    struct Block
    {
        enum Kind { Text, Tool, Thinking };
        Kind kind = Text;
        std::string text;
        // Tool
        std::string toolId, toolName, summary, detail, result;
        // Rows the 3000-character cap on `result` dropped, so the card can
        // count the whole cut and not just the rows it kept.
        int cutLines = 0;
        // What the cap dropped, when the tool printed more than the card
        // shows: the copy chip hands over all of it, not the visible rows.
        // Empty when `result` is already the whole thing.
        std::string full;
        // A file change the tool made: the card draws this as a diff, so an
        // edit reads as red and green lines instead of a wall of JSON.
        std::string diffOld, diffNew;
        bool done = false, error = false;
        // Permission request attached to this tool call, if any.
        Perm perm = Perm::None;
        std::string permId, permText;
        std::vector<PermOption> permOptions;
        // Bookkeeping for matching stream events.
        std::string msgId;
        int index = -1;
        bool expanded = false;
    };

    // An image (or other media) riding alongside a user text message. Raw PNG
    // bytes; session.cpp base64-encodes them into the right content block for
    // each protocol. The UI uploads a thumbnail the first time it draws the
    // attachment (see tex/texW/texH below) and keeps it for the session.
    struct Attachment
    {
        std::vector<unsigned char> bytes;
        std::string mime;              // "image/png", "image/jpeg", ...
        int w = 0, h = 0;              // pixels, for the composer's chip
        // UI only: the thumbnail the host decoded, made the first time the
        // chip or the prompt block is drawn. The drivers never read this.
        void* tex = nullptr;
        int texW = 0, texH = 0;
    };

    struct Message
    {
        enum Role { User, Assistant, Notice };
        Role role = Notice;
        std::string text;              // User / Notice
        std::vector<Block> blocks;     // Assistant
        std::vector<Attachment> attachments;  // User
        std::string id;                // ACP message id (history replay)
        bool error = false;
        float appear = 0.0f;           // UI animation state
    };

    // One jailbreak: the shipped prompt is the root of the app's jb folder,
    // and every subfolder there with a manifest.ini is another one. "none" is
    // the empty choice — the agent as it ships.
    struct JbInfo
    {
        std::string name;      // folder name, and what settings store
        std::string title;     // what the picker shows
        std::string about;     // one line under it
        std::string kind; // persona | code | fiction | social, from the manifest
        std::string folder;    // UTF-8; empty for "none"
        int parts = 0;         // files it names
        std::vector<std::string> files;  // their names, in prompt order
        bool ok = false;       // every one of them is readable
        bool tools[3] = { true, true, true };  // claude, opencode, oh-my-pi
    };

    struct State
    {
        Backend backend = Backend::Claude;
        std::vector<Message> msgs;
        bool running = false;          // process alive
        bool ready = false;            // accepting messages
        bool busy = false;             // a turn is in flight
        bool thinking = false;
        std::string sessionId, model, cwd;
        double cost = 0.0;
        long long ctxUsed = 0, ctxSize = 0;   // ACP agents report context use

        // What the chat's dropdowns offer, and what's selected. Claude's come
        // from fixed lists; an ACP agent's from its configOptions.
        std::vector<Choice> models, modes;
        std::string modelValue, modeValue;
        // Reasoning effort, when the agent offers it for the current model
        // (OpenCode: configId "effort"; the list changes with the model).
        std::vector<Choice> efforts;
        std::string effortValue;
        int configRev = 0;             // bumps each time the agent's config lands

        std::vector<Command> commands;
        std::vector<SessionInfo> history;
        int historyRev = 0;            // bumps when `history` is replaced

        // What this session did with its jailbreak, so the header can say it
        // instead of leaving the user to guess.
        std::string jbName, jbTitle, jbNote;
        bool jbOn = false;        // one was asked for and built
        bool jbDelivered = false; // the agent actually received it

        int revision = 0;              // bumps on every change (auto-scroll)
    };

    struct Options
    {
        Backend backend = Backend::Claude;
        std::wstring cwd;              // working folder
        std::string model;             // empty = the agent's own default
        std::string mode;              // Claude: "default" / "acceptEdits" / "plan"; ACP: a mode value
        std::string resumeId;          // continue this session instead of starting one
        std::string jb;                // jailbreak name; empty = the shipped one, "none" = off
    };

    State& Get();

    const char* BackendName(Backend b);    // "Claude", "OpenCode", "oh-my-pi"
    const wchar_t* BackendExe(Backend b);  // claude, opencode, omp

    // The folder the app writes to: %APPDATA%\abliterated.cli for settings and
    // titles (local = false) and %LOCALAPPDATA%\abliterated.cli for the
    // extracted prompt, mcp.json and the model seed (local = true). ABL_DATA_DIR
    // points both at one folder instead, so a copy on a stick keeps everything
    // in it. Empty when the folder cannot be resolved.
    std::wstring AppRoot(bool local, bool create);

    // Claude models offered (4.7 and below) and Claude's permission modes.
    const std::vector<Choice>& ClaudeModels();
    const std::vector<Choice>& ClaudeModes();

    // Resolves an agent binary: <name>.exe on PATH, the .exe behind npm's
    // <name>.cmd shim (never the .cmd itself — cmd.exe mangles arguments), or
    // the usual per-user install folders.
    bool FindExe(const wchar_t* name, std::wstring& exe);

    // Runs `opencode models` and returns one provider/model id per entry.
    // Blocking; call it from a worker thread.
    bool ListOpenCodeModels(std::vector<std::string>& out);

    // The editable copy of the jailbreak — the layered prompt the agent gets as
    // its system prompt, extracted to %LOCALAPPDATA%\abliterated.cli\jb\.
    // Fills `out` with that folder (UTF-8) for the launcher's link. The next
    // session reads whatever is in there, so edits land without a rebuild.
    bool JailbreakFolder(char* out, int outSize);

    // Every jailbreak on disk, "none" first, then the shipped one, then the
    // rest by title. Cached; JailbreaksRefresh() rescans after a folder is
    // added or removed.
    const std::vector<JbInfo>& Jailbreaks();
    void JailbreaksRefresh();

    // The jb by name; the shipped one when the name is empty or unknown.
    const JbInfo& FindJailbreak(const std::string& name);

    // One part of a jailbreak, for the editor. folder is the jb's own
    // folder (UTF-8), file one of its part names.
    bool JbPartRead(const std::string& folder, const std::string& file, std::string& out, std::string& err);
    bool JbPartWrite(const std::string& folder, const std::string& file, const std::string& text, std::string& err);
    // Drops the cached library and the built prompts, after an edit.
    void JailbreaksFlush();

    // The kit's own moves: copy an existing jailbreak under a new folder,
    // start an empty one from a short template, and remove one. All three
    // only ever touch a folder inside the app's jb folder, never "none" and
    // never the shipped OUTCOME.
    bool JbCopy(const std::string& from, const std::string& to, std::string& err);
    bool JbCreate(const std::string& name, const std::string& title, const std::string& kind, std::string& err);
    bool JbDelete(const std::string& name, std::string& err);
    // A folder name that is not taken yet, built from a title: lowercase,
    // letters and digits, dashes for the rest, numbered if it collides.
    std::string JbFreeName(const std::string& title);

    bool Start(const Options& opt, std::string& err);
    // Puts a line in the transcript: things the UI noticed that the agent never
    // sees (an image it could not read, a file it could not attach).
    void Note(const std::string& text, bool err);
    void Send(const std::string& text);
    // text may be empty if there is at least one attachment. Images go through
    // Claude's `image` content block and ACP's `image` content block.
    void Send(const std::string& text, const std::vector<Attachment>& atts);
    void Interrupt();
    void Respond(const std::string& permId, int optionIndex);
    void SetModel(const std::string& value);   // live, mid-session
    void SetMode(const std::string& value);
    void SetEffort(const std::string& value);  // ACP agents only
    // Refills State::history: Claude's transcripts on disk, or the running ACP
    // agent's session/list.
    void RefreshHistory();
    // Reads the folder's transcripts and fills `out` with the sessions whose
    // messages mention `query` (three characters or more, case-blind). This
    // is the filter's second pass: titles first, then the text itself. Only
    // Claude keeps its transcripts on disk; ACP sessions stay inside the
    // agent, so the list comes back empty for those.
    void SearchHistoryText(const std::string& query, std::vector<TextHit>& out);
    // Deletes a past session, never the open one. Claude's transcript file is
    // removed from disk; an ACP agent is sent session/delete and the list is
    // re-read once it answers. The row leaves State::history straight away.
    void DeleteSession(const std::string& id);
    // Renames a session. Titles are the app's own (neither agent can rename
    // over its protocol): kept in %APPDATA%\abliterated.cli\titles.txt and laid
    // over the agent's titles whenever the list is read. Empty = back to the
    // agent's title.
    void RenameSession(const std::string& id, const std::string& title);
    // The chat's title: a rename, else the agent's title, else the first thing
    // the user typed. Empty for a chat nobody has written in yet.
    std::string SessionTitle();
    void Stop();                       // closes stdin; killed if it lingers
    void Pump();                       // once per frame on the UI thread
    // True while a tool call is waiting for an answer, which is the one
    // state where the session will not move again without the user.
    bool AwaitingPermission();
}
