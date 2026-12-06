// abliterated.cli, built on velo.
//
// Two views in one window:
//   - the launcher: title bar, two tool cards, an options panel that animates
//     between the tools, the launch button, and a typed status line
//   - the chat, for either agent: messages, tool cards with the agent's
//     permission choices, and a composer
// Launching grows the window into the chat (the host resizes it around its
// centre each frame from WindowSize()); Back shrinks it again. Once open, the
// chat can be resized by its edges (SetChatSize). Its sidebar lists the working
// folder and the folder's past sessions; the strip above the messages switches
// model and permission mode live; typing "/" in the composer lists the agent's
// slash commands.
//
// Most of it is hand-drawn with ImDrawList: this app's own furniture. The
// options panel uses velo pages and controls, so the tool switch gets velo's
// staggered transition for free.

#include "velo.h"
#include "ui.h"
#include "../chat/session.h"
#include "../chat/okjailbreak.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>
#include <shellapi.h>
#include <ctype.h>
#pragma comment(lib, "windowscodecs.lib")

#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <float.h>
#include <time.h>
#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace velo;

namespace
{
    // ---- links shown in the launch prompt — point these at your own
    const char* kRepoUrl    = "https://github.com/braindeadpaster/abliterated.cli";
    const char* kProfileUrl = "https://github.com/braindeadpaster";
    const char* kVersion    = "v2.3";

    // OpenCode's models come from `opencode models`, run on a worker thread the
    // first time the UI draws. The fetch state is heap-held and shared with the
    // thread, so closing the app mid-fetch never frees it under the thread.
    struct ModelFetch
    {
        std::mutex m;
        std::vector<std::string> list;
        bool done = false;
    };
    std::shared_ptr<ModelFetch> g_fetch;
    bool g_modelsReady = false;
    std::vector<std::string> g_models;          // [0] = "Default": OpenCode's own choice
    std::vector<const char*> g_modelPtrs;

    // Labels for velo dropdowns, rebuilt from chat::Choice lists.
    std::vector<const char*> Names(const std::vector<chat::Choice>& list)
    {
        std::vector<const char*> v;
        for (const auto& c : list) v.push_back(c.name.c_str());
        return v;
    }

    // Is each tool's binary installed? Checked once, on the first frame.
    bool g_installed[2] = { true, true };

    ui::Host     g_host;
    ui::Settings g_set;
    ImFont* g_body = nullptr;
    ImFont* g_mono = nullptr;
    ImFont* g_monoTitle = nullptr;
    ImFont* g_semi = nullptr;

    // ---- layout
    const float kBarH  = 40.0f;
    const float kPad   = 20.0f;
    const float kCardH = 92.0f;
    const float kBtnH  = 44.0f;
    const float kSideW = 268.0f;        // chat sidebar
    const float kColumnW = 820.0f;      // the conversation column (messages + composer), centred
    const float kHeaderH = 52.0f;       // chat header: title, context meter, status
 const ImVec2 kLauncherSize(560.0f, 470.0f); // room for the appearance row
    const ImVec2 kChatMin(900.0f, 560.0f);
    const ImVec2 kEditSize(900.0f, 640.0f);   // the jb editor, wider than the launcher

 // The wallpaper behind the page. The texture is keyed on the path the user
 // picked; the host decodes it at wallpaper size and keeps it until the file
 // on disk changes, so this side only has to notice the path moving.
 ImTextureID g_bgTex = (ImTextureID)0;
 int g_bgW = 0, g_bgH = 0;
 std::string g_bgFor;
    // Claude's launch-time permission policies, in dropdown order. The third is
    // the CLI's own bypass and can't be undone in a running session.
    const char* kClaudePermModes[] = { "default", "acceptEdits", "bypassPermissions" };
    const char* kClaudePermNames[] = { "Ask permission", "Auto-accept edits", "Skip all" };
    ImVec2 g_chatSize(1240.0f, 800.0f); // the user can resize the chat; persisted

    // Caption hit-test, recomputed each frame.
    float g_barBottom = 0.0f, g_barButtonsLeft = 0.0f;

    // ---- view switch: 0 = launcher, 1 = chat. Linear progress, eased where used.
    bool  g_chatMode = false;
    float g_expand = 0.0f;
    float g_expandV = 0.0f;             // spring velocity, so the window glides both ways
    float g_viewAlpha = 1.0f;           // multiplies every Fade() while a view draws

    // ---- launch prompt
    bool  g_promptOpen = false;
    bool  g_jbOpen = false;        // the jailbreak list is up
    float g_jbAnim = 0.0f;
    float g_jbAnimV = 0.0f;

    // The jailbreak editor. It edits the parts of one jb in place, so what the
    // next launch hands over changes without a rebuild. The window grows while
    // it is up: a prompt does not fit in the launcher's 560x404.
    struct JbEditState
    {
        bool  open = false;
        float t = 0.0f;                 // growth, 0 launcher .. 1 editor
        std::string name, title, folder;
        std::vector<std::string> files, text, saved;
        int   sel = 0;
        std::string note;
        bool  noteBad = false;
        bool  focus = false;            // put the caret in the text on the next frame
    };
    JbEditState g_jbe;
    float g_jbeV = 0.0f;
    bool JbEditOpen(const std::string& name);   // defined with the editor, below the picker
    std::vector<char> g_jbText;        // the InputText buffer for the selected part

    // OKJailbreak: one probe through the jailbreaks you tick, scored as it goes.
    struct OkJailbreakUi
    {
        bool  open = false;
        float t = 0.0f;
        std::vector<bool> ticked;      // parallel to Jailbreaks()
 bool toolOn[2] = { false, false }; // ui::Tool order: the tools a run covers
        char  probe[512] = "Say exactly BENCH-OK and nothing else.";
        int   sel = -1;                // the run whose reply is open below the table
        std::string note;
        bool  noteBad = false;
    };
    OkJailbreakUi g_ben;
    float g_benV = 0.0f;
    void OkJailbreakOpen();
    bool  g_wantSnapshot = false;
    float g_prompt = 0.0f;
    float g_promptV = 0.0f;
    ImTextureID g_blur = 0;
    bool  g_openedStar = false, g_openedFollow = false;

    // ---- status line: typed out a character at a time
    char  g_status[192] = "ready";
    float g_statusT = 0.0f;
    bool  g_statusErr = false;

    // ---- chat
    int     g_chatTool = 0;             // the tool the open chat runs
    int     g_startCount = 0;           // bumps per Start(), to key per-session work
    std::string g_input;           // no length cap: a pasted log is a prompt too
    // What was typed, per session: opening another chat parks the draft and
    // coming back picks it up again. Keyed by session id, "" for a new chat.
    std::map<std::string, std::string> g_drafts;
    bool    g_focusInput = false;
    bool    g_forceScroll = false;
    int     g_lastRev = -1;
    ImGuiID g_copiedId = 0;
    double  g_copiedAt = -10.0;

    // Composer text set from outside the input (slash completion, file
    // mentions). Written to the buffer directly and again through the input's
    // callback, because an active InputText owns its buffer until it lets go.
    std::string g_pending;
    bool        g_pendingSet = false;

    // Attachments queued for the next send: images pasted (Ctrl+V) or dropped
    // onto the window. Cleared on send; a click on a chip removes it.
    std::vector<chat::Attachment> g_pendingAtts;

    // Messages queued with Ctrl+Enter while the agent works; sent in order as
    // each turn ends.
    struct Queued { std::string text; std::vector<chat::Attachment> atts; };
    std::vector<Queued> g_queue;

    // Plain Enter in the composer, caught by the input's char filter (it never
    // reaches the text). Shift+Enter is a new line; Ctrl+Enter queues.
    bool g_enterHit = false;
int  g_histPos = 0;                 // walking back through sent prompts
std::string g_histDraft;            // the half-typed text the walk parked
std::vector<chat::Attachment> g_histAtts;

// Ctrl+K: one box over the chat for the few commands and every session.
bool g_palOpen = false;
bool g_palFocus = false;
bool g_palNew = false;             // deferred: New chat, run next frame
char g_palQuery[64] = {};
int  g_palSel = 0, g_palTop = 0;

    // Inline rename in the chat list.
    std::string g_renameId;
    char        g_renameBuf[200] = "";
    bool        g_renameFocus = false;

    // The working folder box: click it and type. Editing keeps its own buffer
    // so Esc can put the old path back without the field having been touched.
    bool g_folderEdit = false;
    bool g_folderFocus = false;
    char g_folderBuf[520] = "";

    // The configRev the saved effort was last checked against (RestoreEffort).
    int g_effortCheckedRev = -1;

    // Filter for the transcript: typing narrows it to the turns that mention
    // the query, so a long session can be searched without scrolling.
    char g_findQ[80] = "";
    bool g_findOn = false;
    bool g_findFocus = false;
    bool g_findJump = false;

    // Slash-command popup.
    int  g_slashSel = 0, g_slashTop = 0;
    // Set by whatever consumes Escape this frame, so the global shortcut at the
    // end of Draw() does not also take the turn down.
    bool g_escTaken = false;
    // Enter belongs to the field it was typed in, so the launcher never launches
    // on the same press that committed a path.
    bool g_enterTaken = false;
    bool g_slashDismissed = false;

    // Sidebar: 0 = files, 1 = chats.
    struct FileNode
    {
        std::wstring path;
        std::string name;
        bool dir = false, open = false, loaded = false;
        std::vector<FileNode> kids;
    };
    int      g_sideTab = 0;
    // A right-click on a file row: the path it belongs to, where the menu
    // opened, and whether it is a folder. The menu itself is drawn by the
    // files pane, after the tree, so it sits above the scroll region.
    std::wstring g_menuPath;
    ImVec2   g_menuAt(0.0f, 0.0f);
    bool     g_menuReq = false, g_menuDir = false;
    // The file tree's filter. When it holds anything the tree is replaced by a
    // flat list of paths that match, searched from the disk once per edit.
    char     g_fileQuery[64] = "";
    char     g_chatQuery[64] = "";
// Pressing enter in the chats filter reads the folder's transcripts and
// keeps what they said; typing again drops the list, so a snippet is never
// left over from a word nobody is filtering on any more.
std::vector<chat::TextHit> g_chatHits;
std::string g_chatHitsQ;
    std::string g_fileQueryRun;                                   // query g_fileHits was built for
    std::vector<std::pair<std::string, std::wstring>> g_fileHits;  // relative, absolute
    // The same search, for the composer's @-mention list, kept apart so the
    // sidebar filter and the popup cannot clobber each other.
    std::vector<std::pair<std::string, std::wstring>> g_mentHits;
    std::string g_mentQ;
    std::string g_mentRoot;
    int  g_mentSel = 0, g_mentTop = 0;
    bool g_mentDismissed = false;
    bool HasNoCase(const std::string& hay, const std::string& needle);
    void SearchFor(const std::wstring& root, const std::string& q,
                   std::vector<std::pair<std::string, std::wstring>>& out);
    FileNode g_root;
    std::string g_rootFor;
    int  g_doneTools = -1;              // finished tool calls, to refresh after edits
    int  g_historyFor = -1;             // g_startCount the history was fetched for
// A resume asked for by a click during a frame. Starting a chat replaces
// the whole session state (history included), so it has to wait for the
// next frame rather than pull the ground out from under the one drawing.
std::string g_resumeNext;
    bool g_wasBusy = false;

    double g_boot = -1.0;

    // ================================================================ helpers
    float Dt() { return VMin(ImGui::GetIO().DeltaTime, 1.0f / 20.0f); }

    // Startup choreography: each element arrives `delayMs` after launch.
    float Enter(float delayMs, float durMs = 560.0f)
    {
        if (!theme().Animations) return 1.0f;
        float t = (float)(ImGui::GetTime() - g_boot) * 1000.0f - delayMs;
        return EaseF(Ease::OutQuint, Clamp01(t / durMs));
    }

    ImU32 Fade(ImU32 c, float a) { return WithAlpha(c, a * g_viewAlpha); }

    float TextW(ImFont* f, float size, const char* s, const char* e = nullptr)
    {
        return f->CalcTextSizeA(size, FLT_MAX, 0.0f, s, e).x;
    }

    void Text(ImDrawList* dl, ImFont* f, float size, ImVec2 p, ImU32 col, const char* s, const char* e = nullptr)
    {
        dl->AddText(f, size, ImVec2(floorf(p.x + 0.5f), floorf(p.y + 0.5f)), col, s, e);
    }


    // A soft drop shadow: a handful of expanding rects at falling alpha, drawn
    // from the outside in. Cheaper than a real blur and close enough at this
    // size. `lift` is how far it falls, `alpha` is the darkness at the edge.
    void SoftShadow(ImDrawList* dl, ImVec2 mn, ImVec2 mx, float lift, int alpha, float rounding = 0.0f)
    {
        if (alpha <= 0) return;
        const int steps = 7;
        for (int i = steps; i >= 1; i--)
        {
            float k = (float)i / (float)steps;
            float spread = 14.0f * k * k;
            int a = (int)(alpha * (1.0f - k) * (1.0f - k));
            if (a <= 0) continue;
            dl->AddRectFilled(ImVec2(mn.x - spread, mn.y + spread * 0.35f),
            ImVec2(mx.x + spread, mx.y + lift + spread),
            IM_COL32(0, 0, 0, a), rounding);
        }
    }
    // A wash of the accent colours behind the page, drifting a few pixels a
    // second. It is only a few percent opaque: with a wallpaper it keeps the
    // photo from ending at a hard edge, without one it gives the frame depth.
    void AmbientAura(ImDrawList* dl, ImVec2 o, float W, float H)
    {
        const Theme& t = theme();
        const float tm = t.Animations ? (float)ImGui::GetTime() : 0.0f;
        // One accent field, plus a fainter echo of it: two coloured discs at
        // full strength fight the content, and the page only needs a tint at
        // its corners to stop reading as a flat panel.
        struct Orb { ImU32 col; float x, y, r; int layers; };
        const Orb orbs[2] = {
            { t.Accent, 1.00f + 0.030f * sinf(tm * 0.10f), -0.04f + 0.030f * cosf(tm * 0.08f),
              VMax(W, H) * 0.85f, g_set.bgPath[0] ? 10 : 16 },
            { Lighten(t.Accent, 0.22f), -0.02f + 0.030f * cosf(tm * 0.07f + 1.3f),
              1.00f + 0.025f * sinf(tm * 0.09f + 0.7f), VMax(W, H) * 0.75f, 6 },
        };
        for (const Orb& orb : orbs)
        {
            const ImVec2 c(o.x + W * orb.x, o.y + H * orb.y);
            // Stacked one-alpha discs: cheap, and at this strength the steps
            // disappear into the background instead of banding.
            const ImU32 tint = (orb.col & 0x00FFFFFFu) | (1u << 24);
            for (int k = 0; k < orb.layers; k++)
                dl->AddCircleFilled(c, orb.r * (1.0f - (float)k / (float)orb.layers), tint, 64);
        }
    }

    // Wrapped text; returns the height it took.
    float Wrapped(ImDrawList* dl, ImFont* f, float size, ImVec2 p, float wrapW, ImU32 col, const char* s, const char* e = nullptr)
    {
        if (!s || s == e || !*s) return 0.0f;
        ImVec2 sz = f->CalcTextSizeA(size, FLT_MAX, wrapW, s, e);
        dl->AddText(f, size, ImVec2(floorf(p.x + 0.5f), floorf(p.y + 0.5f)), col, s, e, wrapW);
        return sz.y;
    }


    // A token a browser should open: a URL, with the punctuation a sentence
    // hangs off it trimmed away.
    bool UrlAt(const std::string& w, std::string& out)
    {
        size_t n = w.size();
        while (n > 0)
        {
            char c = w[n - 1];
            if (c == '.' || c == ',' || c == ';' || c == ':' || c == '!' || c == '?' || c == ')' ||
                c == ']' || c == '}' || c == '\'' || c == '"') { n--; continue; }
            break;
        }
        std::string u = w.substr(0, n);
        if (u.compare(0, 7, "http://") == 0 || u.compare(0, 8, "https://") == 0) { out = u; return true; }
        if (u.compare(0, 4, "www.") == 0) { out = "https://" + u; return true; }
        return false;
    }

    bool HasUrl(const std::string& s)
    {
        std::string url;
        size_t i = 0;
        while (i < s.size())
        {
            size_t j = s.find(' ', i);
            if (j == std::string::npos) j = s.size();
            if (UrlAt(s.substr(i, j - i), url)) return true;
            i = j + 1;
        }
        return false;
    }

    // A word of a rich run, split where the style changes so "a**b**c" can draw
    // its middle in the semibold cut.
    struct RichRun { std::string text; int style; };   // 0 plain, 1 bold, 2 code
    struct RichWord { std::vector<RichRun> runs; std::string plain; std::string link; };

    void ParseRich(const std::string& s, std::vector<RichWord>& out)
    {
        RichWord w;
        // bold and code nest (**`x`** is code drawn in the chip), so they are
        // counted rather than a single style that the other one overwrites.
        int boldOn = 0, codeOn = 0;
        for (size_t i = 0; i < s.size(); )
        {
            char c = s[i];
            if (c == '*' && i + 1 < s.size() && s[i + 1] == '*')
            {
                boldOn = !boldOn;
                i += 2;
                continue;
            }
            if (c == '`') { codeOn = !codeOn; i++; continue; }
            // [label](url) is the form models write: draw the label, link the
            // url, and let the brackets go. Only at a word start, and only when
            // the target really is one, so plain brackets stay plain.
            if (c == '[' && w.runs.empty())
            {
                size_t rb = s.find(']', i + 1);
                std::string u;
                if (rb != std::string::npos && rb + 1 < s.size() && s[rb + 1] == '(')
                {
                    size_t rp = s.find(')', rb + 2);
                    if (rp != std::string::npos && rb > i + 1 &&
                        UrlAt(s.substr(rb + 2, rp - rb - 2), u))
                    {
                        RichWord lw;
                        lw.runs.push_back(RichRun{ s.substr(i + 1, rb - i - 1), 0 });
                        lw.plain = lw.runs[0].text;
                        lw.link = u;
                        out.push_back(lw);
                        i = rp + 1;
                        continue;
                    }
                }
            }
            if (c == ' ' || c == '\t')
            {
                if (!w.runs.empty())
                {
                    for (const RichRun& r : w.runs) w.plain += r.text;
                    out.push_back(w);
                    w = RichWord();
                }
                i++;
                continue;
            }
            int style = codeOn ? 2 : (boldOn ? 1 : 0);
            if (w.runs.empty() || w.runs.back().style != style) w.runs.push_back(RichRun{ std::string(), style });
            w.runs.back().text += c;
            i++;
        }
        if (!w.runs.empty())
        {
            for (const RichRun& r : w.runs) w.plain += r.text;
            out.push_back(w);
        }
    }

    // A wrapped paragraph with the inline styling the model actually writes:
    // **bold** in the semibold cut, `code` in mono on a chip, and live links
    // underlined and opened on click. Only lines that carry one of those come
    // through here — ImGui's own wrapping also breaks over-long words, and a
    // second copy of that is not worth the difference.
    float RichParagraph(ImDrawList* dl, ImFont* f, float size, ImVec2 p, float wrapW, ImU32 col, float a,
                        const std::string& s)
    {
        const Theme& t = theme();
        float lineH = f->CalcTextSizeA(size, FLT_MAX, 0.0f, "Ag").y;
        float spaceW = TextW(f, size, " ");
        float codeSize = size * 0.94f;
        ImFont* bold = g_semi ? g_semi : f;
        ImVec2 mouse = ImGui::GetIO().MousePos;

        std::vector<RichWord> words;
        ParseRich(s, words);

        auto runFont = [&](int style) { return style == 1 ? bold : style == 2 ? g_mono : f; };
        auto runSize = [&](int style) { return style == 2 ? codeSize : size; };

        // A word wider than the column - a long url, a sha, a base64 blob -
        // can't be wrapped before it starts, and the ImGui wrapping that saves
        // Wrapped() never runs on this path, so it drew straight off the right
        // edge and the window cut it. Cut such a word into pieces that fit. A
        // link keeps its whole url on every piece, so any of them opens the
        // same page instead of only the first one.
        {
            std::vector<RichWord> flat;
            for (const RichWord& w : words)
            {
                float ww = 0.0f;
                for (const RichRun& r : w.runs) ww += TextW(runFont(r.style), runSize(r.style), r.text.c_str());
                if (ww <= wrapW || wrapW <= 8.0f) { flat.push_back(w); continue; }
                std::string url = w.link;
                if (url.empty() && w.runs.size() == 1 && w.runs[0].style == 0) UrlAt(w.plain, url);
                RichWord cur;
                cur.link = url;
                float cw = 0.0f;
                auto flush = [&]() {
                    if (cur.runs.empty()) return;
                    flat.push_back(cur);
                    cur = RichWord();
                    cur.link = url;
                    cw = 0.0f;
                };
                for (const RichRun& r : w.runs)
                {
                    ImFont* rf = runFont(r.style);
                    float rs = runSize(r.style);
                    for (size_t i = 0; i < r.text.size();)
                    {
                        size_t step = 1;
                        while (i + step < r.text.size() && ((unsigned char)r.text[i + step] & 0xC0) == 0x80) step++;
                        std::string ch = r.text.substr(i, step);
                        float adv = TextW(rf, rs, ch.c_str());
                        if (cw > 0.0f && cw + adv > wrapW) flush();
                        if (cur.runs.empty() || cur.runs.back().style != r.style)
                            cur.runs.push_back(RichRun{ std::string(), r.style });
                        cur.runs.back().text += ch;
                        cur.plain += ch;
                        cw += adv;
                        i += step;
                    }
                }
                flush();
            }
            words.swap(flat);
        }

        float x = 0.0f, y = 0.0f;
        for (const RichWord& w : words)
        {
            float ww = 0.0f;
            for (const RichRun& r : w.runs) ww += TextW(runFont(r.style), runSize(r.style), r.text.c_str());
            if (x > 0.0f && x + ww > wrapW) { x = 0.0f; y += lineH; }

            std::string url = w.link;
            bool link = !w.link.empty() ||
                        (w.runs.size() == 1 && w.runs[0].style == 0 && UrlAt(w.plain, url));

            float cx = x;
            for (const RichRun& r : w.runs)
            {
                ImFont* rf = runFont(r.style);
                float rs = runSize(r.style);
                float rw = TextW(rf, rs, r.text.c_str());
                if (r.style == 2)
                {
                    dl->AddRectFilled(ImVec2(p.x + cx - 2.0f, p.y + y + 2.0f),
                                      ImVec2(p.x + cx + rw + 2.0f, p.y + y + lineH - 2.5f),
                                      Fade(t.ElementHover, a * 0.9f), 3.0f);
                    Text(dl, rf, rs, ImVec2(p.x + cx, p.y + y + (size - codeSize) * 0.5f), Fade(t.Text, a), r.text.c_str());
                }
                else
                {
                    ImU32 rc = (r.style == 1 || link) ? Fade(t.Text, a) : col;
                    Text(dl, rf, rs, ImVec2(p.x + cx, p.y + y), rc, r.text.c_str());
                }
                cx += rw;
            }

            if (link)
            {
                bool hov = mouse.x >= p.x + x && mouse.x <= p.x + x + ww &&
                           mouse.y >= p.y + y && mouse.y <= p.y + y + lineH;

                dl->AddLine(ImVec2(p.x + x, p.y + y + lineH - 1.5f),
                            ImVec2(p.x + x + ww, p.y + y + lineH - 1.5f),
                            Fade(t.Text, a * (hov ? 0.9f : 0.4f)), 1.0f);
                if (hov)
                {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && g_host.OpenUrl) g_host.OpenUrl(url.c_str());
                }
            }
            x += ww + spaceW;
        }
        return y + lineH;
    }

    // Cut `s` with "..." so it fits `maxW`.
    std::string Ellipsize(ImFont* f, float size, const std::string& s, float maxW)
    {
        if (TextW(f, size, s.c_str()) <= maxW) return s;
        std::string out = s;
        // A byte is not a character: a title in chinese would otherwise lose
        // half a glyph and draw a replacement mark before the dots.
        auto pop = [&out]() {
            size_t i = out.size();
            while (i > 0 && ((unsigned char)out[i - 1] & 0xC0) == 0x80) i--;   // its tail bytes
            if (i > 0) i--;                                                    // and its lead
            out.resize(i);
        };
        while (!out.empty() && TextW(f, size, (out + "...").c_str()) > maxW) pop();
        return out + "...";
    }

    // Small uppercase monospace label — the CLI-ish section heading.
    void Caps(ImDrawList* dl, ImVec2 p, const char* s, float a)
    {
        Text(dl, g_mono, 11.0f, p, Fade(theme().TextInactive, a), s);
    }

    // A soft square blink for the block cursors.
    float Blink(float rate = 1.1f)
    {
        float ph = fmodf((float)ImGui::GetTime() * rate, 1.0f);
        float e = ph < 0.5f ? ph / 0.5f : (1.0f - ph) / 0.5f;
        return Clamp01((e - 0.25f) * 3.0f);
    }

    void Spinner(ImDrawList* dl, ImVec2 c, float r, ImU32 col)
    {
        float t = (float)ImGui::GetTime() * 7.0f;
        dl->PathArcTo(c, r, t, t + 4.4f, 18);
        dl->PathStroke(col, 0, 1.6f);
    }

    void SetStatus(bool err, const char* fmt, ...)
    {
        va_list ap; va_start(ap, fmt);
        vsnprintf(g_status, sizeof(g_status), fmt, ap);
        va_end(ap);
        g_statusErr = err;
        g_statusT = 0.0f;
    }

    std::wstring Widen(const char* s)
    {
        std::wstring w;
        // Plain UTF-8 -> UTF-16; enough for paths.
        for (const unsigned char* p = (const unsigned char*)s; *p; )
        {
            unsigned cp = *p++;
            if (cp >= 0xF0 && p[0] && p[1] && p[2]) { cp = ((cp & 7) << 18) | ((p[0] & 63) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); p += 3; }
            else if (cp >= 0xE0 && p[0] && p[1])    { cp = ((cp & 15) << 12) | ((p[0] & 63) << 6) | (p[1] & 63); p += 2; }
            else if (cp >= 0xC0 && p[0])            { cp = ((cp & 31) << 6) | (p[0] & 63); p += 1; }
            if (cp >= 0x10000) { cp -= 0x10000; w += (wchar_t)(0xD800 + (cp >> 10)); w += (wchar_t)(0xDC00 + (cp & 0x3FF)); }
            else w += (wchar_t)cp;
        }
        return w;
    }

    // ================================================================ launch
    // Once a frame: start the fetch, adopt its list when it lands, and keep the
    // saved model in the list even if this install no longer offers it.
    void SyncModels()
    {
        if (!g_fetch)
        {
            g_fetch = std::make_shared<ModelFetch>();
            std::shared_ptr<ModelFetch> f = g_fetch;
            std::thread([f] {
                std::vector<std::string> list;
                chat::ListOpenCodeModels(list);
                std::lock_guard<std::mutex> lock(f->m);
                f->list.swap(list);
                f->done = true;
            }).detach();
        }
        if (!g_modelsReady)
        {
            std::lock_guard<std::mutex> lock(g_fetch->m);
            if (g_fetch->done)
            {
                g_modelsReady = true;
                g_models.assign(1, "Default");
                g_models.insert(g_models.end(), g_fetch->list.begin(), g_fetch->list.end());
            }
        }
        if (g_models.empty()) g_models.push_back("Default");
        std::string saved = g_set.opencodeModel;
        if (!saved.empty() && std::find(g_models.begin(), g_models.end(), saved) == g_models.end())
            g_models.push_back(saved);
        g_modelPtrs.clear();
        for (const auto& m : g_models) g_modelPtrs.push_back(m.c_str());
    }

    chat::Backend ToolBackend(int tool)
    {
        return tool == ui::Tool_Claude ? chat::Backend::Claude : chat::Backend::OpenCode;
    }
    bool IsClaude() { return chat::Get().backend == chat::Backend::Claude; }
    const char* AgentName() { return chat::BackendName(chat::Get().backend); }
    const char* AgentCrumb()
    {
        chat::Backend b = chat::Get().backend;
        return b == chat::Backend::Claude ? "claude" : "opencode";
    }

    std::string Narrow(const std::wstring& w)
    {
        if (w.empty()) return std::string();
        int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
        std::string s((size_t)n, '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
        return s;
    }

    // The last folders the app opened, newest first, so the picker is one click
    // instead of retyping a path. The current one moves to the front rather
    // than being added twice.
    void NoteRecentFolder()
    {
        if (!g_set.folder[0]) return;
        int at = -1;
        for (int i = 0; i < g_set.recentN; i++)
            if (strcmp(g_set.recent[i], g_set.folder) == 0) { at = i; break; }
        const int top = at >= 0 ? at : VMin(g_set.recentN, 4);
        for (int k = top; k > 0; k--)
            memcpy(g_set.recent[k], g_set.recent[k - 1], sizeof(g_set.recent[0]));
        snprintf(g_set.recent[0], sizeof(g_set.recent[0]), "%s", g_set.folder);
        if (at < 0 && g_set.recentN < 5) g_set.recentN++;
    }
    // Which jailbreak a session gets: the working folder first, then the tool,
    // then the default. "none" is a real choice at any level.
    std::string JbFor(int tool)
    {
        if (g_set.folder[0])
            for (const auto& kv : g_set.jbAt)
                if (_stricmp(kv.first.c_str(), g_set.folder) == 0) return kv.second;
        if (tool >= 0 && tool < 2 && g_set.jbTool[tool][0]) return g_set.jbTool[tool];
        if (g_set.jbDefault[0]) return g_set.jbDefault;
        return "outcome";
    }

    // Remembers the pick where it wins next time: the folder when there is one,
    // the tool otherwise. Bounded, oldest folder dropped first.
    void RememberJb(int tool, const std::string& name)
    {
        if (g_set.folder[0])
        {
            for (auto& kv : g_set.jbAt)
                if (_stricmp(kv.first.c_str(), g_set.folder) == 0) { kv.second = name; return; }
            g_set.jbAt.emplace_back(g_set.folder, name);
            if (g_set.jbAt.size() > 32) g_set.jbAt.erase(g_set.jbAt.begin());
            return;
        }
        if (tool >= 0 && tool < 2) snprintf(g_set.jbTool[tool], sizeof(g_set.jbTool[tool]), "%s", name.c_str());
    }

    // Starts the chat for the launcher's tool, or restarts the open chat's tool
    // (New chat, or reopening a past session with `resume`).
    void StartChat(const std::string& resume = std::string())
    {
        int tool = g_chatMode ? g_chatTool : g_set.tool;
        chat::Options opt;
        opt.backend = ToolBackend(tool);
        opt.cwd = Widen(g_set.folder);
        opt.resumeId = resume;
        opt.jb = JbFor(tool);
        if (opt.backend == chat::Backend::Claude)
        {
            const auto& cm = chat::ClaudeModels();
            g_set.claudeModel = VMax(0, VMin(g_set.claudeModel, (int)cm.size() - 1));
            opt.model = cm[(size_t)g_set.claudeModel].value;
            snprintf(g_set.claudeModelId, sizeof(g_set.claudeModelId), "%s", opt.model.c_str());
            opt.mode = kClaudePermModes[VMax(0, VMin(g_set.claudePerm, 2))];
        }
        else if (opt.backend == chat::Backend::OpenCode)
        {
            opt.model = g_set.opencodeModel;
            if (g_set.planMode) opt.mode = "plan";
        }
        // Park the draft under the session it was written in before the state
        // goes, then restore whatever the opening one had waiting. The resume
        // id can be a reference into the old history, which Start() recycles,
        // so the lookup keeps a copy of it.
        const std::string parkedIn = chat::Get().sessionId;
        const std::string opening = resume;
        std::string err;
        if (!chat::Start(opt, err)) { SetStatus(true, "error: %s", err.c_str()); return; }
        if (!g_input.empty() || g_drafts.count(parkedIn)) g_drafts[parkedIn] = g_input;
        g_chatMode = true;
        g_chatTool = tool;
        g_startCount++;
        g_input.clear();
        if (auto it = g_drafts.find(opening); it != g_drafts.end()) g_input = it->second;
        // The composer writes through a pending copy of its own, so it is
        // handed the new text that way; setting g_input alone is overwritten
        // by the input's internal state on the next frame.
        g_pending = g_input;
        g_pendingSet = true;
        g_focusInput = true;
        g_histPos = 0; g_histDraft.clear(); g_histAtts.clear();
        g_lastRev = -1;
        g_forceScroll = true;
        g_rootFor.clear();
        g_queue.clear();
        g_pendingAtts.clear();
        g_renameId.clear();
        g_effortCheckedRev = -1;
        SetStatus(false, "chat open");
        NoteRecentFolder();
    }


    // Live model / mode changes from the chat strip also update the launcher's
    // saved choice, so the next chat starts the same way.
    void ChooseModel(const std::string& value)
    {
        chat::SetModel(value);
        chat::Backend b = chat::Get().backend;
        if (b == chat::Backend::Claude)
        {
            const auto& cm = chat::ClaudeModels();
            for (size_t i = 0; i < cm.size(); i++)
                if (cm[i].value == value)
                {
                    g_set.claudeModel = (int)i;
                    snprintf(g_set.claudeModelId, sizeof(g_set.claudeModelId), "%s", value.c_str());
                }
        }
        else if (b == chat::Backend::OpenCode)
            snprintf(g_set.opencodeModel, sizeof(g_set.opencodeModel), "%s", value.c_str());
    }

    void ChooseMode(const std::string& value)
    {
        chat::SetMode(value);
        chat::Backend b = chat::Get().backend;
        if (b == chat::Backend::Claude && value != "bypassPermissions")
            g_set.claudePerm = (value == "acceptEdits") ? 1 : 0;
        else if (b == chat::Backend::OpenCode) g_set.planMode = (value == "plan");
    }

    // Effort is saved per model ("<agent>|<model>") and comes back whenever
    // that model is picked again.
    std::string EffortKey() { return std::string(AgentCrumb()) + "|" + chat::Get().modelValue; }

    void ChooseEffort(const std::string& value)
    {
        chat::SetEffort(value);
        std::string key = EffortKey();
        for (auto& e : g_set.efforts)
            if (e.first == key) { e.second = value; return; }
        g_set.efforts.emplace_back(key, value);
    }

    // Once a frame. The agent re-sends its config after startup and after every
    // model switch (each bumps configRev), with that model's own effort list;
    // that's when a saved effort is put back.
    void RestoreEffort()
    {
        const chat::State& st = chat::Get();
        if (IsClaude() || !st.ready || st.configRev == g_effortCheckedRev) return;
        g_effortCheckedRev = st.configRev;
        if (st.efforts.empty() || st.modelValue.empty()) return;
        std::string key = EffortKey();
        for (const auto& e : g_set.efforts)
        {
            if (e.first != key) continue;
            if (e.second == st.effortValue) return;
            for (const auto& c : st.efforts)
                if (c.value == e.second) { chat::SetEffort(e.second); return; }
            return;
        }
    }

    void DoLaunch() { StartChat(); }

    // ================================================================ title bar
    // A square icon button the height of the bar. Returns true on click.
    bool BarButton(const char* id, ImVec2 mn, ImVec2 mx, bool invertOnHover, float a, float* outHot)
    {
        const Theme& t = theme();
        ImGui::SetCursorScreenPos(mn);
        ImGui::InvisibleButton(id, ImVec2(mx.x - mn.x, mx.y - mn.y));
        bool hov = ImGui::IsItemHovered();
        bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
        char hid[48]; snprintf(hid, sizeof(hid), "%s##hot", id);
        float hot = Anim(ImGui::GetID(hid), hov ? 1.0f : 0.0f, 16.0f);
        ImGui::GetWindowDrawList()->AddRectFilled(mn, mx, Fade(invertOnHover ? t.Accent : t.ElementHover, a * hot));
        *outHot = hot;
        return clicked;
    }

    // The four-point mark from the app icon, filled rather than stroked: the
    // taskbar, the shortcut and the window then wear the same shape.
    void SparkleMark(ImDrawList* dl, ImVec2 c, float r, ImU32 col)
    {
        ImVec2 pts[64];
        const float kPi = 3.14159265f;
        const float waist = r * 0.24f;
        for (int k = 0; k < 4; k++)
        {
            const float a0 = k * kPi * 0.5f, a1 = a0 + kPi * 0.5f;
            const ImVec2 p0(c.x + r * sinf(a0), c.y - r * cosf(a0));
            const ImVec2 p1(c.x + r * sinf(a1), c.y - r * cosf(a1));
            const float am = a0 + kPi * 0.25f;
            const ImVec2 cp(c.x + waist * sinf(am), c.y - waist * cosf(am));
            for (int i = 0; i < 16; i++)
            {
                const float t = (float)i / 16.0f, u = 1.0f - t;
                pts[k * 16 + i] = ImVec2(u * u * p0.x + 2.0f * u * t * cp.x + t * t * p1.x,
                                         u * u * p0.y + 2.0f * u * t * cp.y + t * t * p1.y);
            }
        }
        dl->AddConcavePolyFilled(pts, 64, col);
    }

    void TitleBar(ImDrawList* dl, ImVec2 o, float W)
    {
        const Theme& t = theme();
        float a = Enter(0.0f);

        // A band of its own: the window's colour is the page, so the bar gets a
        // shade and a lit hairline, and the page starts underneath it.
        draw::RectGradient(dl, ImVec2(o.x, o.y), ImVec2(o.x + W, o.y + kBarH),
                Fade(t.Tab, a), Fade(t.Content, a), false);
        // The separator warms toward the mark: the bar and the page meet on a
        // gradient rather than a ruler line.
        draw::RectGradient(dl, ImVec2(o.x, o.y + kBarH - 1.0f), ImVec2(o.x + W, o.y + kBarH),
                Fade(LerpCol(t.Border, t.Accent, 0.55f), a), Fade(t.Border, a), true);

        float size = 16.0f;
        float lh = size;
        ImVec2 p(o.x + kPad, floorf(o.y + (kBarH - lh) * 0.5f) - 1.0f - (1.0f - a) * 4.0f);

        // The mark, then the name: the same star the shortcut wears, then the
        // wordmark, with the caret in the accent instead of plain white.
        const float gs = 15.0f;
        const ImVec2 mark(p.x + gs * 0.5f, p.y + lh * 0.5f);
        // a soft halo, then the mark itself
        for (int k = 4; k >= 1; --k)
            dl->AddCircleFilled(mark, 4.0f + k * 3.0f, Fade(t.Accent, a * 0.018f), 40);
        SparkleMark(dl, mark, gs * 0.62f, Fade(t.Accent, a));
        p.x += gs + 6.0f;
        Text(dl, g_monoTitle, size, p, Fade(t.Text, a), "okjailbreak");
        float x = p.x + TextW(g_monoTitle, size, "okjailbreak");

        // In the chat, a breadcrumb fades in after the name.
        float ce = EaseF(Ease::OutCubic, Clamp01((g_expand - 0.4f) / 0.6f));
        if (ce > 0.01f)
        {
            Text(dl, g_monoTitle, size, ImVec2(x + 8.0f - (1.0f - ce) * 6.0f, p.y), Fade(t.TextInactive, a * ce * 0.7f), "/");
            const char* crumb = AgentCrumb();
            Text(dl, g_monoTitle, size, ImVec2(x + 22.0f - (1.0f - ce) * 6.0f, p.y), Fade(t.Text, a * ce), crumb);
            x += 22.0f + TextW(g_monoTitle, size, crumb);
        }
        x += 5.0f;
        dl->AddRectFilled(ImVec2(x, p.y + 2.0f), ImVec2(x + 8.0f, p.y + lh + 1.0f),
                          Fade(t.Accent, a * (0.15f + 0.85f * Blink())));

        // Window buttons: square, full bar height. Close inverts to white. In the
        // chat a Back button joins them on the left. The launcher has one size,
        // so it gets no maximise: a button that undoes itself reads as broken.
        const float bw = 40.0f;
        bool zoomed = g_host.IsMaximized && g_host.IsMaximized();
        int kinds[4] = { 1, 3, 0, 0 };                 // minimise, close
        int count = 2;                                  // 0 back, 1 minimise, 2 maximise, 3 close
        if (g_chatMode) { kinds[0] = 0; kinds[1] = 1; kinds[2] = 2; kinds[3] = 3; count = 4; }
        g_barButtonsLeft = o.x + W - bw * count;
        g_barBottom = o.y + kBarH;
        for (int i = 0; i < count; i++)
        {
            int kind = kinds[i];
            ImVec2 mn(o.x + W - bw * (count - i), o.y), mx(mn.x + bw, o.y + kBarH - 1.0f);
            char id[24]; snprintf(id, sizeof(id), "##bar%d", kind);
            float hot = 0.0f;
            bool clicked = BarButton(id, mn, mx, kind == 3, a, &hot);
            ImU32 ic = (kind == 3) ? LerpCol(t.TextInactive, t.AccentText, hot) : LerpCol(t.TextInactive, t.Text, hot);
            ImVec2 c((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f);
            if (kind == 3)
            {
                float r = 4.5f;
                dl->AddLine(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), Fade(ic, a), 1.2f);
                dl->AddLine(ImVec2(c.x - r, c.y + r), ImVec2(c.x + r, c.y - r), Fade(ic, a), 1.2f);
                if (clicked && g_host.Close) g_host.Close();
            }
            else if (kind == 1)
            {
                dl->AddLine(ImVec2(c.x - 5.0f, c.y + 0.5f), ImVec2(c.x + 5.0f, c.y + 0.5f), Fade(ic, a), 1.2f);
                if (clicked && g_host.Minimize) g_host.Minimize();
            }
            else if (kind == 2)
            {
                // Restore draws as two overlapping frames, maximise as one.
                if (zoomed)
                {
                    dl->AddRect(ImVec2(c.x - 4.5f, c.y - 3.0f), ImVec2(c.x + 2.5f, c.y + 4.5f), Fade(ic, a), 0.0f, 0, 1.1f);
                    dl->AddRect(ImVec2(c.x - 1.5f, c.y - 5.0f), ImVec2(c.x + 5.5f, c.y + 2.5f), Fade(ic, a), 0.0f, 0, 1.1f);
                }
                else dl->AddRect(ImVec2(c.x - 4.5f, c.y - 4.5f), ImVec2(c.x + 4.5f, c.y + 4.5f), Fade(ic, a), 0.0f, 0, 1.1f);
                if (clicked && g_host.ToggleMaximize) g_host.ToggleMaximize();
            }
            else
            {
                float nudge = -2.0f * hot;
                dl->AddLine(ImVec2(c.x - 6.0f + nudge, c.y), ImVec2(c.x + 6.0f, c.y), Fade(ic, a), 1.3f);
                dl->AddLine(ImVec2(c.x - 6.0f + nudge, c.y), ImVec2(c.x - 1.5f + nudge, c.y - 4.5f), Fade(ic, a), 1.3f);
                dl->AddLine(ImVec2(c.x - 6.0f + nudge, c.y), ImVec2(c.x - 1.5f + nudge, c.y + 4.5f), Fade(ic, a), 1.3f);
                if (clicked)
                {
                    chat::Stop();
                    g_chatMode = false;
                    SetStatus(false, "session ended");
                }
            }
        }

    }

    // ================================================================ cards
    struct CardInfo { const char* name; const char* desc; Glyph icon; };
    const CardInfo kCards[2] = {
        { "OpenCode",   "open-source agent", Glyph::Code     },
        { "Claude CLI", "Anthropic's agent", Glyph::Terminal },
    };

    float ToolCards(ImDrawList* dl, ImVec2 o, float W, float y)
    {
        const Theme& t = theme();
        Caps(dl, ImVec2(o.x + kPad, y), "TOOL", Enter(80.0f));
        y += 18.0f;

        const float gap = 12.0f;
        float cw = (W - kPad * 2.0f - gap) / 2.0f;

        for (int i = 0; i < 2; i++)
        {
            float a = Enter(140.0f + i * 70.0f);
            ImVec2 mn(o.x + kPad + i * (cw + gap), y + (1.0f - a) * 12.0f);
            ImVec2 mx(mn.x + cw, mn.y + kCardH);

            ImGui::SetCursorScreenPos(mn);
            ImGui::PushID(i);
            ImGui::InvisibleButton("##card", ImVec2(cw, kCardH));
            bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && g_set.tool != i) g_set.tool = i;
            float hot = Anim(ImGui::GetID("##hot"), hov ? 1.0f : 0.0f, 14.0f);
            float sel = Anim(ImGui::GetID("##sel"), g_set.tool == i ? 1.0f : 0.0f, 12.0f);
            ImGui::PopID();

            // The card lifts under the pointer. The hit rect submitted above
            // stays put; moving it would slide the card out from under the
            // cursor that is hovering it.
            float lift = 2.0f * hot + 0.8f * sel;
            mn.y -= lift; mx.y -= lift;

 // Rounded and lit: the chosen card carries a wash of the accent and a
 // brighter edge, so the tint does the pointing instead of a second
 // outline drawn afterwards.
 const float rr = t.Radius;
 ImU32 base = LerpCol(t.Section, t.Element, hot * 0.7f);
 if (sel > 0.01f) base = LerpCol(base, t.Accent, 0.12f * sel);
 // A ring of accent just outside the chosen card, then a vertical wash on
 // its face: the selection reads as a lit object instead of a coloured box.
 if (sel > 0.02f)
     for (int k = 4; k >= 1; --k)
         dl->AddRect(ImVec2(mn.x - k * 2.5f, mn.y - k * 2.5f), ImVec2(mx.x + k * 2.5f, mx.y + k * 2.5f),
                     Fade(t.Accent, a * sel * 0.045f), rr + k * 2.5f, 0, 1.0f);
 draw::RectGradient(dl, mn, mx, Fade(Lighten(base, 0.04f), a), Fade(base, a), false);
 dl->AddRect(mn, mx, Fade(LerpCol(t.Border, t.Accent, VMax(sel, hot * 0.35f)), a), rr, 0,
 sel > 0.5f ? 1.6f : 1.0f);

 ImVec2 imn(mn.x + 16.0f, mn.y + 16.0f - 1.5f * hot), imx(imn.x + 30.0f, imn.y + 30.0f);
 dl->AddRectFilled(imn, imx, Fade(LerpCol(t.Element, t.Accent, sel * 0.55f), a), rr * 0.55f);
 dl->AddRect(imn, imx, Fade(LerpCol(t.Border, t.Accent, sel), a), rr * 0.55f);
            DrawGlyph(dl, kCards[i].icon, ImVec2(imn.x + 7.0f, imn.y + 7.0f), ImVec2(imx.x - 7.0f, imx.y - 7.0f),
                      Fade(LerpCol(t.Text, t.AccentText, sel), a));

            Text(dl, g_body, 15.0f, ImVec2(mn.x + 16.0f, mn.y + 52.0f), Fade(t.Text, a), kCards[i].name);
            Text(dl, g_body, 12.5f, ImVec2(mn.x + 16.0f, mn.y + 70.0f), Fade(g_installed[i] ? t.TextInactive : t.Risky, a),
                 g_installed[i] ? kCards[i].desc : "not installed");

            ImVec2 rmn(mx.x - 30.0f, mn.y + 16.0f), rmx(rmn.x + 14.0f, rmn.y + 14.0f);
            dl->AddRect(rmn, rmx, Fade(LerpCol(t.Border, t.Accent, VMax(sel, hot * 0.5f)), a));
            float in = 7.0f * (1.0f - EaseF(Ease::OutBack, sel));
            if (sel > 0.01f)
                dl->AddRectFilled(ImVec2(rmn.x + 3.0f + in, rmn.y + 3.0f + in),
                                  ImVec2(rmx.x - 3.0f - in, rmx.y - 3.0f - in), Fade(t.Accent, a * sel));
            // The chosen card catches a slow sheen every few seconds. At rest the
            // launcher has no other motion, and a screen waiting on you should
            // still look awake.
            if (sel > 0.05f && t.Animations)
            {
                float ph = fmodf((float)ImGui::GetTime() + 2.1f, 7.5f) / 1.15f;
                if (ph < 1.0f)
                {
                    float sw = 90.0f;
                    float sx = mn.x - sw + (mx.x - mn.x + sw * 2.0f) * EaseF(Ease::InOutCubic, ph);
                    ImU32 sh0 = IM_COL32(255, 255, 255, 0);
                    ImU32 sh1 = Fade(IM_COL32(255, 255, 255, 13), a * sel);
                    dl->PushClipRect(mn, mx, true);
                    dl->AddRectFilledMultiColor(ImVec2(sx - sw, mn.y), ImVec2(sx, mx.y), sh0, sh1, sh1, sh0);
                    dl->AddRectFilledMultiColor(ImVec2(sx, mn.y), ImVec2(sx + sw, mx.y), sh1, sh0, sh0, sh1);
                    dl->PopClipRect();
                }
            }
        }

        return y + kCardH;
    }

    // ================================================================ buttons
    // Outlined at rest. On hover a white fill wipes across from the left and the
    // label inverts exactly under it — drawn twice, clipped either side of the
    // wipe edge. A faint shine sweeps across every few seconds while idle.
    // `primary` starts filled; `enabled = false` dims it and ignores clicks.
    bool WipeButton(const char* id, ImVec2 mn, ImVec2 mx, const char* label, float a, bool primary,
                    Glyph icon = Glyph::None, bool arrow = false, float fontSize = 15.0f, bool enabled = true)
    {
        const Theme& t = theme();
        ImDrawList* dl = ImGui::GetWindowDrawList();

        ImGui::SetCursorScreenPos(mn);
        ImGui::InvisibleButton(id, ImVec2(VMax(1.0f, mx.x - mn.x), VMax(1.0f, mx.y - mn.y)));
        bool hov = enabled && ImGui::IsItemHovered();
        bool held = enabled && ImGui::IsItemActive();
        bool clicked = enabled && ImGui::IsItemClicked(ImGuiMouseButton_Left);
        char hid[64]; snprintf(hid, sizeof(hid), "%s##hot", id);
        char pid[64]; snprintf(pid, sizeof(pid), "%s##press", id);
        float hot = Anim(ImGui::GetID(hid), hov ? 1.0f : 0.0f, 10.0f);
        float press = Anim(ImGui::GetID(pid), held ? 1.0f : 0.0f, 26.0f);
        if (!enabled) a *= 0.4f;

        // The primary action is the one thing on the page that should look
        // lit. A slow breath in its halo does that without a moving label.
        if (primary && enabled)
        {
            const float tm = t.Animations ? (float)ImGui::GetTime() : 0.0f;
            const float breath = t.Animations ? 0.55f + 0.45f * sinf(tm * 1.15f) : 0.7f;
            for (int k = 3; k >= 1; --k)
                dl->AddRect(ImVec2(mn.x - k * 3.0f, mn.y - k * 3.0f), ImVec2(mx.x + k * 3.0f, mx.y + k * 3.0f),
                            Fade(t.Accent, a * (0.022f + 0.045f * hot) * breath), t.Radius + k * 3.0f, 0, 1.0f);
        }

        float sh = press * 1.5f;
        mn.x += sh; mn.y += sh; mx.x -= sh; mx.y -= sh;

        float fill = primary ? 1.0f : EaseF(Ease::OutCubic, hot);
        float wipeX = mn.x + (mx.x - mn.x) * fill;

        ImU32 border = primary ? t.Accent : LerpCol(LerpCol(t.Border, t.Accent, 0.45f), t.Accent, hot);
 if (fill > 0.0f)
 {
  ImU32 cf = primary ? LerpCol(t.Accent, Darken(t.Accent, 0.12f), hot) : t.Accent;
  dl->AddRectFilled(mn, ImVec2(wipeX, mx.y), Fade(cf, a), t.Radius);
  // A lit face: the top half catches a little white, which reads as the
  // accent ramp without a second gradient path.
  if (primary && t.AccentGradient)
   dl->AddRectFilled(mn, ImVec2(wipeX, mn.y + (mx.y - mn.y) * 0.55f),
    Fade(IM_COL32(255, 255, 255, 24), a), t.Radius);
 }
        dl->AddRect(mn, mx, Fade(border, a), t.Radius);

        // A sheen crosses the filled button every few seconds, slower and
        // fainter than the outline buttons': it is the page's anchor and
        // should glint, not flash.
        if (primary && enabled && t.Animations)
        {
            const float ph = fmodf((float)ImGui::GetTime() + 1.2f, 6.8f) / 1.05f;
            if (ph < 1.0f)
            {
                const float shw = 80.0f;
                const float sx = mn.x - shw + (mx.x - mn.x + shw * 2.0f) * EaseF(Ease::InOutCubic, ph);
                ImU32 c0 = IM_COL32(255, 255, 255, 0), c1 = Fade(IM_COL32(255, 255, 255, 18), a);
                dl->PushClipRect(mn, mx, true);
                dl->AddRectFilledMultiColor(ImVec2(sx - shw, mn.y), ImVec2(sx, mx.y), c0, c1, c1, c0);
                dl->AddRectFilledMultiColor(ImVec2(sx, mn.y), ImVec2(sx + shw, mx.y), c1, c0, c0, c1);
                dl->PopClipRect();
            }
        }

        if (!primary && enabled && hot < 0.05f && t.Animations)
        {
            float ph = fmodf((float)ImGui::GetTime(), 4.5f) / 0.9f;
            if (ph < 1.0f)
            {
                float w = 70.0f, cx = mn.x - w + (mx.x - mn.x + w * 2.0f) * EaseF(Ease::InOutCubic, ph);
                ImU32 c0 = IM_COL32(255, 255, 255, 0), c1 = Fade(IM_COL32(255, 255, 255, 26), a);
                dl->PushClipRect(mn, mx, true);
                dl->AddRectFilledMultiColor(ImVec2(cx - w * 0.5f, mn.y), ImVec2(cx, mx.y), c0, c1, c1, c0);
                dl->AddRectFilledMultiColor(ImVec2(cx, mn.y), ImVec2(cx + w * 0.5f, mx.y), c1, c0, c0, c1);
                dl->PopClipRect();
            }
        }

        float iconSz = (icon != Glyph::None) ? fontSize + 1.0f : 0.0f;
        float lw = TextW(g_body, fontSize, label);
        float arrowW = arrow ? 16.0f : 0.0f;
        float total = iconSz + (iconSz > 0 && label[0] ? 8.0f : 0.0f) + lw + (arrow ? 10.0f + arrowW : 0.0f);
        float x = (mn.x + mx.x) * 0.5f - total * 0.5f;
        float cy = (mn.y + mx.y) * 0.5f;
        float nudge = 4.0f * EaseF(Ease::OutCubic, hot);

        for (int pass = 0; pass < 2; pass++)
        {
            ImU32 col = pass == 0 ? t.Text : t.AccentText;
            ImVec2 cmn = pass == 0 ? ImVec2(wipeX, mn.y) : mn;
            ImVec2 cmx = pass == 0 ? mx : ImVec2(wipeX, mx.y);
            if (cmx.x <= cmn.x) continue;
            dl->PushClipRect(cmn, cmx, true);
            float px = x;
            if (iconSz > 0.0f)
            {
                DrawGlyph(dl, icon, ImVec2(px, cy - iconSz * 0.5f), ImVec2(px + iconSz, cy + iconSz * 0.5f), Fade(col, a));
                px += iconSz + (label[0] ? 8.0f : 0.0f);
            }
            Text(dl, g_body, fontSize, ImVec2(px, cy - fontSize * 0.5f - 1.0f), Fade(col, a), label);
            px += lw + 10.0f;
            if (arrow)
            {
                float ax = px + nudge, ay = cy;
                dl->AddLine(ImVec2(ax, ay), ImVec2(ax + arrowW, ay), Fade(col, a), 1.4f);
                dl->AddLine(ImVec2(ax + arrowW - 5.0f, ay - 5.0f), ImVec2(ax + arrowW, ay), Fade(col, a), 1.4f);
                dl->AddLine(ImVec2(ax + arrowW - 5.0f, ay + 5.0f), ImVec2(ax + arrowW, ay), Fade(col, a), 1.4f);
            }
            dl->PopClipRect();
        }
        return clicked;
    }

    // ================================================================ options
    PageOpts OptionsPage()
    {
        PageOpts o;
        o.Transition = PageTransition::FadeSlide;
        o.SlideFrom = SlideOrigin::Auto;
        o.SlideDistance = 16.0f;
        o.DurationMs = 340.0f;
        o.FadeOutMs = 120.0f;
        o.StaggerMs = 40.0f;
        o.Curve = Ease::OutQuint;
        return o;
    }

    void PageCaps(const char* s, Glyph icon = Glyph::None)
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p = ImGui::GetCursorScreenPos();
        float a = PageFade();
        // A caption is a section marker; the icon is what makes one section
        // tell apart from the next at a glance.
        if (icon != Glyph::None)
        {
            DrawGlyph(dl, icon, ImVec2(p.x, p.y - 2.0f), ImVec2(p.x + 13.0f, p.y + 11.0f),
                      Fade(theme().TextInactive, a), 1.2f);
            p.x += 19.0f;
        }
        Caps(dl, p, s, a);

        // Right of the caption, on the same line: which jailbreak this page
        // launches with, then the link that opens its folder. The pick sticks
        // to the working folder first, then to the tool, then to the default.
        float right = p.x + ImGui::GetContentRegionAvail().x;

        char dir[520];
        if (g_host.OpenUrl && chat::JailbreakFolder(dir, (int)sizeof(dir)))
        {
            const char* linkLabel = "jailbreak";
            const float lw = TextW(g_mono, 11.0f, linkLabel);
            ImVec2 lmn(right - lw - 6.0f, p.y);
            ImGui::SetCursorScreenPos(lmn);
            const bool lclicked = ImGui::InvisibleButton("##jailbreak", ImVec2(lw + 6.0f, 16.0f));
            const bool lhot = ImGui::IsItemHovered();
            Text(dl, g_mono, 11.0f, ImVec2(lmn.x + 3.0f, lmn.y + 2.0f),
                 Fade(lhot ? theme().Accent : theme().TextInactive, a), linkLabel);
            if (lclicked) g_host.OpenUrl(dir);
            right = lmn.x - 10.0f;
        }

        const std::string curJb = JbFor(g_set.tool);
        const std::string jbLabel = std::string("jb  ") + chat::FindJailbreak(curJb).title;
        const float jbW = TextW(g_mono, 11.0f, jbLabel.c_str()) + 26.0f;
        ImVec2 jb0(right - jbW, p.y - 1.0f), jb1(right, p.y + 15.0f);
        ImGui::SetCursorScreenPos(ImVec2(jb0.x - 6.0f, jb0.y - 3.0f));
        ImGui::InvisibleButton("##jbpick", ImVec2(jbW + 12.0f, 22.0f));
        const bool jbHot = ImGui::IsItemHovered();
        const bool jbClicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
        dl->AddRect(jb0, jb1, Fade(jbHot ? theme().Accent : theme().Border, a), 3.0f);

        Text(dl, g_mono, 11.0f, ImVec2(jb0.x + 8.0f, jb0.y + 2.0f),
             Fade(jbHot ? theme().Text : theme().TextInactive, a), jbLabel.c_str());
        dl->AddTriangleFilled(ImVec2(jb1.x - 13.0f, jb0.y + 6.5f), ImVec2(jb1.x - 7.0f, jb0.y + 6.5f),
                              ImVec2(jb1.x - 10.0f, jb0.y + 10.5f), Fade(theme().TextInactive, a));
        // The list is a full-window overlay, not a popup: it has room for what
        // each jailbreak is, and its rows are big enough to hit.
        if (jbClicked)
        {
            chat::JailbreaksRefresh();
            g_jbOpen = true;
        }

        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy(ImVec2(1.0f, 16.0f));
    }

    // Takes what was typed in the folder box. Quotes go (Explorer's "Copy as
    // path" adds them), so does a trailing slash, and an empty box means home,
    // which is what the placeholder promises. A path that is not a folder is
    // refused and left in the box to be fixed, rather than launched into.
    bool TakeFolderPath()
    {
        std::string s = g_folderBuf;
        size_t b = 0;
        while (b < s.size() && (s[b] == ' ' || s[b] == '\t')) b++;
        s = s.substr(b);
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
            s.pop_back();
        if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
        while (s.size() > 3 && (s.back() == '\\' || s.back() == '/')) s.pop_back();
        if (s.empty())
        {
            g_set.folder[0] = 0;
            SetStatus(false, "home folder");
            return true;
        }
        if (s.size() >= sizeof(g_set.folder))
        {
            SetStatus(true, "path is too long");
            return false;
        }
        const DWORD attr = ::GetFileAttributesW(Widen(s.c_str()).c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
        {
            SetStatus(true, "no such folder");
            return false;
        }
        snprintf(g_set.folder, sizeof(g_set.folder), "%s", s.c_str());
        SetStatus(false, "folder set");
        return true;
    }

    // Working folder: the path in a box, Browse beside it.
    void FolderRow(float w)
    {
        const Theme& t = theme();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        float a = PageFade();
        ImVec2 p = ImGui::GetCursorScreenPos();
        const float h = 30.0f, bw = 92.0f, rw = 28.0f;
        // [path box] [clock] [browse], so neither button sits on the other.
        ImVec2 bmn(p.x + w - bw, p.y);
        ImVec2 rmn(bmn.x - 6.0f - rw, p.y), rmx(rmn.x + rw, p.y + h);
        ImVec2 mn = p, mx(rmn.x - 6.0f, p.y + h);
        dl->AddRectFilled(mn, mx, Fade(t.Element, a));
        dl->AddRect(mn, mx, Fade(t.Border, a));
        // The box is a field, not a label: click it and type a path. Enter or a
        // click away takes it, Esc puts the old one back, and an empty box means
        // home, which is what the placeholder promises.
        std::string shown = g_set.folder[0] ? Ellipsize(g_mono, 12.5f, g_set.folder, mx.x - mn.x - 20.0f) : "(home folder)";
        if (!g_folderEdit)
        {
            Text(dl, g_mono, 12.5f, ImVec2(mn.x + 10.0f, mn.y + 8.0f), Fade(g_set.folder[0] ? t.Text : t.TextInactive, a), shown.c_str());
        }
        else
        {
            dl->AddRect(mn, mx, Fade(t.Accent, a));
            ImGui::SetCursorScreenPos(ImVec2(mn.x + 9.0f, mn.y + 4.0f));
            ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(Fade(t.Text, a)));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(1.0f, 2.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushFont(g_mono, 12.5f);
            ImGui::SetNextItemWidth(mx.x - mn.x - 18.0f);
            if (g_folderFocus) { ImGui::SetKeyboardFocusHere(); g_folderFocus = false; }
            const bool enter = ImGui::InputText("##folderpath", g_folderBuf, sizeof(g_folderBuf),
                                                ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            if (enter) g_enterTaken = true;
            const bool esc = ImGui::IsKeyPressed(ImGuiKey_Escape) && (ImGui::IsItemActive() || ImGui::IsItemDeactivated());
            const bool left = ImGui::IsItemDeactivated();
            ImGui::PopFont();
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(2);
            if (esc)
            {
                // Back to the stored path, so whatever the box was saying about
                // it (a refused path, say) goes with it.
                g_folderEdit = false;
                SetStatus(false, "ready");
                g_escTaken = true;
            }
            else if (enter || left)
            {
                if (TakeFolderPath()) g_folderEdit = false;
                else g_folderFocus = true;   // keep the text so it can be fixed
            }
        }
        // The idle box takes a click to start editing, with the path selected so
        // a new one can be typed straight over it.
        if (!g_folderEdit)
        {
            ImGui::SetCursorScreenPos(mn);
            ImGui::InvisibleButton("##folderbox", ImVec2(mx.x - mn.x, h));
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
            {
                snprintf(g_folderBuf, sizeof(g_folderBuf), "%s", g_set.folder);
                g_folderEdit = true;
                g_folderFocus = true;
            }
            else if (ImGui::IsItemHovered()) dl->AddRect(mn, mx, Fade(t.Accent, a));
        }
        // The clock beside the box: the folders opened before, newest first.
        // A path typed once should not have to be typed again.
        const bool haveRecent = g_set.recentN > 0;
        ImGui::SetCursorScreenPos(rmn);
        ImGui::InvisibleButton("##recentfolders", ImVec2(rw, h));
        const bool rhot = ImGui::IsItemHovered() && haveRecent;
        const bool rclick = ImGui::IsItemClicked(ImGuiMouseButton_Left) && haveRecent;
        dl->AddRectFilled(rmn, rmx, Fade(rhot ? t.ElementHover : t.Element, a));
        dl->AddRect(rmn, rmx, Fade(t.Border, a));
        {
            ImVec2 gc((rmn.x + rmx.x) * 0.5f - 0.5f, (rmn.y + rmx.y) * 0.5f);
            DrawGlyph(dl, Glyph::Clock, ImVec2(gc.x - 7.0f, gc.y - 7.0f), ImVec2(gc.x + 7.0f, gc.y + 7.0f),
                      Fade(haveRecent ? (rhot ? t.Text : t.TextInactive) : t.TextInactive, a * (haveRecent ? 1.0f : 0.35f)));
        }
        if (rclick)
        {
            // Under the box, not the clock: the window is only 700 wide, and a list
            // of paths has to fit inside it.
            ImGui::SetNextWindowPos(ImVec2(mn.x, rmx.y + 4.0f));
            ImGui::OpenPopup("##recentfolders");
        }
        // Same stock-popup painting as the file row menu, so the list does not
        // let the page behind it show through.
        ImGui::PushStyleColor(ImGuiCol_PopupBg, Fade(t.Section, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, Fade(t.Border, 1.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 3.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
        if (ImGui::BeginPopup("##recentfolders"))
        {
            for (int i = 0; i < g_set.recentN && i < 5; i++)
            {
                std::string lbl = Ellipsize(g_mono, 12.5f, g_set.recent[i], 420.0f);
                ImGui::PushID(i);
                if (ImGui::Selectable(lbl.c_str()))
                    snprintf(g_set.folder, sizeof(g_set.folder), "%s", g_set.recent[i]);
                ImGui::PopID();
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
        if (WipeButton("##browse", bmn, ImVec2(p.x + w, p.y + h), "Browse", a, false,
                       Glyph::FolderOpen, false, 13.0f) && g_host.PickFolder)
        {
            char out[520];
            if (g_host.PickFolder(out, (int)sizeof(out)))
                snprintf(g_set.folder, sizeof(g_set.folder), "%s", out);
        }
        ImGui::SetCursorScreenPos(p);
        ImGui::Dummy(ImVec2(w, h));
    }

    float Options(ImVec2 o, float W, float y)
    {
        const Theme& t = theme();
        float a = Enter(320.0f) * g_viewAlpha;
        float cw = W - kPad * 2.0f;
        const float h = 100.0f;    // each page: 16 + 30 + 4 + 30, plus 3 x 6px item spacing
        ImGui::SetCursorScreenPos(ImVec2(o.x + kPad, y + (1.0f - a) * 10.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * a);
        ImGui::BeginChild("##options", ImVec2(cw, h), 0,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        float half = (cw - 12.0f) * 0.5f;
        if (BeginPage("p_opencode", ui::Tool_OpenCode, g_set.tool, OptionsPage()))
        {
            PageCaps("WORKING FOLDER", Glyph::Folder);
            FolderRow(cw);
            ImGui::Dummy(ImVec2(1.0f, 4.0f));
            ImGui::BeginChild("##om", ImVec2(half, 30.0f), 0, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
            int idx = 0;
            for (int i = 1; i < (int)g_models.size(); i++)
                if (g_models[i] == g_set.opencodeModel) idx = i;
            if (Dropdown("##ocmodel", &idx, g_modelPtrs.data(), (int)g_modelPtrs.size()))
                snprintf(g_set.opencodeModel, sizeof(g_set.opencodeModel), "%s", idx > 0 ? g_models[idx].c_str() : "");
            ImGui::EndChild();
            ImGui::SameLine(0.0f, 12.0f);
            ImGui::BeginChild("##pm", ImVec2(half, 30.0f), 0, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
            ImGui::SetCursorPosY(5.0f);
            Checkbox(g_modelsReady ? "Plan mode (read-only)" : "Plan mode (loading models)", &g_set.planMode);
            ImGui::EndChild();
            EndPage();
        }
        if (BeginPage("p_claude", ui::Tool_Claude, g_set.tool, OptionsPage()))
        {
            PageCaps("WORKING FOLDER");
            FolderRow(cw);
            ImGui::Dummy(ImVec2(1.0f, 4.0f));
            ImGui::BeginChild("##cm", ImVec2(half, 30.0f), 0, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
            std::vector<const char*> cm = Names(chat::ClaudeModels());
            Dropdown("##claudemodel", &g_set.claudeModel, cm.data(), (int)cm.size());
            ImGui::EndChild();
            ImGui::SameLine(0.0f, 12.0f);
            ImGui::BeginChild("##ae", ImVec2(half, 30.0f), 0, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
            int perm = VMax(0, VMin(g_set.claudePerm, 2));
            if (Dropdown("##claudeperm", &perm, kClaudePermNames, 3)) g_set.claudePerm = perm;
            ImGui::EndChild();
            EndPage();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        (void)t;
        return y + h;
    }

    // ================================================================ status line
    void StatusLine(ImDrawList* dl, ImVec2 o, float W, float y)
    {
        const Theme& t = theme();
        float a = Enter(440.0f);
        g_statusT += Dt();

        int len = (int)strlen(g_status);
        int shown = t.Animations ? VMin(len, (int)(g_statusT * 70.0f)) : len;
        char buf[192]; memcpy(buf, g_status, shown); buf[shown] = 0;

        float size = 12.0f;
        float x = o.x + kPad;
        Text(dl, g_mono, size, ImVec2(x, y), Fade(t.TextInactive, a * 0.7f), ">");
        x += TextW(g_mono, size, "> ");
        Text(dl, g_mono, size, ImVec2(x, y), Fade(g_statusErr ? t.Risky : t.TextInactive, a), buf);
        x += TextW(g_mono, size, buf) + 2.0f;
        dl->AddRectFilled(ImVec2(x, y + 2.0f), ImVec2(x + 6.0f, y + size + 1.0f),
                          Fade(t.TextInactive, a * (0.1f + 0.7f * Blink(1.4f))));

        float vw = TextW(g_mono, size, kVersion);
        Text(dl, g_mono, size, ImVec2(o.x + W - kPad - vw, y), Fade(t.TextInactive, a * 0.6f), kVersion);
    }

    // The launcher body, laid out in a 560x404 box centred in the window so it
    // stays put while the window grows around it.
    void LauncherView(ImDrawList* dl, ImVec2 wo, float W, float H)
    {
        ImVec2 o(floorf(wo.x + (W - kLauncherSize.x) * 0.5f), floorf(wo.y + (H - kLauncherSize.y) * 0.5f));
        float LW = kLauncherSize.x, LH = kLauncherSize.y;

        float y = ToolCards(dl, o, LW, o.y + kBarH + 18.0f);
        Options(o, LW, y + 20.0f);

 // Appearance: the user's own picture behind the page, a picker for it,
 // and how much of it shows through the scrim.
 {
  float ay = o.y + LH - 30.0f - 16.0f - kBtnH - 78.0f;
  DrawGlyph(dl, Glyph::Palette, ImVec2(o.x + kPad, ay - 2.0f), ImVec2(o.x + kPad + 13.0f, ay + 11.0f),
            Fade(theme().TextInactive, Enter(180.0f)), 1.2f);
  Caps(dl, ImVec2(o.x + kPad + 19.0f, ay), "APPEARANCE", Enter(180.0f));
  ay += 18.0f;
  const float rowH = 28.0f, sw = 168.0f;
  const bool has = g_set.bgPath[0] != 0;
  const float bw = LW - kPad * 2.0f - sw - 12.0f - (has ? 38.0f : 0.0f);
  ImVec2 b0(o.x + kPad, ay), b1(b0.x + bw, ay + rowH);
  char base[80] = {};
  if (has)
  {
   const char* nm = g_set.bgPath;
   for (const char* c = g_set.bgPath; *c; c++)
    if (*c == '\\' || *c == '/') nm = c + 1;
   snprintf(base, sizeof(base), "%s", nm);
   // the button centres its label: bite off the tail until it fits
   while (base[0] && TextW(g_body, 13.0f, base) > bw - 26.0f) base[strlen(base) - 1] = 0;
  }
  if (WipeButton("##bgpick", b0, b1, has ? base : "Add background...", 1.0f, false,
   has ? Glyph::Image : Glyph::Palette, false, 13.0f, g_host.PickImage != nullptr) && g_host.PickImage)
  {
   char buf[520] = {};
   if (g_host.PickImage(buf, sizeof(buf)) && buf[0])
   {
    snprintf(g_set.bgPath, sizeof(g_set.bgPath), "%s", buf);
    g_bgFor.clear();
   }
  }
  if (has && WipeButton("##bgclear", ImVec2(b1.x + 8.0f, b0.y), ImVec2(b1.x + 38.0f, b1.y), "",
   1.0f, false, Glyph::Cross, false, 12.0f))
  {
   g_set.bgPath[0] = 0;
   g_bgFor.clear();
  }
  ImGui::SetCursorScreenPos(ImVec2(o.x + LW - kPad - sw, ay + 2.0f));
  ImGui::SetNextItemWidth(sw);
  ImGui::SliderInt("##bgdim", &g_set.bgDim, 0, 100, "%d");
  if (ImGui::IsItemHovered()) ImGui::SetTooltip("how much of the picture shows through");
 }

        float statusY = o.y + LH - 30.0f;
        ImVec2 bmn(o.x + kPad, statusY - 16.0f - kBtnH), bmx(o.x + LW - kPad, statusY - 16.0f);
        float ba = Enter(380.0f);
        bmn.y += (1.0f - ba) * 10.0f; bmx.y += (1.0f - ba) * 10.0f;
        char label[64];
        snprintf(label, sizeof(label), "Launch %s", kCards[g_set.tool].name);
        // A tool that is not on PATH cannot start: dim the button instead of
        // letting the click land on an error the page already spells out.
        auto launch = [&]()
        {
            if (g_set.skipPrompt) DoLaunch();
            else
            {
                g_promptOpen = true;
                g_wantSnapshot = true;
                g_openedStar = g_openedFollow = false;
            }
        };
        if (WipeButton("##launch", bmn, bmx, label, ba, true, Glyph::Rocket, false, 15.0f, g_installed[g_set.tool]) &&
            !g_chatMode)
            launch();
        // Enter launches too: the launcher is one screen with one button, and a
        // path typed into the folder box should not need a trip to the mouse.
        // A field or a popup that has Enter keeps it. Nothing happens while the
        // first-run prompt is up, since Enter there belongs to that overlay.
        if (!g_chatMode && !g_enterTaken && !g_promptOpen && g_installed[g_set.tool] &&
            !ImGui::GetIO().WantTextInput && !ImGui::IsAnyItemActive() &&
            !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) &&
            ImGui::IsKeyPressed(ImGuiKey_Enter, false))
            launch();
        StatusLine(dl, o, LW, statusY);
    }

    // ================================================================ chat: content
    Glyph ToolGlyph(const std::string& n)
    {
        if (n == "Bash" || n == "PowerShell") return Glyph::Terminal;
        if (n == "Read") return Glyph::Eye;
        if (n == "Write" || n == "Edit" || n == "MultiEdit" || n == "NotebookEdit") return Glyph::Code;
        if (n == "Glob" || n == "Grep") return Glyph::Search;
        if (n == "Patch") return Glyph::Code;
        if (n == "List") return Glyph::Folder;
        if (n == "WebFetch" || n == "WebSearch" || n == "Webfetch" || n == "Websearch") return Glyph::Globe;
        if (n == "Task" || n == "Agent") return Glyph::Users;
        if (n == "TodoWrite" || n == "Todowrite" || n == "Todoread") return Glyph::List;
        return Glyph::Wrench;
    }

    // An attachment's thumbnail, uploaded the first time it is drawn and then
    // held on the attachment itself (the host caches by content, so a resend
    // reuses it). 0 while the bytes are not an image the host can read.
    ImTextureID AttThumb(chat::Attachment& at)
    {
        if (!at.tex && g_host.ImageTexture && !at.bytes.empty())
        {
            int w = 0, h = 0;
            at.tex = g_host.ImageTexture(at.bytes.data(), (int)at.bytes.size(), &w, &h);
            at.texW = w; at.texH = h;
        }
        return (ImTextureID)at.tex;
    }

    // Markdown-lite: headings, bullets, quotes and fenced code blocks. Inline
    // **bold** and `code` are styled by RichParagraph.
    std::string CleanInline(const std::string& s)
    {
        std::string o;
        o.reserve(s.size());
        for (size_t i = 0; i < s.size(); i++)
        {
            if (s[i] == '`') continue;
            if ((s[i] == '*' || s[i] == '_') && i + 1 < s.size() && s[i + 1] == s[i]) { i++; continue; }
            o += s[i];
        }
        return o;
    }

    float CodeBlock(ImDrawList* dl, ImVec2 p, float w, const std::string& code, float a, ImGuiID id)
    {
        const Theme& t = theme();
        const float pad = 12.0f, size = 12.5f;
        float th = g_mono->CalcTextSizeA(size, FLT_MAX, w - pad * 2.0f, code.c_str()).y;
        float h = th + pad * 2.0f;
        ImVec2 mn = p, mx(p.x + w, p.y + h);
        dl->AddRectFilled(mn, mx, Fade(t.Element, a));
        dl->AddRect(mn, mx, Fade(t.Border, a));
        Wrapped(dl, g_mono, size, ImVec2(mn.x + pad, mn.y + pad), w - pad * 2.0f, Fade(t.Text, a), code.c_str());

        // Copy, top right.
        bool copied = (g_copiedId == id) && (ImGui::GetTime() - g_copiedAt < 1.4);
        const char* lbl = copied ? "copied" : "copy";
        float lw = TextW(g_mono, 11.0f, lbl);
        ImVec2 bmn(mx.x - lw - 16.0f, mn.y + 6.0f), bmx(mx.x - 6.0f, mn.y + 24.0f);
        ImGui::SetCursorScreenPos(bmn);
        ImGui::PushID((int)id);
        ImGui::InvisibleButton("##copy", ImVec2(bmx.x - bmn.x, bmx.y - bmn.y));
        bool hov = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) { ImGui::SetClipboardText(code.c_str()); g_copiedId = id; g_copiedAt = ImGui::GetTime(); }
        ImGui::PopID();
        dl->AddRectFilled(bmn, bmx, Fade(hov ? t.ElementHover : t.Section, a));
        Text(dl, g_mono, 11.0f, ImVec2(bmn.x + 5.0f, bmn.y + 2.0f), Fade(hov || copied ? t.Text : t.TextInactive, a), lbl);
        return h;
    }

    float Prose(ImDrawList* dl, ImVec2 p, float w, const std::string& text, float a, ImGuiID baseId)
    {
        const Theme& t = theme();
        float y = p.y;
        const float size = 14.0f, lineGap = 5.0f;
        size_t i = 0;
        int codeIndex = 0;
        bool first = true;
        while (i <= text.size())
        {
            size_t nl = text.find('\n', i);
            if (nl == std::string::npos) nl = text.size();
            std::string line = text.substr(i, nl - i);
            i = nl + 1;

            if (line.compare(0, 3, "```") == 0)
            {
                // Collect until the closing fence (or the end, mid-stream).
                std::string code;
                while (i <= text.size())
                {
                    size_t n2 = text.find('\n', i);
                    if (n2 == std::string::npos) n2 = text.size();
                    std::string l2 = text.substr(i, n2 - i);
                    i = n2 + 1;
                    if (l2.compare(0, 3, "```") == 0) break;
                    if (!code.empty()) code += '\n';
                    code += l2;
                    if (n2 >= text.size()) break;
                }
                if (!first) y += 4.0f;
                y += CodeBlock(dl, ImVec2(p.x, y), w, code, a, baseId * 31u + (ImGuiID)(codeIndex++)) + 8.0f;
                first = false;
                continue;
            }

            if (line.empty()) { if (!first) y += 6.0f; if (nl >= text.size()) break; continue; }

            ImFont* f = g_body;
            float sz = size;
            float indent = 0.0f;
            ImU32 col = Fade(t.Text, a);
            std::string body = line;

            size_t hashes = 0;
            while (hashes < body.size() && body[hashes] == '#') hashes++;
            if (hashes > 0 && hashes <= 4 && hashes < body.size() && body[hashes] == ' ')
            {
                f = g_semi; sz = hashes == 1 ? 18.0f : hashes == 2 ? 16.0f : 15.0f;
                body = body.substr(hashes + 1);
                if (!first) y += 6.0f;
            }
            else if (body.size() > 2 && (body[0] == '-' || body[0] == '*') && body[1] == ' ')
            {
                Text(dl, g_body, size, ImVec2(p.x + 4.0f, y), col, "\xE2\x80\xA2");
                indent = 18.0f;
                body = body.substr(2);
            }
            else if (body.size() > 2 && body[0] == '>' && body[1] == ' ')
            {
                body = body.substr(2);
                indent = 14.0f;
                col = Fade(t.TextInactive, a);
            }
            else
            {
                // "12. " numbered lists keep their number, hung like a bullet.
                size_t d = 0;
                while (d < body.size() && body[d] >= '0' && body[d] <= '9') d++;
                if (d > 0 && d + 1 < body.size() && body[d] == '.' && body[d + 1] == ' ')
                {
                    std::string num = body.substr(0, d + 1);
                    Text(dl, g_body, size, ImVec2(p.x, y), Fade(t.TextInactive, a), num.c_str());
                    indent = 22.0f;
                    body = body.substr(d + 2);
                }
            }

            bool rich = body.find('`') != std::string::npos || body.find("**") != std::string::npos ||
                        HasUrl(body);
            ImVec2 lp(p.x + indent, y);
            float lw = w - indent;
            float h = rich ? RichParagraph(dl, f, sz, lp, lw, col, a, body)
                           : Wrapped(dl, f, sz, lp, lw, col, CleanInline(body).c_str());
            if (indent == 14.0f) dl->AddRectFilled(ImVec2(p.x + 2.0f, y), ImVec2(p.x + 4.0f, y + h), Fade(t.Border, a));
            y += h + lineGap;
            first = false;
            if (nl >= text.size()) break;
        }
        return y - p.y;
    }

    // Tool call card: one line collapsed; expands to show the input and result,
    // and opens itself with the agent's choices when it asks permission.
    // An aside, not a card: one dim line while closed, the text once opened, no
    // box, so it never competes with the work below it.
    float ThinkingBlock(ImDrawList* dl, ImVec2 p, float w, chat::Block& b, float a, ImGuiID id)
    {
        const Theme& t = theme();
        const float headH = 22.0f, padL = 20.0f, size = 12.5f;
        ImGui::PushID((int)id);
        ImGui::SetCursorScreenPos(p);
        ImGui::InvisibleButton("##think", ImVec2(w, headH));
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) b.expanded = !b.expanded;
        float hot = Anim(ImGui::GetID("##thot"), ImGui::IsItemHovered() ? 1.0f : 0.0f, 16.0f);
        float ex = Anim(ImGui::GetID("##tex"), b.expanded ? 1.0f : 0.0f, 14.0f);

        float tw = w - padL;
        float bh = b.text.empty() ? 0.0f : g_body->CalcTextSizeA(size, FLT_MAX, tw, b.text.c_str()).y + 2.0f;
        float h = headH + bh * EaseF(Ease::OutCubic, ex);

        // Chevron, then the label; the closed line previews the first line.
        float cy = p.y + headH * 0.5f;
        float ang = ex * 1.5707963f;
        auto R = [&](float lx, float ly) {
            return ImVec2(p.x + 5.0f + lx * cosf(ang) - ly * sinf(ang), cy + lx * sinf(ang) + ly * cosf(ang));
        };
        ImU32 chev = Fade(LerpCol(t.TextInactive, t.Text, hot * 0.7f), a);
        dl->AddLine(R(-2.0f, -3.4f), R(2.0f, 0.0f), chev, 1.2f);
        dl->AddLine(R(2.0f, 0.0f), R(-2.0f, 3.4f), chev, 1.2f);

        Text(dl, g_mono, 10.5f, ImVec2(p.x + 14.0f, cy - 6.0f),
             Fade(t.TextInactive, a * (0.7f + 0.3f * hot)), "THOUGHT");
        float labelW = TextW(g_mono, 10.5f, "THOUGHT") + 10.0f;
        if (ex < 0.5f && !b.text.empty())
        {
            size_t nl = b.text.find('\n');
            std::string preview = Ellipsize(g_mono, 11.5f, b.text.substr(0, nl), tw - labelW);
            Text(dl, g_mono, 11.5f, ImVec2(p.x + padL + labelW, cy - 6.5f),
                 Fade(t.TextInactive, a * (0.62f + 0.15f * hot)), preview.c_str());
        }
        if (ex > 0.01f)
        {
            float ba = a * Clamp01(ex * 1.4f - 0.2f);
            ImVec2 bmn(p.x + padL, p.y + headH + 2.0f);
            dl->PushClipRect(bmn, ImVec2(p.x + w, p.y + h), true);
            Wrapped(dl, g_body, size, bmn, tw, Fade(t.TextInactive, ba * 0.85f), b.text.c_str());
            dl->PopClipRect();
        }
        ImGui::PopID();
        return h;
    }

    // A block that got cut says so in its bottom right corner, over its own
    // text, instead of ending in the middle of a sentence.
    void ClippedHint(ImDrawList* dl, ImVec2 mn, ImVec2 mx, int more, float a, float alpha)
    {
        const Theme& t = theme();
        char buf[48];
        snprintf(buf, sizeof(buf), "%d more line%s", more, more == 1 ? "" : "s");
        float tw = TextW(g_mono, 10.5f, buf) + 12.0f;
        ImVec2 bmx(mx.x - 12.0f, mx.y - 4.0f), bmn(bmx.x - tw, bmx.y - 15.0f);
        dl->AddRectFilled(bmn, bmx, Fade(t.Section, alpha), 4.0f);
        Text(dl, g_mono, 10.5f, ImVec2(bmn.x + 6.0f, bmn.y + 2.0f), Fade(t.TextInactive, alpha * 0.9f), buf);
    }
    struct DiffRow
    {
        int kind;                 // -1 gone, 0 same, 1 new
        std::string text;
        int hi0 = 0, hi1 = 0;     // the bytes that changed within the line
    };

    // Line diff for an edit: matching lines are context, the rest are shown
    // as removed and added. A big pair of blocks gives up on the O(n*m)
    // table and is shown as one removal followed by one addition.
    void DiffRows(const std::string& before, const std::string& after, std::vector<DiffRow>& out)
    {
        auto split = [](const std::string& s) {
            std::vector<std::string> v;
            size_t i = 0;
            while (i <= s.size())
            {
                size_t j = s.find('\n', i);
                if (j == std::string::npos) j = s.size();
                v.push_back(s.substr(i, j - i));
                i = j + 1;
            }
            if (!v.empty() && v.back().empty()) v.pop_back();
            return v;
        };
        std::vector<std::string> A = split(before), B = split(after);
        while (!A.empty() && !B.empty() && A.back() == B.back()) { A.pop_back(); B.pop_back(); }
        size_t lead = 0;
        while (lead < A.size() && lead < B.size() && A[lead] == B[lead]) lead++;
        const size_t n = A.size() - lead, m = B.size() - lead;
        for (size_t i = 0; i < lead; i++) out.push_back({ 0, A[i] });
        if (n * m > 20000 || n > 400 || m > 400)
        {
            for (size_t i = lead; i < A.size(); i++) out.push_back({ -1, A[i] });
            for (size_t j = lead; j < B.size(); j++) out.push_back({ 1, B[j] });
            return;
        }
        const size_t W = m + 1;
        std::vector<int> L((n + 1) * W, 0);
        for (size_t i = n; i-- > 0;)
            for (size_t j = m; j-- > 0;)
                L[i * W + j] = A[lead + i] == B[lead + j] ? L[(i + 1) * W + j + 1] + 1
                                                         : VMax(L[(i + 1) * W + j], L[i * W + j + 1]);
        size_t i = 0, j = 0;
        while (i < n || j < m)
        {
            if (i < n && j < m && A[lead + i] == B[lead + j])
            {
                out.push_back({ 0, A[lead + i] });
                i++; j++;
            }
            // Ties go to the removal, so a rewritten block shows the old
            // lines first and then the new ones.
            else if (j < m && (i == n || L[i * W + j + 1] > L[(i + 1) * W + j]))
                out.push_back({ 1, B[lead + j++] });
            else
                out.push_back({ -1, A[lead + i++] });
        }
        // Pair the lines a rewrite replaced and mark the bytes that differ,
        // so a one-word edit lights up that word instead of the whole line.
        auto charStart = [](const std::string& s, size_t i) {
            while (i > 0 && i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
            return i;
        };
        auto charEnd = [](const std::string& s, size_t i) {
            while (i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
            return i;
        };
        for (size_t i = 0; i < out.size();)
        {
            if (out[i].kind != -1) { i++; continue; }
            size_t j = i; while (j < out.size() && out[j].kind == -1) j++;
            size_t k = j; while (k < out.size() && out[k].kind == 1) k++;
            size_t pairs = (j - i) < (k - j) ? (j - i) : (k - j);
            for (size_t q = 0; q < pairs; q++)
            {
                DiffRow& old = out[i + q];
                DiffRow& neu = out[j + q];
                size_t lim = old.text.size() < neu.text.size() ? old.text.size() : neu.text.size(), p = 0, s = 0;
                while (p < lim && old.text[p] == neu.text[p]) p++;
                while (s < lim - p && old.text[old.text.size() - 1 - s] == neu.text[neu.text.size() - 1 - s]) s++;
                if (p == 0 && s == 0) continue;                     // nothing in common
                size_t o1 = charEnd(old.text, old.text.size() - s);
                size_t n1 = charEnd(neu.text, neu.text.size() - s);
                size_t o0 = charStart(old.text, p), n0 = charStart(neu.text, p);
                // A span that is most of the line says nothing the row tint
                // does not already say.
                if (o1 > o0 && (o1 - o0) * 10 < old.text.size() * 7) { old.hi0 = (int)o0; old.hi1 = (int)o1; }
                if (n1 > n0 && (n1 - n0) * 10 < neu.text.size() * 7) { neu.hi0 = (int)n0; neu.hi1 = (int)n1; }
            }
            i = k;
        }
    }

    // Draws the rows and returns the height they took. Rows past the cap are
    // summed up in one dim line instead of scrolling inside the card.
    float DiffView(ImDrawList* dl, ImVec2 p, float w, const std::vector<DiffRow>& rows, float a, float alpha)
    {
        const Theme& t = theme();
        const float lineH = 16.5f, maxH = 260.0f, pad = 12.0f;
        int fit = (int)(maxH / lineH);
        int shown = VMin((int)rows.size(), fit);
        bool more = shown < (int)rows.size();
        if (more) shown--;
        float y = p.y;
        ImU32 addC = Fade(IM_COL32(122, 208, 143, 255), alpha);
        ImU32 delC = Fade(IM_COL32(226, 116, 116, 255), alpha);
        for (int k = 0; k < shown; k++)
        {
            const DiffRow& r = rows[k];
            ImU32 c = r.kind > 0 ? addC : r.kind < 0 ? delC : Fade(t.TextInactive, alpha);
            if (r.kind != 0)
                dl->AddRectFilled(ImVec2(p.x - 6.0f, y), ImVec2(p.x + w + 6.0f, y + lineH),
                                  Fade(r.kind > 0 ? IM_COL32(122, 208, 143, 255) : IM_COL32(226, 116, 116, 255),
                                       alpha * 0.10f));
            Text(dl, g_mono, 11.5f, ImVec2(p.x + 2.0f, y + 2.0f), c, r.kind > 0 ? "+" : r.kind < 0 ? "-" : " ");
            std::string line = Ellipsize(g_mono, 11.5f, r.text, w - 18.0f);
            if (r.hi1 > r.hi0 && line == r.text)
            {
                // The changed bytes, a shade stronger than the row's tint.
                float x0 = p.x + 14.0f + TextW(g_mono, 11.5f, r.text.c_str(), r.text.c_str() + r.hi0);
                float x1 = p.x + 14.0f + TextW(g_mono, 11.5f, r.text.c_str(), r.text.c_str() + r.hi1);
                dl->AddRectFilled(ImVec2(x0 - 1.0f, y + 1.0f), ImVec2(x1 + 1.0f, y + lineH - 1.0f),
                                  Fade(r.kind > 0 ? IM_COL32(122, 208, 143, 255) : IM_COL32(226, 116, 116, 255),
                                       alpha * 0.26f), 2.0f);
            }
            Text(dl, g_mono, 11.5f, ImVec2(p.x + 14.0f, y + 2.0f), c, line.c_str());
            y += lineH;
        }
        if (more)
        {
            char buf[64];
            snprintf(buf, sizeof(buf), "%d more line%s", (int)rows.size() - shown, rows.size() - shown == 1 ? "" : "s");
            Text(dl, g_mono, 11.0f, ImVec2(p.x + 14.0f, y + 2.0f), Fade(t.TextInactive, alpha * 0.8f), buf);
            y += lineH;
        }
        (void)pad;
        return y - p.y;
    }
    float ToolCard(ImDrawList* dl, ImVec2 p, float w, chat::Block& b, float a, ImGuiID id)
    {
        const Theme& t = theme();
        const float headH = 34.0f;
        bool pending = (b.perm == chat::Perm::Pending);
        ImGui::PushID((int)id);

        // Header (click to expand).
        ImGui::SetCursorScreenPos(p);
        ImGui::InvisibleButton("##hdr", ImVec2(w, headH));
        bool hov = ImGui::IsItemHovered();
        // A card that is still asking cannot be folded: folding it hides the
        // only Allow button there is, and the question looks stuck.
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !pending) b.expanded = !b.expanded;
        float hot = Anim(ImGui::GetID("##hot"), hov ? 1.0f : 0.0f, 16.0f);
        float ex = Anim(ImGui::GetID("##ex"), b.expanded ? 1.0f : 0.0f, 14.0f);

        // Body content, measured first so the card can animate open to it.
        const float pad = 12.0f, csz = 12.0f;
        float innerW = w - pad * 2.0f;
        std::string detail = b.detail.empty() ? b.summary : b.detail;
        float dh = detail.empty() ? 0.0f : g_mono->CalcTextSizeA(csz, FLT_MAX, innerW, detail.c_str()).y;
        // An edit or a write is shown as its diff, under the file name.
        std::vector<DiffRow> drows;
        if (!b.diffNew.empty() || !b.diffOld.empty()) DiffRows(b.diffOld, b.diffNew, drows);
        const float dlh = 16.5f;
        float difH = drows.empty() ? 0.0f : VMin((float)drows.size(), floorf(260.0f / dlh)) * dlh;
        float rh = b.result.empty() ? 0.0f : g_mono->CalcTextSizeA(csz, FLT_MAX, innerW, b.result.c_str()).y;
        const float maxPart = 260.0f;
        // Heights before the cut, so a clipped block can say how much more
        // it holds instead of just stopping mid-sentence.
        float dhFull = dh, rhFull = rh;
        dh = VMin(dh, maxPart); rh = VMin(rh, maxPart);
        const float cLineH = g_mono->CalcTextSizeA(csz, FLT_MAX, 0.0f, "M").y;
        int dhMore = dhFull > dh + 0.5f ? (int)ceilf((dhFull - dh) / VMax(1.0f, cLineH)) : 0;
        int rhMore = rhFull > rh + 0.5f ? (int)ceilf((rhFull - rh) / VMax(1.0f, cLineH)) : 0;
        // Permission buttons wrap, so an agent that offers four choices (allow
        // once / always, deny once / always) still fits inside the card instead
        // of spilling past its right edge.
        auto PermButtonW = [&](const chat::PermOption& po) {
            return VMin(innerW, VMax(96.0f, TextW(g_body, 13.0f, po.name.c_str()) + 50.0f));
        };
        int permRows = 1;
        if (pending && !b.permOptions.empty())
        {
            float used = 0.0f;
            for (const auto& po : b.permOptions)
            {
                float bw = PermButtonW(po);
                if (used > 0.0f && used + 8.0f + bw > innerW) { permRows++; used = 0.0f; }
                used += (used > 0.0f ? 8.0f : 0.0f) + bw;
            }
        }
        float permH = pending ? 78.0f + (float)(permRows - 1) * 36.0f : 0.0f;
        float bodyH = pad + (dh > 0 ? dh + 10.0f : 0.0f) + (difH > 0 ? difH + 10.0f : 0.0f) +
                       (rh > 0 ? 16.0f + rh + 10.0f : 0.0f) + permH;
        float h = headH + bodyH * EaseF(Ease::OutCubic, ex);

        ImVec2 mn = p, mx(p.x + w, p.y + h);
        float pulse = pending ? 0.5f + 0.5f * sinf((float)ImGui::GetTime() * 4.0f) : 0.0f;
        dl->AddRectFilled(mn, mx, Fade(LerpCol(t.Section, t.Element, hot * 0.6f), a));
        ImU32 border = pending ? LerpCol(Lighten(t.Border, 0.3f), t.Accent, pulse) : LerpCol(t.Border, Lighten(t.Border, 0.2f), hot);
        dl->AddRect(mn, mx, Fade(border, a));

        // Status mark.
        ImVec2 sc(mn.x + 17.0f, mn.y + headH * 0.5f);
        if (pending)                DrawGlyph(dl, Glyph::Info, ImVec2(sc.x - 7, sc.y - 7), ImVec2(sc.x + 7, sc.y + 7), Fade(t.Accent, a));
        else if (!b.done)           Spinner(dl, sc, 5.5f, Fade(t.Text, a));
        else if (b.error || b.perm == chat::Perm::Denied)
                                    DrawGlyph(dl, Glyph::Cross, ImVec2(sc.x - 6, sc.y - 6), ImVec2(sc.x + 6, sc.y + 6), Fade(t.Risky, a));
        else                        DrawGlyph(dl, Glyph::Check, ImVec2(sc.x - 6, sc.y - 6), ImVec2(sc.x + 6, sc.y + 6), Fade(t.TextInactive, a));

        float x = mn.x + 34.0f;
        DrawGlyph(dl, ToolGlyph(b.toolName), ImVec2(x, sc.y - 7.0f), ImVec2(x + 14.0f, sc.y + 7.0f), Fade(t.TextInactive, a));
        x += 22.0f;
        Text(dl, g_body, 13.5f, ImVec2(x, sc.y - 8.0f), Fade(t.Text, a), b.toolName.c_str());
        x += TextW(g_body, 13.5f, b.toolName.c_str()) + 10.0f;

        const char* tag = b.perm == chat::Perm::Allowed ? "allowed" : b.perm == chat::Perm::Denied ? "denied" : "";
        float tagW = tag[0] ? TextW(g_mono, 11.0f, tag) + 12.0f : 0.0f;
        float chevX = mx.x - 20.0f;
        std::string sum = Ellipsize(g_mono, 12.0f, b.summary, chevX - 10.0f - tagW - x);
        Text(dl, g_mono, 12.0f, ImVec2(x, sc.y - 7.0f), Fade(t.TextInactive, a), sum.c_str());
        if (tag[0])
            Text(dl, g_mono, 11.0f, ImVec2(chevX - 10.0f - tagW + 6.0f, sc.y - 6.0f),
                 Fade(b.perm == chat::Perm::Denied ? t.Risky : t.TextInactive, a), tag);

        // Chevron: right when closed, down when open, and gone while the card is
        // asking - there is nothing to open or close until the answer is in.
        if (!pending)
        {
            float ang = ex * 1.5707963f;
            auto R = [&](float lx, float ly) { return ImVec2(chevX + lx * cosf(ang) - ly * sinf(ang), sc.y + lx * sinf(ang) + ly * cosf(ang)); };
            dl->AddLine(R(-2.5f, -4.5f), R(2.5f, 0.0f), Fade(t.TextInactive, a), 1.3f);
            dl->AddLine(R(2.5f, 0.0f), R(-2.5f, 4.5f), Fade(t.TextInactive, a), 1.3f);
        }

        // Body, revealed as the card opens.
        if (ex > 0.01f)
        {
            ImVec2 bmn(mn.x + 1.0f, mn.y + headH), bmx(mx.x - 1.0f, mx.y - 1.0f);
            dl->PushClipRect(bmn, bmx, true);
            float by = mn.y + headH;
            dl->AddLine(ImVec2(mn.x, by), ImVec2(mx.x, by), Fade(t.Border, a));
            by += pad;
            float ba = a * Clamp01(ex * 1.4f - 0.2f);
            if (dh > 0)
            {
                dl->PushClipRect(ImVec2(mn.x, by), ImVec2(mx.x, by + dh), true);
                Wrapped(dl, g_mono, csz, ImVec2(mn.x + pad, by), innerW, Fade(t.TextInactive, ba), detail.c_str());
                if (dhMore > 0) ClippedHint(dl, ImVec2(mn.x, by), ImVec2(mx.x, by + dh), dhMore, a, ba);
                dl->PopClipRect();
                by += dh + 10.0f;
            }
            if (difH > 0)
            {
                dl->PushClipRect(ImVec2(mn.x, by), ImVec2(mx.x, by + difH), true);
                DiffView(dl, ImVec2(mn.x + pad + 6.0f, by), innerW - 12.0f, drows, a, ba);
                dl->PopClipRect();
                by += difH + 10.0f;
            }
            if (rh > 0)
            {
                Caps(dl, ImVec2(mn.x + pad, by), b.error ? "ERROR" : "RESULT", ba);
                // The whole output goes to the clipboard, not the rows the card
                // could show: a build log is worth pasting in one piece.
                if (ex > 0.6f)
                {
                    ImGuiID cid = ImGui::GetID("##tcopy");
                    bool flash = (g_copiedId == cid) && (ImGui::GetTime() - g_copiedAt < 1.4);
                    const char* clbl = flash ? "copied" : "copy";
                    float clw = TextW(g_mono, 10.5f, clbl);
                    ImVec2 cmn(mx.x - pad - clw - 14.0f, by - 3.0f), cmx(mx.x - pad, by + 15.0f);
                    ImGui::SetCursorScreenPos(cmn);
                    ImGui::PushID((int)id);
                    ImGui::InvisibleButton("##tcopy", ImVec2(cmx.x - cmn.x, cmx.y - cmn.y));
                    bool ch = ImGui::IsItemHovered();
                    if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
                    {
                        const std::string& whole = b.full.empty() ? b.result : b.full;
                        ImGui::SetClipboardText(whole.c_str());
                        g_copiedId = cid;
                        g_copiedAt = ImGui::GetTime();
                    }
                    ImGui::PopID();
                    dl->AddRectFilled(cmn, cmx, Fade(ch ? t.ElementHover : t.Section, ba), 8.0f);
                    Text(dl, g_mono, 10.5f, ImVec2(cmn.x + 7.0f, cmn.y + 1.0f),
                         Fade(ch || flash ? t.Text : t.TextInactive, ba), clbl);
                }
                by += 16.0f;
                dl->PushClipRect(ImVec2(mn.x, by), ImVec2(mx.x, by + rh), true);
                Wrapped(dl, g_mono, csz, ImVec2(mn.x + pad, by), innerW, Fade(b.error ? t.Risky : t.Text, ba), b.result.c_str());
                // Rows the 3000-character cap dropped count toward the cut too.
                int rhCut = rhMore + b.cutLines;
                if (rhCut > 0) ClippedHint(dl, ImVec2(mn.x, by), ImVec2(mx.x, by + rh), rhCut, a, ba);
                dl->PopClipRect();
                by += rh + 10.0f;
            }
            dl->PopClipRect();

            if (pending && ex > 0.6f)
            {
                char q[160];
                snprintf(q, sizeof(q), "Allow %s to use %s?", AgentName(), b.toolName.c_str());
                Text(dl, g_body, 13.5f, ImVec2(mn.x + pad, by), Fade(t.Text, ba), q);
                if (!b.permText.empty())
                {
                    std::string pt = Ellipsize(g_body, 12.5f, b.permText, innerW);
                    Text(dl, g_body, 12.5f, ImVec2(mn.x + pad, by + 18.0f), Fade(t.TextInactive, ba), pt.c_str());
                }
                // One button per choice the agent offers; the first "allow" is primary.
                const float bh2 = 28.0f;
                float bx = mn.x + pad, byy = by + 40.0f;
                bool primaryUsed = false;
                int picked = -1;
                for (int oi = 0; oi < (int)b.permOptions.size(); oi++)
                {
                    const chat::PermOption& po = b.permOptions[oi];
                    bool allowKind = po.kind.compare(0, 5, "allow") == 0;
                    bool primary = allowKind && !primaryUsed;
                    primaryUsed |= primary;
                    float bw = PermButtonW(po);
                    if (bx > mn.x + pad && bx + bw > mn.x + pad + innerW)
                    {
                        bx = mn.x + pad;
                        byy += bh2 + 8.0f;
                    }
                    char bid[24]; snprintf(bid, sizeof(bid), "##perm%d", oi);
                    if (WipeButton(bid, ImVec2(bx, byy), ImVec2(bx + bw, byy + bh2), po.name.c_str(), ba, primary,
                                   allowKind ? Glyph::Check : Glyph::Cross, false, 13.0f))
                        picked = oi;
                    bx += bw + 8.0f;
                }
                if (picked >= 0) chat::Respond(b.permId, picked);
            }
        }

        ImGui::PopID();
        return h;
    }

    // "working" / "thinking" with three dots that rise in turn.
    float Working(ImDrawList* dl, ImVec2 p, float a, bool thinking)
    {
        const Theme& t = theme();
        for (int i = 0; i < 3; i++)
        {
            float ph = (float)ImGui::GetTime() * 5.0f - i * 0.7f;
            float k = 0.5f + 0.5f * sinf(ph);
            dl->AddRectFilled(ImVec2(p.x + i * 9.0f, p.y + 7.0f - k * 3.0f), ImVec2(p.x + i * 9.0f + 5.0f, p.y + 12.0f - k * 3.0f),
                              Fade(t.Text, a * (0.35f + 0.65f * k)));
        }
        Text(dl, g_mono, 12.0f, ImVec2(p.x + 34.0f, p.y + 2.0f), Fade(t.TextInactive, a), thinking ? "thinking" : "working");
        return 22.0f;
    }

    // The scrolling area spans the main pane (so its scrollbar sits at the
    // edge); the conversation is a `colW` column centred in it.
    // Measured heights of the transcript rows. A chat is laid out once and then
    // only the rows inside the viewport are measured again, so a thousand
    // messages cost what a dozen do. A row is re-measured when its width or its
    // content moves: text pointers are stable while a block streams, and a
    // grown string either keeps its buffer or news one, so both are in the key.
    struct RowH
    {
        uint64_t fp = 0;
        float w = -1.0f;
        float h = 0.0f;
    };
    std::vector<RowH> g_rowH;
    std::string g_rowHSession;
    // 0..1: how far the transcript is scrolled away from the newest message.
    // Drives the jump-to-latest pill.
    float g_away = 0.0f;
    float g_awayV = 0.0f;

    uint64_t RowFingerprint(const chat::Message& m)
    {
        uint64_t h = 1469598103934665603ull;
        auto mix = [&h](uint64_t v) { h ^= v; h *= 1099511628211ull; h ^= h >> 29; };
        mix((uint64_t)(uintptr_t)m.text.data());
        mix(m.text.size());
        mix((uint64_t)m.role);
        mix(m.blocks.size());
        mix(m.attachments.size());
        for (const auto& b : m.blocks)
        {
            mix((uint64_t)b.kind);
            mix((uint64_t)(uintptr_t)b.text.data());
            mix(b.text.size());
            mix((uint64_t)(uintptr_t)b.result.data());
            mix(b.result.size());
            mix((uint64_t)(uintptr_t)b.detail.data());
            mix(b.detail.size());
            mix((uint64_t)(uintptr_t)b.summary.data());
            mix(b.summary.size());
            mix((uint64_t)(uintptr_t)b.permText.data());
            mix(b.permText.size());
            mix(b.permOptions.size());
            for (const auto& po : b.permOptions)
            {
                mix((uint64_t)(uintptr_t)po.name.data());
                mix(po.name.size());
            }
            mix((uint64_t)b.expanded | ((uint64_t)b.done << 1) | ((uint64_t)b.error << 2) | ((uint64_t)b.perm << 3));
        }
        return h;
    }

    // Defined below; Messages() uses it to re-run a failed turn.
    void Submit(const std::string& msg, const std::vector<chat::Attachment>& atts);

    // Runs the last prompt again - a fresh session when the agent is gone, the
    // same one when only the turn failed. The chip under a dead or failed turn
    // and the palette's row both come through here.
    void RetryPrompt(chat::State& st);
    bool CanRetry(chat::State& st);

    void Messages(ImVec2 mn, ImVec2 mx, float viewA, float colW)
    {
        const Theme& t = theme();
        chat::State& st = chat::Get();

        ImGui::SetCursorScreenPos(mn);
        // The scrollbar is a hint, not furniture: it rests faint and comes up
        // to full strength while the list is under the pointer.
        float sbHot = Anim(ImGui::GetID("##sbfade"), ImGui::IsMouseHoveringRect(mn, mx) ? 1.0f : 0.0f, 9.0f);
        float sbA = 0.22f + 0.78f * sbHot;
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImGui::ColorConvertU32ToFloat4(WithAlpha(t.Border, sbA)));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ImGui::ColorConvertU32ToFloat4(WithAlpha(Lighten(t.Border, 0.2f), VMax(sbA, 0.75f))));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ImGui::ColorConvertU32ToFloat4(t.TextInactive));
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        ImGui::BeginChild("##msgs", ImVec2(mx.x - mn.x, mx.y - mn.y), 0, ImGuiWindowFlags_NoBackground);
        bool stick = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 30.0f;
        // A resize re-wraps the text and changes how much of it fits, which
        // leaves a view that was pinned to the bottom short of it - the newest
        // card ends up clipped behind the composer and a `latest` pill appears
        // at it. Whoever was at the bottom stays there.
        static ImVec2 lastSize(0.0f, 0.0f);
        static bool lastStick = true;
        ImVec2 size = ImGui::GetWindowSize();
        bool resized = size.x != lastSize.x || size.y != lastSize.y;
        lastSize = size;
        if (resized && lastStick) g_forceScroll = true;
        lastStick = stick;

        ImDrawList* dl = ImGui::GetWindowDrawList();
        float full = ImGui::GetWindowWidth();
        float w = VMin(colW, full - 28.0f);                     // room for the scrollbar
        ImVec2 o = ImGui::GetCursorScreenPos();
        o.x = floorf(ImGui::GetWindowPos().x + (full - w) * 0.5f);
        float dt = Dt();

        ImGui::SetCursorScreenPos(o);
        ImGui::Dummy(ImVec2(w, 14.0f));

        if (g_rowHSession != st.sessionId) { g_rowH.clear(); g_rowHSession = st.sessionId; g_away = 0.0f; }
        if (g_rowH.size() < st.msgs.size()) g_rowH.resize(st.msgs.size());
        // The window's clip rect is the viewport; rows well outside it keep
        // their measured height and are not laid out at all.
        const ImVec2 clipMin = dl->GetClipRectMin(), clipMax = dl->GetClipRectMax();
        const float kSlack = 240.0f;

        // Jump-to-latest pill. Its button is submitted before the rows so it
        // keeps the click when a card happens to sit under it; the pill itself
        // is drawn last, after the rows, so it lands on top of them.
        ImVec2 pillMn(0.0f, 0.0f), pillMx(0.0f, 0.0f);
        bool pillHot = false;
        bool pillAway = g_away > 0.01f;
        if (pillAway)
        {
            const float pw = 88.0f, ph = 28.0f;
            pillMn = ImVec2(floorf(o.x + (w - pw) * 0.5f),
                            floorf(mx.y - 12.0f - ph + (1.0f - EaseF(Ease::OutCubic, g_away)) * 8.0f));
            pillMx = ImVec2(pillMn.x + pw, pillMn.y + ph);
            ImGui::SetCursorScreenPos(pillMn);
            ImGui::InvisibleButton("##latest", ImVec2(pw, ph));
            pillHot = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) g_forceScroll = true;
            ImGui::SetCursorScreenPos(o);
        }

        // Search the transcript. A turn is kept when any of its messages or
        // blocks mentions the query; its prompt stays with it, because the
        // answer alone is rarely what you were looking for.
        std::vector<char> hide(st.msgs.size(), 0);
        int turnHits = 0, turnCount = 0;
        for (size_t i = 0; i < st.msgs.size(); i++)
            if (i == 0 || st.msgs[i].role == chat::Message::User) turnCount++;
        if (g_findOn && g_findQ[0])
        {
            auto mentions = [&](const chat::Message& m) {
                if (HasNoCase(m.text, g_findQ)) return true;
                for (const auto& b : m.blocks)
                {
                    if (b.kind == chat::Block::Thinking) continue;
                    if (HasNoCase(b.text, g_findQ) || HasNoCase(b.summary, g_findQ) ||
                        HasNoCase(b.result, g_findQ) || HasNoCase(b.detail, g_findQ)) return true;
                }
                return false;
            };
            size_t i = 0;
            const size_t n = st.msgs.size();
            while (i < n)
            {
                size_t j = i + 1;
                while (j < n && st.msgs[j].role != chat::Message::User) j++;
                bool hit = false;
                for (size_t k = i; k < j && !hit; k++) hit = mentions(st.msgs[k]);
                if (hit) turnHits++;
                else for (size_t k = i; k < j; k++) hide[k] = 1;
                i = j;
            }
        }

        for (size_t mi = 0; mi < st.msgs.size(); mi++)
        {
            if (hide[mi]) continue;
            chat::Message& m = st.msgs[mi];
            m.appear = theme().Animations ? Approach(m.appear, 1.0f, 9.0f, dt) : 1.0f;
            float e = EaseF(Ease::OutCubic, m.appear);
            float a = e * viewA;
            ImVec2 p = ImGui::GetCursorScreenPos();
            p.y += (1.0f - e) * 10.0f;
            float h = 0.0f;

            RowH& rh = g_rowH[mi];
            uint64_t fp = RowFingerprint(m);
            // The last row can grow a retry chip once the turn settles, which
            // the message itself does not record.
            if (mi + 1 == st.msgs.size()) fp ^= (0x9E3779B1ull * (st.busy ? 3ull : 1ull)) ^ (st.ready ? 0x85EBCA6Bull : 0ull);
            if (rh.h > 0.0f && rh.w == w && rh.fp == fp &&
                (p.y + rh.h + 16.0f < clipMin.y - kSlack || p.y > clipMax.y + kSlack))
            {
                ImGui::Dummy(ImVec2(w, rh.h + 16.0f));
                continue;
            }

            if (m.role == chat::Message::User)
            {
                // A full-width block across the column, the way an agent harness
                // shows the prompt a turn answers.
                const float pad = 14.0f, size = 14.0f;
                float tw = w - pad * 2.0f;
                ImVec2 ts = g_body->CalcTextSizeA(size, FLT_MAX, tw, m.text.c_str());
                // The images it went out with, as thumbnails above the words they
                // were pasted to explain. Four fit; the rest are a count.
                const int kThumbs = 4;
                const float thumbBox = 46.0f;
                int shownAtt = (int)m.attachments.size();
                if (shownAtt > kThumbs) shownAtt = kThumbs;
                float extra = shownAtt > 0 ? thumbBox + 10.0f : 0.0f;
                float bh = VMax(ts.y, size) + pad * 2.0f - 2.0f + extra;
                ImVec2 bmn(o.x, p.y), bmx(o.x + w, p.y + bh);
                dl->AddRectFilled(bmn, bmx, Fade(t.Element, a));
                dl->AddRect(bmn, bmx, Fade(Lighten(t.Border, 0.15f), a));
                if (shownAtt > 0)
                {
                    float tx = bmn.x + pad, ty = bmn.y + pad - 1.0f;
                    for (int ai = 0; ai < shownAtt; ai++)
                    {
                        chat::Attachment& at = m.attachments[ai];
                        ImTextureID tex = AttThumb(at);
                        float bw2 = thumbBox, bh2 = thumbBox;
                        if (at.texW > 0 && at.texH > 0)
                        {
                            if (at.texW >= at.texH) bh2 = thumbBox * (float)at.texH / (float)at.texW;
                            else                    bw2 = thumbBox * (float)at.texW / (float)at.texH;
                        }
                        ImVec2 t0(tx, ty + (thumbBox - bh2) * 0.5f), t1(t0.x + bw2, t0.y + bh2);
                        if (tex) dl->AddImage(tex, t0, t1);
                        else dl->AddRectFilled(t0, t1, Fade(t.Border, a * 0.6f));
                        tx += bw2 + 6.0f;
                    }
                    if ((int)m.attachments.size() > shownAtt)
                    {
                        char more[16];
                        snprintf(more, sizeof(more), "+%d", (int)m.attachments.size() - shownAtt);
                        Text(dl, g_mono, 11.0f, ImVec2(tx + 1.0f, ty + thumbBox * 0.5f - 7.0f), Fade(t.TextInactive, a), more);
                    }
                }
                Wrapped(dl, g_body, size, ImVec2(bmn.x + pad, bmn.y + pad - 1.0f + extra), tw, Fade(t.Text, a), m.text.c_str());
                h = bh;
            }
            else if (m.role == chat::Message::Notice)
            {
                float tw = TextW(g_mono, 11.5f, m.text.c_str());
                if (tw > w) tw = w;
                float x = o.x + (w - tw) * 0.5f;
                h = Wrapped(dl, g_mono, 11.5f, ImVec2(x, p.y), w, Fade(m.error ? t.Risky : t.TextInactive, a), m.text.c_str());

                // A failed turn is a notice, so the prompt that produced it is
                // the nearest user message above: offer to run it again.
                if (m.error && mi + 1 == st.msgs.size() && st.ready && !st.busy)
                {
                    int src = -1;
                    for (size_t k = mi; k > 0; k--)
                        if (st.msgs[k - 1].role == chat::Message::User) { src = (int)(k - 1); break; }
                    if (src >= 0)
                    {
                        const char* lbl = "retry";
                        const float bw = 68.0f, bhh = 24.0f;
                        ImVec2 bmn(floorf(o.x + (w - bw) * 0.5f), p.y + h + 8.0f), bmx(bmn.x + bw, p.y + h + 8.0f + bhh);
                        ImGui::SetCursorScreenPos(bmn);
                        ImGui::PushID((int)mi);
                        ImGui::InvisibleButton("##retry", ImVec2(bw, bhh));
                        bool hot = ImGui::IsItemHovered();
                        bool hit = ImGui::IsItemClicked(ImGuiMouseButton_Left);
                        ImGui::PopID();
                        if (hit) RetryPrompt(st);
                        dl->AddRectFilled(bmn, bmx, Fade(hot ? t.ElementHover : t.Element, a), 12.0f);
                        dl->AddRect(bmn, bmx, Fade(LerpCol(t.Border, t.TextInactive, hot ? 0.5f : 0.0f), a), 12.0f);
                        Text(dl, g_mono, 11.5f,
                             ImVec2(floorf(bmn.x + (bw - TextW(g_mono, 11.5f, lbl)) * 0.5f), bmn.y + 5.0f),
                             Fade(hot ? t.Text : t.TextInactive, a), lbl);
                        h += 8.0f + bhh;
                    }
                }
            }
            else
            {
                // Assistant turn: a small label, then its blocks in order.
                std::string who = AgentName();
                for (auto& c : who) c = (char)toupper((unsigned char)c);
                Caps(dl, ImVec2(o.x, p.y), who.c_str(), a);
                float y = p.y + 18.0f;
                for (size_t bi = 0; bi < m.blocks.size(); bi++)
                {
                    chat::Block& b = m.blocks[bi];
                    ImGuiID id = (ImGuiID)(mi * 131 + bi + 1);
                    if (b.kind == chat::Block::Text)
                    {
                        if (b.text.empty()) continue;
                        y += Prose(dl, ImVec2(o.x, y), w, b.text, a, id) + 4.0f;
                    }
                    else if (b.kind == chat::Block::Thinking)
                    {
                        if (b.text.empty()) continue;
                        y += ThinkingBlock(dl, ImVec2(o.x, y), w, b, a, id) + (b.expanded ? 8.0f : 2.0f);
                    }
                    else if (b.kind == chat::Block::Tool)
                        y += ToolCard(dl, ImVec2(o.x, y), w, b, a, id) + 8.0f;
                }
                h = y - p.y;
            }

            // Copy the row: the prompt as typed, or the agent's prose with its
            // fences, without the tool cards or the thinking.
            {
                bool any = m.role == chat::Message::User ? !m.text.empty() : false;
                if (m.role == chat::Message::Assistant)
                    for (const auto& b : m.blocks)
                        if (b.kind == chat::Block::Text && !b.text.empty()) { any = true; break; }
                if (any)
                {
                    ImGui::PushID((int)mi);
                    ImGuiID cid = ImGui::GetID("##mcopy");
                    bool flash = g_copiedId == cid && ImGui::GetTime() - g_copiedAt < 1.4;
                    if (flash || ImGui::IsMouseHoveringRect(p, ImVec2(p.x + w, p.y + h)))
                    {
                        const char* lbl = flash ? "copied" : "copy";
                        float lw = TextW(g_mono, 11.0f, lbl);
                        ImVec2 bmn(floorf(p.x + w - lw - 14.0f), p.y - 1.0f), bmx(p.x + w, p.y + 17.0f);
                        ImGui::SetCursorScreenPos(bmn);
                        ImGui::InvisibleButton("##mcopy", ImVec2(bmx.x - bmn.x, bmx.y - bmn.y));
                        bool bh = ImGui::IsItemHovered();
                        if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
                        {
                            std::string all = m.text;
                            if (m.role == chat::Message::Assistant)
                                for (const auto& b : m.blocks)
                                    if (b.kind == chat::Block::Text && !b.text.empty())
                                    {
                                        if (!all.empty()) all += "\n\n";
                                        all += b.text;
                                    }
                            ImGui::SetClipboardText(all.c_str());
                            g_copiedId = cid;
                            g_copiedAt = ImGui::GetTime();
                        }
                        dl->AddRectFilled(bmn, bmx, Fade(bh ? t.ElementHover : t.Element, a * 0.9f), 9.0f);
                        Text(dl, g_mono, 11.0f, ImVec2(bmn.x + 7.0f, bmn.y + 2.0f),
                             Fade(bh || flash ? t.Text : t.TextInactive, a), lbl);
                    }
                    ImGui::PopID();
                }
            }

            ImGui::SetCursorScreenPos(ImVec2(o.x, p.y));
            ImGui::Dummy(ImVec2(w, h + 16.0f));
            rh.fp = fp;
            rh.w = w;
            rh.h = h;
        }

        // Working indicator, while nothing is visibly streaming.
        if (st.busy)
        {
            bool streamingText = !st.msgs.empty() && st.msgs.back().role == chat::Message::Assistant &&
                                 !st.msgs.back().blocks.empty() && st.msgs.back().blocks.back().kind == chat::Block::Text &&
                                 !st.thinking;
            if (!streamingText)
            {
                ImGui::SetCursorScreenPos(ImVec2(o.x, ImGui::GetCursorScreenPos().y));
                ImVec2 p = ImGui::GetCursorScreenPos();
                float h = Working(dl, p, viewA, st.thinking);
                ImGui::Dummy(ImVec2(w, h + 10.0f));
            }
        }
        else if (!st.running && !st.busy && !st.msgs.empty())
        {
            // The agent is gone: crashed, or the CLI quit on its own. The
            // notice above says why; these are the controls that help. Retry
            // restarts and puts the prompt that was in flight back in the
            // queue, so a crash costs a click and not a retype.
            ImGui::SetCursorScreenPos(ImVec2(o.x, ImGui::GetCursorScreenPos().y));
            ImVec2 p = ImGui::GetCursorScreenPos();
            int src = -1;
            for (size_t k = st.msgs.size(); k > 0; k--)
                if (st.msgs[k - 1].role == chat::Message::User) { src = (int)(k - 1); break; }
            const float bw = 92.0f, bh = 26.0f, rw = 68.0f, gap = 8.0f;
            float total = src >= 0 ? bw + gap + rw : bw;
            float x = floorf(p.x + (w - total) * 0.5f);
            ImGui::PushID("restartchip");
            ImVec2 bmn(x, p.y + 4.0f), bmx(bmn.x + bw, bmn.y + bh);
            ImGui::SetCursorScreenPos(bmn);
            ImGui::InvisibleButton("##restart", ImVec2(bw, bh));
            bool hot = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) StartChat();
            ImGui::PopID();
            dl->AddRectFilled(bmn, bmx, Fade(hot ? t.ElementHover : t.Element, viewA), 13.0f);
            dl->AddRect(bmn, bmx, Fade(LerpCol(t.Border, t.TextInactive, hot ? 0.5f : 0.0f), viewA), 13.0f);
            const char* lbl = "restart";
            Text(dl, g_body, 12.0f,
                 ImVec2(floorf(bmn.x + (bw - TextW(g_body, 12.0f, lbl)) * 0.5f), bmn.y + 5.0f),
                 Fade(hot ? t.Text : t.TextInactive, viewA), lbl);
            if (src >= 0)
            {
                ImVec2 rmn(bmx.x + gap, bmn.y), rmx(rmn.x + rw, bmx.y);
                ImGui::PushID("retrychip");
                ImGui::SetCursorScreenPos(rmn);
                ImGui::InvisibleButton("##retrydead", ImVec2(rw, bh));
                bool rhot = ImGui::IsItemHovered();
                bool rhit = ImGui::IsItemClicked(ImGuiMouseButton_Left);
                ImGui::PopID();
                if (rhit) RetryPrompt(st);
                dl->AddRectFilled(rmn, rmx, Fade(rhot ? t.ElementHover : t.Element, viewA), 13.0f);
                dl->AddRect(rmn, rmx, Fade(LerpCol(t.Border, t.TextInactive, rhot ? 0.5f : 0.0f), viewA), 13.0f);
                const char* rlbl = "retry";
                Text(dl, g_body, 12.0f,
                     ImVec2(floorf(rmn.x + (rw - TextW(g_body, 12.0f, rlbl)) * 0.5f), rmn.y + 5.0f),
                     Fade(rhot ? t.Text : t.TextInactive, viewA), rlbl);
            }
            ImGui::SetCursorScreenPos(ImVec2(o.x, bmx.y + 10.0f));
            ImGui::Dummy(ImVec2(w, 1.0f));
        }
        else if (st.running && !st.ready)
        {
            ImGui::SetCursorScreenPos(ImVec2(o.x, ImGui::GetCursorScreenPos().y));
            ImVec2 p = ImGui::GetCursorScreenPos();
            Spinner(dl, ImVec2(p.x + 6.0f, p.y + 8.0f), 5.0f, Fade(t.TextInactive, viewA));
            char starting[64];
            snprintf(starting, sizeof(starting), "starting %s", AgentCrumb());
            Text(dl, g_mono, 12.0f, ImVec2(p.x + 20.0f, p.y + 1.0f), Fade(t.TextInactive, viewA), starting);
            ImGui::Dummy(ImVec2(w, 30.0f));
        }

        // Content can grow after its revision settled: a tool card opening to
        // the buttons it is asking with, a diff, an image. That drags the bottom
        // out from under a view pinned to it, and a question can end up half
        // hidden behind the composer, so the pin follows the growth too.
        static float lastMaxY = -1.0f;
        float maxY = ImGui::GetScrollMaxY();
        bool grew = maxY > lastMaxY + 0.5f;
        lastMaxY = maxY;
        if (g_findJump) { ImGui::SetScrollY(0.0f); g_findJump = false; }   // matches start at the top
        else if ((st.revision != g_lastRev && stick) || g_forceScroll || (stick && grew)) ImGui::SetScrollHereY(1.0f);
        g_lastRev = st.revision;
        g_forceScroll = false;

        {
            float away = ImGui::GetScrollMaxY() - ImGui::GetScrollY();
            g_away = Spring(g_away, g_awayV, away > 80.0f ? 1.0f : 0.0f, 14.0f, dt);
        }
        if (pillAway)
        {
            float aa = viewA * EaseF(Ease::OutCubic, g_away);
            ImU32 fg = Fade(pillHot ? t.Text : t.TextInactive, aa);
            // Opaque: the pill sits over transcript text, which must not read
            // through it while you are scrolled up.
            dl->AddRectFilled(pillMn, pillMx, Fade(pillHot ? t.ElementHover : t.Element, aa), 14.0f);
            dl->AddRect(pillMn, pillMx, Fade(LerpCol(t.Border, t.TextInactive, pillHot ? 0.5f : 0.0f), aa), 14.0f);
            float ccx = pillMn.x + 20.0f, ccy = pillMn.y + 14.0f;
            dl->AddLine(ImVec2(ccx - 4.0f, ccy - 2.4f), ImVec2(ccx, ccy + 2.0f), fg, 1.3f);
            dl->AddLine(ImVec2(ccx, ccy + 2.0f), ImVec2(ccx + 4.0f, ccy - 2.4f), fg, 1.3f);
            Text(dl, g_body, 12.5f, ImVec2(ccx + 11.0f, pillMn.y + 6.0f), fg, "latest");
        }

        // Rows dissolve under the header instead of guillotining at the clip
        // line. Paint only, so hit testing is untouched. At the very top there
        // is nothing above to hide, so the fade waits until the list scrolls.
        float topFade = Clamp01((float)ImGui::GetScrollY() / 20.0f);
        if (topFade > 0.01f)
        {
            ImVec2 wp0 = ImGui::GetWindowPos();
            float ww = ImGui::GetWindowSize().x;
            ImU32 solid = Fade(t.Content, topFade), clear = Fade(t.Content, 0.0f);
            dl->PushClipRect(wp0, ImVec2(wp0.x + ww, wp0.y + 28.0f), true);
            dl->AddRectFilledMultiColor(wp0, ImVec2(wp0.x + ww, wp0.y + 28.0f), solid, solid, clear, clear);
            dl->PopClipRect();
        }

        // ============================================================ find bar
        // Pinned to the top right of the transcript, over the text it is
        // filtering, the way a browser's find box sits over the page.
        if (g_findOn)
        {
            const float bw = 286.0f, bh = 30.0f;
            ImVec2 wp = ImGui::GetWindowPos();
            ImVec2 bmx(wp.x + full - 22.0f, wp.y + 11.0f + bh);
            ImVec2 bmn(bmx.x - bw, bmx.y - bh);
            dl->AddRectFilled(bmn, bmx, Fade(t.Element, viewA), 8.0f);
            dl->AddRect(bmn, bmx, Fade(t.Border, viewA), 8.0f);
            float hitW = 62.0f;
            ImGui::SetCursorScreenPos(ImVec2(bmn.x + 10.0f, bmn.y + 3.0f));
            ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Border, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(Fade(t.Text, viewA)));
            ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImGui::ColorConvertU32ToFloat4(Fade(t.TextInactive, viewA * 0.8f)));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, 5.0f));
            if (g_findFocus) { ImGui::SetKeyboardFocusHere(); g_findFocus = false; }
            ImGui::SetNextItemWidth(bw - 22.0f - hitW);
            ImGui::InputTextWithHint("##find", "filter turns", g_findQ, sizeof(g_findQ));
            bool active = ImGui::IsItemActive();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(4);
            if (active && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            {
                g_findOn = false;
                g_findQ[0] = 0;
                g_escTaken = true;
            }
            char hits[32];
            if (!g_findQ[0]) snprintf(hits, sizeof(hits), "%d turns", (int)st.msgs.size());
            else if (turnHits == 0) snprintf(hits, sizeof(hits), "no match");
            else snprintf(hits, sizeof(hits), "%d of %d turns", turnHits, turnCount);
            ImU32 hc = (g_findQ[0] && turnHits == 0) ? t.Risky : t.TextInactive;
            Text(dl, g_mono, 10.5f, ImVec2(bmx.x - 22.0f - TextW(g_mono, 10.5f, hits), bmn.y + 9.0f), Fade(hc, viewA), hits);
            // The close chip: a submitted invisible button over an x.
            ImGui::SetCursorScreenPos(ImVec2(bmx.x - 20.0f, bmn.y + 7.0f));
            ImGui::InvisibleButton("##findclose", ImVec2(14.0f, 16.0f));
            bool xhot = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) { g_findOn = false; g_findQ[0] = 0; }
            ImU32 xc = Fade(xhot ? t.Text : t.TextInactive, viewA);
            ImVec2 xm(bmx.x - 13.0f, bmn.y + 15.0f);
            dl->AddLine(ImVec2(xm.x - 3.5f, xm.y - 3.5f), ImVec2(xm.x + 3.5f, xm.y + 3.5f), xc, 1.3f);
            dl->AddLine(ImVec2(xm.x + 3.5f, xm.y - 3.5f), ImVec2(xm.x - 3.5f, xm.y + 3.5f), xc, 1.3f);
            ImGui::SetCursorScreenPos(ImVec2(o.x, ImGui::GetCursorScreenPos().y));
        }

        ImGui::EndChild();        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(4);
    }

    // ================================================================ chat: composer
    // Puts `text` in the composer (replacing it, or appended) and focuses it.
    void ComposerSet(const std::string& text, bool append)
    {
        std::string next = append ? g_input + text : text;
        g_input = next;
        g_pending = next;
        g_pendingSet = true;
        g_focusInput = true;
    }

    int ComposeCallback(ImGuiInputTextCallbackData* d)
    {
        if (d->EventFlag == ImGuiInputTextFlags_CallbackResize)
        {
            g_input.resize((size_t)d->BufTextLen);
            d->Buf = g_input.data();
            d->BufSize = (int)g_input.capacity() + 1;
            return 0;
        }
        if (d->EventFlag == ImGuiInputTextFlags_CallbackCharFilter)
        {
            // Enter arrives here as '\n'. Plain Enter sends (and is dropped from
            // the text); Shift+Enter is let through as the new line.
            if (d->EventChar == '\n' && !ImGui::GetIO().KeyShift) { g_enterHit = true; return 1; }
            return 0;
        }
        if (g_pendingSet)
        {
            d->DeleteChars(0, d->BufTextLen);
            d->InsertChars(0, g_pending.c_str());
            g_pendingSet = false;
        }
        return 0;
    }

    // ------------------------------------------------------- image attachments
    // What a provider will actually take. Claude's vision path tops out at 1568
    // pixels on the long side and a few MB per image, and every provider behind
    // ACP inherits similar caps; past that the request comes back as a 400 the
    // user has to read to understand. So paste and drop clamp here instead.
    const UINT kImageMaxSide = 1568;
    const size_t kImageMaxBytes = 4u * 1024u * 1024u;

    // Encodes a WIC bitmap source into a byte vector, via an HGLOBAL IStream the
    // encoder owns. One path for paste, drop and rescale.
    bool EncodeToBytes(IWICImagingFactory* factory, IWICBitmapSource* src, const GUID& format,
                       float quality, std::vector<unsigned char>& out)
    {
        IStream* stream = nullptr;
        if (FAILED(::CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;
        bool ok = false;
        IWICBitmapEncoder* enc = nullptr;
        if (SUCCEEDED(factory->CreateEncoder(format, nullptr, &enc)))
        {
            if (SUCCEEDED(enc->Initialize(stream, WICBitmapEncoderNoCache)))
            {
                IWICBitmapFrameEncode* frame = nullptr;
                IPropertyBag2* props = nullptr;
                if (SUCCEEDED(enc->CreateNewFrame(&frame, &props)))
                {
                    if (quality >= 0.0f && props)
                    {
                        PROPBAG2 opt = {};
                        opt.pstrName = (LPOLESTR)L"ImageQuality";
                        VARIANT v;
                        VariantInit(&v);
                        v.vt = VT_R4;
                        v.fltVal = quality;
                        props->Write(1, &opt, &v);
                        VariantClear(&v);
                    }
                    frame->Initialize(props);
                    UINT w = 0, h = 0; src->GetSize(&w, &h);
                    frame->SetSize(w, h);
                    WICPixelFormatGUID pf = format == GUID_ContainerFormatJpeg
                                                ? GUID_WICPixelFormat24bppBGR
                                                : GUID_WICPixelFormat32bppBGRA;
                    frame->SetPixelFormat(&pf);
                    if (SUCCEEDED(frame->WriteSource(src, nullptr)) &&
                        SUCCEEDED(frame->Commit()) &&
                        SUCCEEDED(enc->Commit()))
                    {
                        LARGE_INTEGER zero = {};
                        stream->Seek(zero, STREAM_SEEK_SET, nullptr);
                        STATSTG stat = {};
                        if (SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME)))
                        {
                            out.resize((size_t)stat.cbSize.QuadPart);
                            ULONG read = 0;
                            if (SUCCEEDED(stream->Read(out.data(), (ULONG)out.size(), &read)) && read == out.size())
                                ok = true;
                        }
                    }
                    if (props) props->Release();
                    frame->Release();
                }
            }
            enc->Release();
        }
        stream->Release();
        return ok;
    }

    // Re-encodes a decoded source for upload: PNG while it fits the byte cap,
    // JPEG when it does not (a scaled photo as PNG is several times the JPEG
    // and would trip the same cap it was resized to avoid).
    bool EncodeForUpload(IWICImagingFactory* factory, IWICBitmapSource* src,
                         std::vector<unsigned char>& out, std::string& mime)
    {
        IWICFormatConverter* conv = nullptr;
        IWICBitmapSource* base = src;
        if (SUCCEEDED(factory->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(src, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                       nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            base = conv;

        std::vector<unsigned char> png;
        bool ok = EncodeToBytes(factory, base, GUID_ContainerFormatPng, -1.0f, png) && !png.empty();
        if (ok && png.size() <= kImageMaxBytes)
        {
            out.swap(png);
            mime = "image/png";
        }
        else
        {
            IWICFormatConverter* rgb = nullptr;
            IWICBitmapSource* flat = base;
            if (SUCCEEDED(factory->CreateFormatConverter(&rgb)) &&
                SUCCEEDED(rgb->Initialize(base, GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone,
                                          nullptr, 0.0, WICBitmapPaletteTypeCustom)))
                flat = rgb;
            std::vector<unsigned char> jpg;
            ok = EncodeToBytes(factory, flat, GUID_ContainerFormatJpeg, 0.85f, jpg) && !jpg.empty();
            if (ok)
            {
                out.swap(jpg);
                mime = "image/jpeg";
            }
            if (rgb) rgb->Release();
        }
        if (conv) conv->Release();
        return ok;
    }

    // Decoded source -> upload bytes, shrinking the long side to the cap first.
    bool NormalizeSource(IWICImagingFactory* factory, IWICBitmapSource* src,
                         std::vector<unsigned char>& out, std::string& mime, int& ow, int& oh)
    {
        UINT w = 0, h = 0;
        src->GetSize(&w, &h);
        ow = (int)w;
        oh = (int)h;
        IWICBitmapSource* use = src;
        IWICBitmapScaler* scaler = nullptr;
        if (w > kImageMaxSide || h > kImageMaxSide)
        {
            float k = (float)kImageMaxSide / (float)(w > h ? w : h);
            UINT nw = (UINT)(w * k > 1.0f ? floorf(w * k + 0.5f) : 1.0f);
            UINT nh = (UINT)(h * k > 1.0f ? floorf(h * k + 0.5f) : 1.0f);
            if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(src, nw, nh, WICBitmapInterpolationModeFant)))
            {
                use = scaler;
                ow = (int)nw;
                oh = (int)nh;
            }
        }
        bool ok = EncodeForUpload(factory, use, out, mime);
        if (scaler) scaler->Release();
        return ok;
    }

    // Decodes once to learn the size, and rewrites the bytes only when the image
    // is past a cap - a normal screenshot paste is passed through untouched.
    bool NormalizeImage(const unsigned char* data, size_t n, const char* hintMime,
                        std::vector<unsigned char>& out, std::string& mime, int& ow, int& oh)
    {
        ow = oh = 0;
        IStream* stream = nullptr;
        if (FAILED(::CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;
        bool ok = false;
        if (SUCCEEDED(stream->Write(data, (ULONG)n, nullptr)))
        {
            LARGE_INTEGER zero = {};
            stream->Seek(zero, STREAM_SEEK_SET, nullptr);
            IWICImagingFactory* factory = nullptr;
            if (SUCCEEDED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                             IID_PPV_ARGS(&factory))))
            {
                IWICBitmapDecoder* dec = nullptr;
                if (SUCCEEDED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &dec)))
                {
                    IWICBitmapFrameDecode* frame = nullptr;
                    if (SUCCEEDED(dec->GetFrame(0, &frame)))
                    {
                        UINT w = 0, h = 0;
                        frame->GetSize(&w, &h);
                        ow = (int)w;
                        oh = (int)h;
                        if (w <= kImageMaxSide && h <= kImageMaxSide && n <= kImageMaxBytes)
                        {
                            out.assign(data, data + n);
                            mime = (hintMime && *hintMime) ? hintMime : "image/png";
                            ok = true;
                        }
                        else
                            ok = NormalizeSource(factory, frame, out, mime, ow, oh);
                        frame->Release();
                    }
                    dec->Release();
                }
                factory->Release();
            }
        }
        stream->Release();
        return ok;
    }

    // Pulls an image off the clipboard. Prefers a raw CF_PNG blob (what browsers
    // and modern editors publish); falls back to CF_BITMAP re-encoded through
    // WIC so bitmaps from Snipping Tool / Paint still work.
    bool PasteClipboardImage()
    {
        if (!::OpenClipboard(nullptr)) return false;
        bool added = false, rejected = false;

        static const UINT cfPng = ::RegisterClipboardFormatW(L"PNG");
        if (cfPng && ::IsClipboardFormatAvailable(cfPng))
        {
            HGLOBAL hg = (HGLOBAL)::GetClipboardData(cfPng);
            if (hg)
            {
                void* src = ::GlobalLock(hg);
                SIZE_T n = ::GlobalSize(hg);
                if (src && n > 8)
                {
                    chat::Attachment a;
                    if (NormalizeImage((const unsigned char*)src, n, "image/png", a.bytes, a.mime, a.w, a.h))
                    {
                        g_pendingAtts.push_back(std::move(a));
                        added = true;
                    }
                    else
                        rejected = true;
                }
                if (src) ::GlobalUnlock(hg);
            }
        }

        if (!added && ::IsClipboardFormatAvailable(CF_BITMAP))
        {
            HBITMAP hbmp = (HBITMAP)::GetClipboardData(CF_BITMAP);
            if (hbmp)
            {
                IWICImagingFactory* factory = nullptr;
                if (SUCCEEDED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                                 IID_PPV_ARGS(&factory))))
                {
                    IWICBitmap* wicBmp = nullptr;
                    if (SUCCEEDED(factory->CreateBitmapFromHBITMAP(hbmp, nullptr, WICBitmapUsePremultipliedAlpha, &wicBmp)))
                    {
                        chat::Attachment a;
                        if (NormalizeSource(factory, wicBmp, a.bytes, a.mime, a.w, a.h) && !a.bytes.empty())
                        {
                            g_pendingAtts.push_back(std::move(a));
                            added = true;
                        }
                        else
                            rejected = true;
                        wicBmp->Release();
                    }
                    factory->Release();
                }
            }
        }

        ::CloseClipboard();
        // A format that would not decode only matters when nothing else was
        // read: a broken PNG blob next to a usable bitmap used to attach the
        // bitmap and still say the clipboard could not be read.
        if (rejected && !added) chat::Note("couldn't read that image off the clipboard", true);
        return added;
    }

    // Reads an image file as-is (no re-encode) when its extension is one the
    // target protocols accept. Cap at 20 MB so a mis-dropped giant file never
    // stalls the UI.
    bool AttachFromFile(const std::wstring& path)
    {
        std::wstring lower = path;
        for (auto& c : lower) c = (wchar_t)towlower(c);
        auto ends = [&](const wchar_t* ext) -> bool {
            size_t n = wcslen(ext);
            return lower.size() > n && lower.compare(lower.size() - n, n, ext) == 0;
        };
        std::string mime;
        if      (ends(L".png"))                       mime = "image/png";
        else if (ends(L".jpg") || ends(L".jpeg"))     mime = "image/jpeg";
        else if (ends(L".webp"))                      mime = "image/webp";
        else if (ends(L".gif"))                       mime = "image/gif";
        else return false;

        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n <= 0 || n > 200 * 1024 * 1024) { fclose(f); return false; }
        std::vector<unsigned char> raw((size_t)n);
        size_t rd = fread(raw.data(), 1, (size_t)n, f);
        fclose(f);
        if (rd != (size_t)n) return false;
        chat::Attachment a;
        if (!NormalizeImage(raw.data(), raw.size(), mime.c_str(), a.bytes, a.mime, a.w, a.h))
        {
            chat::Note("couldn't read " + Narrow(path) + " as an image", true);
            return false;
        }
        g_pendingAtts.push_back(std::move(a));
        return true;
    }

    std::string FirstLineOf(const std::string& s)
    {
        size_t nl = s.find('\n');
        return nl == std::string::npos ? s : s.substr(0, nl);
    }

    bool ContainsNoCase(const std::string& hay, const char* needle)
    {
        std::string h = hay, n = needle;
        for (auto& c : h) c = (char)tolower((unsigned char)c);
        for (auto& c : n) c = (char)tolower((unsigned char)c);
        return h.find(n) != std::string::npos;
    }

    // Commands matching what's typed after "/": prefix matches first, then any
    // that merely contain it.
    std::vector<int> SlashMatches(const chat::State& st, const char* typed)
    {
        std::vector<int> pre, mid;
        size_t n = strlen(typed);
        for (int i = 0; i < (int)st.commands.size(); i++)
        {
            const std::string& name = st.commands[i].name;
            if (_strnicmp(name.c_str(), typed, n) == 0) pre.push_back(i);
            else if (n > 0 && ContainsNoCase(name, typed)) mid.push_back(i);
        }
        pre.insert(pre.end(), mid.begin(), mid.end());
        return pre;
    }


    // The @-mention list: same shape as the command list, one row per path.
    // Returns the clicked row, or -1.
    int MentionPopup(const std::vector<std::pair<std::string, std::wstring>>& hits,
                     ImVec2 anchor, float w, float a)
    {
        const Theme& t = theme();
        const int maxRows = 8;
        const float rh = 28.0f, footH = 24.0f;
        int rows = VMin((int)hits.size(), maxRows);
        if (g_mentSel < g_mentTop) g_mentTop = g_mentSel;
        if (g_mentSel >= g_mentTop + rows) g_mentTop = g_mentSel - rows + 1;
        g_mentTop = VMax(0, VMin(g_mentTop, (int)hits.size() - rows));
        float h = rows * rh + footH + 2.0f;
        ImGui::SetNextWindowPos(ImVec2(anchor.x, anchor.y - h - 6.0f));
        ImGui::SetNextWindowSize(ImVec2(w, h));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::Begin("##mention", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoScrollWithMouse);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 o = ImGui::GetWindowPos();
        dl->AddRectFilled(o, ImVec2(o.x + w, o.y + h), Fade(t.Section, a));
        dl->AddRect(o, ImVec2(o.x + w, o.y + h), Fade(Lighten(t.Border, 0.15f), a));
        int clicked = -1;
        for (int r = 0; r < rows; r++)
        {
            int k = g_mentTop + r;
            const std::string& rel = hits[k].first;
            ImVec2 rmn(o.x + 1.0f, o.y + 1.0f + r * rh), rmx(o.x + w - 1.0f, rmn.y + rh);
            ImGui::SetCursorScreenPos(rmn);
            ImGui::PushID(k);
            ImGui::InvisibleButton("##file", ImVec2(rmx.x - rmn.x, rh));
            if (ImGui::IsItemHovered() && (ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f))
                g_mentSel = k;
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) clicked = k;
            ImGui::PopID();
            bool sel = (k == g_mentSel);
            if (sel)
            {
                dl->AddRectFilled(rmn, rmx, Fade(t.Element, a));
                dl->AddRectFilled(rmn, ImVec2(rmn.x + 2.0f, rmx.y), Fade(t.Accent, a));
            }
            float cy = rmn.y + rh * 0.5f;
            size_t cut = rel.find_last_of('/');
            std::string name = cut == std::string::npos ? rel : rel.substr(cut + 1);
            std::string dirp = cut == std::string::npos ? std::string() : rel.substr(0, cut);
            float room = rmx.x - rmn.x - 28.0f;
            float dw = dirp.empty() ? 0.0f : TextW(g_mono, 10.5f, dirp.c_str()) + 10.0f;
            if (dw > room * 0.55f) dw = room * 0.55f;
            Text(dl, g_body, 13.0f, ImVec2(rmn.x + 14.0f, cy - 8.0f),
                 Fade(sel ? t.Text : LerpCol(t.TextInactive, t.Text, 0.75f), a),
                 Ellipsize(g_body, 13.0f, name, room - dw).c_str());
            if (!dirp.empty())
                Text(dl, g_mono, 10.5f, ImVec2(rmx.x - 12.0f - dw, cy - 6.0f), Fade(t.TextInactive, a * 0.8f),
                     Ellipsize(g_mono, 10.5f, dirp, dw - 10.0f).c_str());
        }
        float fy = o.y + 1.0f + rows * rh;
        dl->AddLine(ImVec2(o.x, fy + 0.5f), ImVec2(o.x + w, fy + 0.5f), Fade(t.Border, a));
        char info[64];
        snprintf(info, sizeof(info), "%d file%s", (int)hits.size(), hits.size() == 1 ? "" : "s");
        Text(dl, g_mono, 11.0f, ImVec2(o.x + 14.0f, fy + 6.0f), Fade(t.TextInactive, a * 0.8f), info);
        const char* keys = "up/down  enter to pick  esc";
        Text(dl, g_mono, 11.0f, ImVec2(o.x + w - 14.0f - TextW(g_mono, 11.0f, keys), fy + 6.0f),
             Fade(t.TextInactive, a * 0.8f), keys);
        if (ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel != 0.0f)
            g_mentSel = VMax(0, VMin((int)hits.size() - 1, g_mentSel - (int)ImGui::GetIO().MouseWheel));
        ImGui::End();
        ImGui::PopStyleVar(2);
        return clicked;
    }

    // Finds the @-token the caret is sitting in: the last "@" at a word
    // boundary, with nothing after it but the word itself.
    bool MentionToken(const std::string& text, std::string& q)
    {
        size_t at = text.find_last_of('@');
        if (at == std::string::npos) return false;
        if (at > 0 && !isspace((unsigned char)text[at - 1])) return false;
        for (size_t i = at + 1; i < text.size(); i++)
            if (isspace((unsigned char)text[i])) return false;
        q = text.substr(at + 1);
        return true;
    }
    // The command list, in its own top-level window above the composer so it
    // draws over the messages and takes clicks. Returns a clicked command's
    // index into st.commands, or -1.
    int SlashPopup(const chat::State& st, const std::vector<int>& m, ImVec2 anchor, float w, float a)
    {
        const Theme& t = theme();
        const int maxRows = 8;
        const float rh = 30.0f, footH = 24.0f;
        int rows = VMin((int)m.size(), maxRows);
        if (g_slashSel < g_slashTop) g_slashTop = g_slashSel;
        if (g_slashSel >= g_slashTop + rows) g_slashTop = g_slashSel - rows + 1;
        g_slashTop = VMax(0, VMin(g_slashTop, (int)m.size() - rows));

        float h = rows * rh + footH + 2.0f;
        ImGui::SetNextWindowPos(ImVec2(anchor.x, anchor.y - h - 6.0f));
        ImGui::SetNextWindowSize(ImVec2(w, h));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::Begin("##slash", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBackground |
                     ImGuiWindowFlags_NoScrollWithMouse);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 o = ImGui::GetWindowPos();
        dl->AddRectFilled(o, ImVec2(o.x + w, o.y + h), Fade(t.Section, a));
        dl->AddRect(o, ImVec2(o.x + w, o.y + h), Fade(Lighten(t.Border, 0.15f), a));

        int clicked = -1;
        float nameW = 0.0f;
        for (int r = 0; r < rows; r++)
            nameW = VMax(nameW, TextW(g_mono, 12.5f, ("/" + st.commands[m[g_slashTop + r]].name).c_str()));
        nameW = VMin(nameW, w * 0.45f);

        for (int r = 0; r < rows; r++)
        {
            int k = g_slashTop + r;
            const chat::Command& c = st.commands[m[k]];
            ImVec2 rmn(o.x + 1.0f, o.y + 1.0f + r * rh), rmx(o.x + w - 1.0f, rmn.y + rh);
            ImGui::SetCursorScreenPos(rmn);
            ImGui::PushID(k);
            ImGui::InvisibleButton("##cmd", ImVec2(rmx.x - rmn.x, rh));
            if (ImGui::IsItemHovered() && (ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f))
                g_slashSel = k;
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) clicked = m[k];
            ImGui::PopID();

            bool sel = (k == g_slashSel);
            if (sel)
            {
                dl->AddRectFilled(rmn, rmx, Fade(t.Element, a));
                dl->AddRectFilled(rmn, ImVec2(rmn.x + 2.0f, rmx.y), Fade(t.Accent, a));
            }
            float cy = rmn.y + rh * 0.5f;
            std::string name = Ellipsize(g_mono, 12.5f, "/" + c.name, nameW);
            Text(dl, g_mono, 12.5f, ImVec2(rmn.x + 14.0f, cy - 7.5f), Fade(sel ? t.Text : LerpCol(t.TextInactive, t.Text, 0.7f), a), name.c_str());
            float dx = rmn.x + 14.0f + nameW + 18.0f;
            std::string desc = c.hint.empty() ? c.desc : c.hint + "   " + c.desc;
            desc = Ellipsize(g_body, 12.5f, FirstLineOf(desc), rmx.x - 12.0f - dx);
            Text(dl, g_body, 12.5f, ImVec2(dx, cy - 8.0f), Fade(t.TextInactive, a), desc.c_str());
        }

        // Footer: how many, and the keys.
        float fy = o.y + 1.0f + rows * rh;
        dl->AddLine(ImVec2(o.x, fy + 0.5f), ImVec2(o.x + w, fy + 0.5f), Fade(t.Border, a));
        char info[64];
        snprintf(info, sizeof(info), "%d command%s", (int)m.size(), m.size() == 1 ? "" : "s");
        Text(dl, g_mono, 11.0f, ImVec2(o.x + 14.0f, fy + 6.0f), Fade(t.TextInactive, a * 0.8f), info);
        const char* keys = "up/down  enter to pick  esc";
        Text(dl, g_mono, 11.0f, ImVec2(o.x + w - 14.0f - TextW(g_mono, 11.0f, keys), fy + 6.0f), Fade(t.TextInactive, a * 0.8f), keys);

        if (ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel != 0.0f)
            g_slashSel = VMax(0, VMin((int)m.size() - 1, g_slashSel - (int)ImGui::GetIO().MouseWheel));

        ImGui::End();
        ImGui::PopStyleVar(2);
        return clicked;
    }

    // Sends a message, or runs one of the app's own commands (offered to ACP
    // agents, see AddLocalCommands), which never reach the agent.
    void Submit(const std::string& msg, const std::vector<chat::Attachment>& atts)
    {
        if (!IsClaude() && msg == "/new") { StartChat(); return; }
        if (!IsClaude() && msg == "/sessions") { g_sideTab = 1; g_historyFor = -1; return; }
        chat::Send(msg, atts);
        g_forceScroll = true;
    }

    // A prompt can be run again when the agent is gone, or when the last thing
    // it said was an error. At rest there is nothing to repair.
    bool CanRetry(chat::State& st)
    {
        if (st.msgs.empty() || st.busy) return false;
        if (!st.running) return true;
        const chat::Message& last = st.msgs.back();
        return last.role == chat::Message::Notice && last.error;
    }

    void RetryPrompt(chat::State& st)
    {
        int src = -1;
        for (size_t k = st.msgs.size(); k > 0; k--)
            if (st.msgs[k - 1].role == chat::Message::User) { src = (int)(k - 1); break; }
        if (src < 0) return;
        // Copy first: Start() recycles the storage these refs point into.
        std::string txt = st.msgs[src].text;
        std::vector<chat::Attachment> ats = st.msgs[src].attachments;
        if (!st.running)
        {
            const int before = g_startCount;
            StartChat();
            if (g_startCount != before) g_queue.push_back({ txt, ats });
        }
        else Submit(txt, ats);
    }

    // A velo dropdown in its own small child (so its popup and animation IDs
    // are scoped), advancing `x`. `prefix` is put in front of every label.
    void Picker(ImDrawList* dl, float& x, float y, const char* id, const std::vector<chat::Choice>& list,
                const std::string& cur, float pw, void (*choose)(const std::string&), float a, const char* prefix)
    {
        const Theme& t = theme();
        if (list.empty())
        {
            // An ACP agent's lists arrive with its session.
            if (!chat::Get().ready)
            {
                Text(dl, g_mono, 11.5f, ImVec2(x + 6.0f, y + 8.0f), Fade(t.TextInactive, a), "...");
                x += 36.0f;
            }
            return;
        }
        std::vector<std::string> labels;
        for (const auto& c : list) labels.push_back(prefix ? std::string(prefix) + c.name : c.name);
        std::vector<const char*> names;
        for (const auto& l : labels) names.push_back(l.c_str());
        int idx = -1;
        for (size_t i = 0; i < list.size(); i++) if (list[i].value == cur) idx = (int)i;
        std::string placeholder = std::string(prefix ? prefix : "") + (cur.empty() ? "default" : cur);

        ImGui::SetCursorScreenPos(ImVec2(x, y));
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * a);
        ImGui::BeginChild(id, ImVec2(pw, 30.0f), 0, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
        int before = idx;
        if (Dropdown(id, &idx, names.data(), (int)names.size(), placeholder.c_str()) && idx != before && idx >= 0)
            choose(list[(size_t)idx].value);
        ImGui::EndChild();
        ImGui::PopStyleVar();
        x += pw + 8.0f;
    }

    // Height of the composer card: fixed for a line or two, then it grows with
    // the draft up to a readable maximum instead of scrolling inside a
    // three-line box. 124 is the old fixed height (65 for the input, 59 for the
    // padding and the footer), so an empty draft looks exactly as before.
    const float kInputMinH = 65.0f, kInputMaxH = 232.0f;

    float ComposerCardH(float colW)
    {
        // Narrower than the input's own wrap width on purpose: measuring a hair
        // narrow means the card is never a line short of what it draws.
        float textH = 0.0f;
        if (!g_input.empty())
            textH = g_body->CalcTextSizeA(14.5f, FLT_MAX, VMax(80.0f, colW - 38.0f), g_input.c_str()).y;
        float inputH = VMax(kInputMinH, VMin(kInputMaxH, textH + 12.0f));
        return inputH + 59.0f + (g_pendingAtts.empty() ? 0.0f : 30.0f);
    }

    void Composer(ImVec2 mn, ImVec2 mx, float a)
    {
        const Theme& t = theme();
        chat::State& st = chat::Get();
        ImDrawList* dl = ImGui::GetWindowDrawList();

        // One card: pending images along the top, the input, and a footer with
        // the model / mode / effort pickers and send. bmn / bmx is the card.
        const float footH = 44.0f;
        ImVec2 bmn = mn, bmx = mx;
        bool canType = st.running;
        bool wasActive = ImGui::GetStateStorage()->GetBool(ImGui::GetID("##composeactive"));
        float focus = Anim(ImGui::GetID("##composefocus"), wasActive ? 1.0f : 0.0f, 14.0f);

        // Focus spreads a little accent past the frame instead of only
        // recolouring the hairline, so the composer is the thing your eye
        // lands on when the caret is in it.
        if (focus > 0.01f)
            for (int k = 3; k >= 1; --k)
                dl->AddRect(ImVec2(bmn.x - k * 2.5f, bmn.y - k * 2.5f), ImVec2(bmx.x + k * 2.5f, bmx.y + k * 2.5f),
                            Fade(t.Accent, a * focus * 0.05f), t.Radius + k * 2.5f, 0, 1.0f);

        // The card floats over the transcript, so it casts: a few pixels of
        // shadow keep it from reading as a hole cut in the page.
        SoftShadow(dl, bmn, bmx, 12.0f, (int)(80.0f * a));
        // Frame first: the input draws its own text on top (a stock ImGui widget).
        draw::RectGradient(dl, bmn, bmx, Fade(Lighten(t.Element, 0.025f), a), Fade(t.Element, a), false);
        dl->AddRect(bmn, bmx, Fade(LerpCol(Lighten(t.Border, 0.1f), t.Accent, focus * 0.8f), a), t.Radius, 0,
                    focus > 0.5f ? 1.4f : 1.0f);

        // Attachment chips row along the top of the frame, if any are pending.
        // The input underneath is shifted down and shortened by chipRowH.
        float chipRowH = 0.0f;
        if (!g_pendingAtts.empty())
        {
            chipRowH = 30.0f;
            float cx = bmn.x + 12.0f;
            float cy = bmn.y + 8.0f;
            for (size_t i = 0; i < g_pendingAtts.size();)
            {
                chat::Attachment& pa = g_pendingAtts[i];
                // A thumbnail, so the chip answers "which screenshot is this"
                // without the reader decoding dimensions in their head.
                ImTextureID ptex = AttThumb(pa);
                float thw = 0.0f;
                if (ptex && pa.texW > 0 && pa.texH > 0)
                    thw = VMax(10.0f, VMin(30.0f, 16.0f * (float)pa.texW / (float)pa.texH));
                char label[96];
                if (g_pendingAtts[i].w > 0)
                    snprintf(label, sizeof(label), "%dx%d . %.0f KB  x", g_pendingAtts[i].w,
                             g_pendingAtts[i].h, g_pendingAtts[i].bytes.size() / 1024.0f);
                else
                    snprintf(label, sizeof(label), "image . %.0f KB  x", g_pendingAtts[i].bytes.size() / 1024.0f);
                float tw = TextW(g_body, 11.5f, label);
                float chipW = tw + 14.0f + (ptex ? thw + 5.0f : 0.0f);
                if (cx + chipW > bmx.x - 10.0f) break;
                ImVec2 cmn(cx, cy), cmx(cx + chipW, cy + 20.0f);
                bool hover = ImGui::IsMouseHoveringRect(cmn, cmx);
                dl->AddRectFilled(cmn, cmx, Fade(hover ? t.Risky : t.Border, a * (hover ? 0.6f : 0.5f)));
                if (ptex)
                    dl->AddImage(ptex, ImVec2(cmn.x + 4.0f, cmn.y + 2.0f), ImVec2(cmn.x + 4.0f + thw, cmn.y + 18.0f));
                Text(dl, g_body, 11.5f, ImVec2(cmn.x + (ptex ? 9.0f + thw : 7.0f), cmn.y + 3.0f), Fade(t.Text, a), label);
                if (hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                {
                    g_pendingAtts.erase(g_pendingAtts.begin() + i);
                    continue;
                }
                cx += chipW + 6.0f;
                i++;
            }
        }

        // Ctrl+V: if the clipboard holds an image, queue it as an attachment.
        // The InputText still runs its own text-paste in the same frame — if
        // the clipboard has both bytes and text (common for web copies), both
        // land, which is what we want.
        if (canType && wasActive && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_V, false))
            PasteClipboardImage();

        if (g_input.empty())
        {
            char hint[128];
            // Same rule as the empty chat: an empty folder has no file to @.
            if (g_root.kids.empty()) snprintf(hint, sizeof(hint), "Ask %s anything.   / for commands", AgentName());
            else snprintf(hint, sizeof(hint), "Ask %s anything.   @ a file from the sidebar, / for commands", AgentName());
            std::string shown = Ellipsize(g_body, 14.5f, canType ? hint : "session ended - restart or retry", bmx.x - bmn.x - 28.0f);
            Text(dl, g_body, 14.5f, ImVec2(bmn.x + 15.0f, bmn.y + 13.0f + chipRowH), Fade(t.TextInactive, a * 0.8f), shown.c_str());
        }

        // Slash commands: "/" plus a word, no space yet.
        if (g_input[0] != '/') g_slashDismissed = false;
        std::vector<int> matches;
        bool slash = false;
        if (canType && wasActive && !g_slashDismissed && g_input[0] == '/' && !strpbrk(g_input.c_str(), " \t\r\n"))
        {
            matches = SlashMatches(st, g_input.c_str() + 1);
            slash = !matches.empty();
        }
        if (slash)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))   g_slashSel--;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) g_slashSel++;
            if (ImGui::IsKeyPressed(ImGuiKey_Escape))  { g_slashDismissed = true; g_escTaken = true; }
            g_slashSel = VMax(0, VMin((int)matches.size() - 1, g_slashSel));
        }
        else
            g_slashSel = g_slashTop = 0;

        // @-mentions: the word the draft ends in, when it starts with "@".
        std::string mentQ;
        bool ment = canType && wasActive && MentionToken(g_input, mentQ);
        if (!ment)
        {
            g_mentHits.clear();
            g_mentQ.clear();
        }
        else if (mentQ != g_mentQ || g_mentRoot != st.cwd)
        {
            // Extending a query only drops rows: the files that matched
            // before are the only ones that can match now, so a fast typist
            // never pays for the same walk twice.
            bool refine = g_mentRoot == st.cwd && !g_mentHits.empty() &&
                          mentQ.size() > g_mentQ.size() && mentQ.compare(0, g_mentQ.size(), g_mentQ) == 0;
            if (refine)
                g_mentHits.erase(std::remove_if(g_mentHits.begin(), g_mentHits.end(),
                                               [&](const std::pair<std::string, std::wstring>& h)
                                               { return !HasNoCase(h.first, mentQ); }),
                                g_mentHits.end());
            else
            {
                g_mentHits.clear();
                SearchFor(Widen(st.cwd.c_str()), mentQ, g_mentHits);
            }
            g_mentQ = mentQ;
            g_mentRoot = st.cwd;
            g_mentSel = g_mentTop = 0;
        }
        if (!ment || mentQ.empty()) g_mentDismissed = false;
        bool mentOpen = ment && !g_mentDismissed && !g_mentHits.empty();
        if (mentOpen)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))   g_mentSel--;
            if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) g_mentSel++;
            if (ImGui::IsKeyPressed(ImGuiKey_Escape))  { g_mentDismissed = true; mentOpen = false; g_escTaken = true; }
            g_mentSel = VMax(0, VMin((int)g_mentHits.size() - 1, g_mentSel));
        }
        else
            g_mentSel = g_mentTop = 0;

        // Up walks back through the prompts already sent in this chat, with the
        // attachments they went out with; Down walks forward again and, past the
        // newest, puts back whatever was half-typed. The walk starts only from an
        // empty box, so inside real text the arrow still moves the caret.
        bool composerActive = ImGui::GetStateStorage()->GetBool(ImGui::GetID("##composeactive"));
        if (composerActive && !mentOpen && g_input.find('\n') == std::string::npos)
        {
            std::vector<const chat::Message*> sent;
            for (const chat::Message& m : st.msgs)
                if (m.role == chat::Message::User && !m.text.empty()) sent.push_back(&m);
            if (g_histPos > (int)sent.size()) g_histPos = (int)sent.size();
            if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false) && g_histPos < (int)sent.size() &&
                (g_input.empty() || g_histPos > 0))
            {
                if (g_histPos == 0) { g_histDraft = g_input; g_histAtts = g_pendingAtts; }
                g_histPos++;
                const chat::Message& p = *sent[sent.size() - g_histPos];
                ComposerSet(p.text, false);
                g_pendingAtts = p.attachments;
                g_focusInput = true;
            }
            else if (g_histPos > 0 && ImGui::IsKeyPressed(ImGuiKey_DownArrow, false))
            {
                g_histPos--;
                if (g_histPos == 0)
                {
                    ComposerSet(g_histDraft, false);
                    g_pendingAtts = g_histAtts;
                }
                else
                {
                    const chat::Message& p = *sent[sent.size() - g_histPos];
                    ComposerSet(p.text, false);
                    g_pendingAtts = p.attachments;
                }
                g_focusInput = true;
            }
        }
        ImVec2 inMn(bmn.x + 13.0f, bmn.y + 11.0f + chipRowH);
        ImGui::SetCursorScreenPos(inMn);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(Fade(t.Text, a)));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2.0f, 2.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushFont(g_body, 14.5f);
        if (g_focusInput && canType) { ImGui::SetKeyboardFocusHere(); g_focusInput = false; }
        ImGui::BeginDisabled(!canType);
        // Keys: plain Enter is caught by the char filter (ComposeCallback) and
        // sends; Shift+Enter gets through as a new line; Ctrl+Enter validates
        // the input (the return value) and queues.
        g_enterHit = false;
        // The buffer is the string's own storage, and CallbackResize grows it:
        // imgui never truncates a paste, it asks for more room.
        bool ctrlEnter = ImGui::InputTextMultiline("##compose", g_input.data(), (size_t)g_input.capacity() + 1,
                                                   ImVec2(bmx.x - inMn.x - 13.0f, VMax(20.0f, bmx.y - footH - 4.0f - inMn.y)),
                                                   ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways |
                                                   ImGuiInputTextFlags_CallbackCharFilter | ImGuiInputTextFlags_CallbackResize |
                                                   ImGuiInputTextFlags_WordWrap,
                                                   ComposeCallback);
        bool enter = g_enterHit;
        ImGui::EndDisabled();
        ImGui::GetStateStorage()->SetBool(ImGui::GetID("##composeactive"), ImGui::IsItemActive());
        ImGui::PopFont();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(3);

        if (mentOpen)
        {
            int picked = MentionPopup(g_mentHits, bmn, VMin(620.0f, bmx.x - bmn.x), a);
            const std::string& rel = g_mentHits[VMax(0, VMin((int)g_mentHits.size() - 1, g_mentSel))].first;
            if (picked >= 0)
            {
                g_input.resize(g_input.size() - mentQ.size());
                g_pending = g_input + rel + " ";
                g_input = g_pending;
                g_pendingSet = true;
                g_focusInput = true;
                g_mentQ.clear();
                g_mentHits.clear();
            }
            else if (enter && rel != mentQ)
            {
                // Enter takes the highlighted file; typing it out in full
                // sends instead, so a deliberate path never traps you.
                g_input.resize(g_input.size() - mentQ.size());
                g_pending = g_input + rel + " ";
                g_input = g_pending;
                g_pendingSet = true;
                g_focusInput = true;
                g_mentQ.clear();
                g_mentHits.clear();
                enter = false;
            }
        }

        if (slash)
        {
            int picked = SlashPopup(st, matches, bmn, VMin(620.0f, bmx.x - bmn.x), a);
            if (picked >= 0) ComposerSet("/" + st.commands[picked].name + " ", false);
            // Enter on a partly typed command completes it; on a complete one it sends.
            if (enter && g_input.substr(1) != st.commands[matches[g_slashSel]].name)
            {
                ComposerSet("/" + st.commands[matches[g_slashSel]].name + " ", false);
                enter = false;
                g_focusInput = true;
            }
        }

        // Footer: pickers on the left; key hints and send / stop on the right.
        float fy = bmx.y - footH;
        float px = bmn.x + 8.0f;
        Picker(dl, px, fy + 7.0f, "##ftmodel", st.models, st.modelValue, 230.0f, ChooseModel, a, nullptr);
        Picker(dl, px, fy + 7.0f, "##ftmode", st.modes, st.modeValue, IsClaude() ? 170.0f : 120.0f, ChooseMode, a, nullptr);
        // Only when the agent offers effort for the current model.
        if (!IsClaude() && !st.efforts.empty())
            Picker(dl, px, fy + 7.0f, "##fteffort", st.efforts, st.effortValue, 136.0f, ChooseEffort, a, "effort: ");

        bool busy = st.busy;
        bool hasText = false;
        for (const char* c = g_input.c_str(); *c; c++) if (*c != ' ' && *c != '\n' && *c != '\r' && *c != '\t') { hasText = true; break; }
        bool hasContent = hasText || !g_pendingAtts.empty();
        bool canSend = canType && st.ready && !busy && hasContent;
        const float sb = 30.0f;
        ImVec2 smn(bmx.x - 8.0f - sb, fy + 7.0f), smx(smn.x + sb, smn.y + sb);
        bool clicked = WipeButton("##send", smn, smx, "", a, canSend || busy, Glyph::None, false, 14.0f, canSend || busy);
        // Icon over the button: an up arrow to send, a square to stop.
        ImVec2 c((smn.x + smx.x) * 0.5f, (smn.y + smx.y) * 0.5f);
        ImU32 ic = Fade((canSend || busy) ? t.AccentText : t.TextInactive, a * ((canSend || busy) ? 1.0f : 0.5f));
        if (busy) dl->AddRectFilled(ImVec2(c.x - 4.0f, c.y - 4.0f), ImVec2(c.x + 4.0f, c.y + 4.0f), ic);
        else
            DrawGlyph(dl, Glyph::ArrowUp, ImVec2(c.x - 7.0f, c.y - 7.0f), ImVec2(c.x + 7.0f, c.y + 7.0f), ic, 1.6f);
        // A waiting permission changes what esc does, so say that instead.
        bool waiting = false;
        for (const auto& m : st.msgs)
        {
            for (const auto& b : m.blocks) if (b.perm == chat::Perm::Pending) { waiting = true; break; }
            if (waiting) break;
        }
        const char* keys = waiting ? "esc to deny   ctrl+enter queue"
                          : busy ? "esc to stop   ctrl+enter queue" : "enter send   ctrl+enter queue";
        float kw = TextW(g_mono, 10.5f, keys);
        if (smn.x - 14.0f - kw > px + 6.0f)
            Text(dl, g_mono, 10.5f, ImVec2(smn.x - 14.0f - kw, fy + 15.0f), Fade(t.TextInactive, a * 0.7f), keys);

        // Trailing newlines and spaces never go out.
        std::string msg;
        if (enter || clicked || ctrlEnter)
        {
            msg = g_input;
            while (!msg.empty() && (msg.back() == '\n' || msg.back() == '\r' || msg.back() == ' ')) msg.pop_back();
        }

        if (busy && clicked)
        {
            chat::Interrupt();
            g_focusInput = true;  // the click took focus off the input
        }
        else if (ctrlEnter && canType && hasContent)
        {
            // Queue while the agent works (or is still starting); send at once otherwise.
            std::vector<chat::Attachment> atts;
            atts.swap(g_pendingAtts);
            ComposerSet("", false);
            if (busy || !st.ready) g_queue.push_back({ msg, atts });
            else Submit(msg, atts);
            g_histPos = 0; g_histDraft.clear(); g_histAtts.clear();
        }
        else if ((enter || clicked) && canSend)
        {
            std::vector<chat::Attachment> atts;
            atts.swap(g_pendingAtts);
            ComposerSet("", false);
            Submit(msg, atts);
            g_histPos = 0; g_histDraft.clear(); g_histAtts.clear();
        }
        if (ctrlEnter) g_focusInput = true;  // Ctrl+Enter validates the input, which drops focus
    }

    // ================================================================ chat: sidebar
    // A scrolling child with the app's thin square scrollbar.
    void BeginScroll(const char* id, ImVec2 mn, ImVec2 mx)
    {
        const Theme& t = theme();
        ImGui::SetCursorScreenPos(mn);
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImGui::ColorConvertU32ToFloat4(t.Border));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ImGui::ColorConvertU32ToFloat4(Lighten(t.Border, 0.2f)));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ImGui::ColorConvertU32ToFloat4(t.TextInactive));
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 5.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        ImGui::BeginChild(id, ImVec2(VMax(1.0f, mx.x - mn.x), VMax(1.0f, mx.y - mn.y)), 0, ImGuiWindowFlags_NoBackground);
    }

    void EndScroll()
    {
        ImGui::EndChild();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(4);
    }

    bool LessNode(const FileNode& a, const FileNode& b)
    {
        if (a.dir != b.dir) return a.dir;
        return _stricmp(a.name.c_str(), b.name.c_str()) < 0;
    }

    // Lists one folder. Folders that were open stay open and are re-read, so a
    // refresh keeps the tree as the user left it.
    void LoadDir(FileNode& n)
    {
        std::vector<FileNode> prev;
        prev.swap(n.kids);
        WIN32_FIND_DATAW fd;
        HANDLE h = ::FindFirstFileW((n.path + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE)
        {
            do
            {
                std::wstring nm = fd.cFileName;
                if (nm == L"." || nm == L".." || nm == L".git") continue;
                if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
                FileNode k;
                k.path = n.path + L"\\" + nm;
                k.name = Narrow(nm);
                k.dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                n.kids.push_back(k);
            } while (n.kids.size() < 600 && ::FindNextFileW(h, &fd));
            ::FindClose(h);
        }
        std::sort(n.kids.begin(), n.kids.end(), LessNode);
        for (auto& k : n.kids)
            for (auto& o : prev)
                if (k.dir && o.open && o.name == k.name) { k.open = true; LoadDir(k); break; }
        n.loaded = true;
    }


    // Which glyph stands for a file: pictures, executables, scripts, config and
    // source all draw differently, so the tree reads by shape before it is read
    // by name. Anything unrecognised is a page, which is still true.
    Glyph FileGlyphFor(const std::string& name)
    {
        size_t dot = name.find_last_of('.');
        std::string e;
        if (dot != std::string::npos)
            for (size_t i = dot + 1; i < name.size(); i++)
                e += (char)tolower((unsigned char)name[i]);
        if (e == "png" || e == "jpg" || e == "jpeg" || e == "gif" || e == "webp" || e == "bmp" ||
            e == "ico" || e == "svg" || e == "tif" || e == "tiff")
            return Glyph::Image;
        if (e == "exe" || e == "dll" || e == "so" || e == "bin" || e == "obj" || e == "lib" || e == "pdb")
            return Glyph::Cube;
        if (e == "sh" || e == "ps1" || e == "bat" || e == "cmd" || e == "zsh")
            return Glyph::Terminal;
        if (e == "json" || e == "ini" || e == "toml" || e == "yaml" || e == "yml" || e == "cfg" ||
            e == "conf" || e == "lock")
            return Glyph::Gear;
        if (e == "md" || e == "txt" || e == "log" || e == "rst" || e.empty())
            return Glyph::FileText;
        return Glyph::Code;
    }

    // A pencil at 45 degrees: the body, and a filled tip at the lower left.
    void PencilIcon(ImDrawList* dl, ImVec2 c, ImU32 col)
    {
        dl->AddLine(ImVec2(c.x - 2.0f, c.y + 2.0f), ImVec2(c.x + 4.0f, c.y - 4.0f), col, 2.6f);
        dl->AddTriangleFilled(ImVec2(c.x - 5.0f, c.y + 5.0f), ImVec2(c.x - 3.6f, c.y + 1.2f), ImVec2(c.x - 1.2f, c.y + 3.6f), col);
    }

    void Chevron(ImDrawList* dl, ImVec2 c, float open, ImU32 col)
    {
        float ang = open * 1.5707963f;
        auto R = [&](float lx, float ly) { return ImVec2(c.x + lx * cosf(ang) - ly * sinf(ang), c.y + lx * sinf(ang) + ly * cosf(ang)); };
        dl->AddLine(R(-1.8f, -3.5f), R(1.8f, 0.0f), col, 1.2f);
        dl->AddLine(R(1.8f, 0.0f), R(-1.8f, 3.5f), col, 1.2f);
    }

    // The tree. Clicking a folder opens it; clicking a file mentions it in the
    // composer as @path, relative to the working folder.
    void FileRows(ImDrawList* dl, FileNode& n, int depth, float w, float a, const std::wstring& root)
    {
        const Theme& t = theme();
        const float rh = 24.0f;
        for (size_t i = 0; i < n.kids.size(); i++)
        {
            FileNode& k = n.kids[i];
            ImGui::PushID((int)i);
            ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##row", ImVec2(w, rh));
            bool hov = ImGui::IsItemHovered();
            bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
            {
                g_menuPath = k.path; g_menuDir = k.dir;
                g_menuAt = ImGui::GetIO().MousePos;
                g_menuReq = true;
            }
            float hot = Anim(ImGui::GetID("##hot"), hov ? 1.0f : 0.0f, 20.0f);
            if (hot > 0.01f) dl->AddRectFilled(p, ImVec2(p.x + w, p.y + rh), Fade(t.ElementHover, a * hot));

            float x = p.x + 10.0f + depth * 14.0f, cy = p.y + rh * 0.5f;
            ImU32 ic = Fade(LerpCol(t.TextInactive, t.Text, hot), a);
            if (k.dir)
            {
                float ex = Anim(ImGui::GetID("##ex"), k.open ? 1.0f : 0.0f, 18.0f);
                Chevron(dl, ImVec2(x + 3.0f, cy), ex, ic);
                DrawGlyph(dl, Glyph::Folder, ImVec2(x + 11.0f, cy - 6.5f), ImVec2(x + 24.0f, cy + 6.5f), ic);
            }
            else
                DrawGlyph(dl, FileGlyphFor(k.name), ImVec2(x + 11.0f, cy - 6.5f), ImVec2(x + 24.0f, cy + 6.5f), ic, 1.2f);
            float tx = x + 31.0f;
            std::string label = Ellipsize(g_body, 13.0f, k.name, p.x + w - tx - 8.0f);
            Text(dl, g_body, 13.0f, ImVec2(tx, cy - 8.0f),
                 Fade(k.dir ? t.Text : LerpCol(t.TextInactive, t.Text, 0.55f + 0.45f * hot), a), label.c_str());

            // Two chips on the right edge of a hovered row: open the entry
            // with its default app, or copy its full path. The row itself
            // inserts a mention, so a click on either chip has to be taken
            // before it reaches that.
            const float chipH = 17.0f;
            ImVec2 openMn(p.x + w - 90.0f, cy - chipH * 0.5f), openMx(p.x + w - 54.0f, cy + chipH * 0.5f);
            ImVec2 copyMn(p.x + w - 50.0f, cy - chipH * 0.5f), copyMx(p.x + w - 6.0f, cy + chipH * 0.5f);
            bool overOpen = hov && ImGui::IsMouseHoveringRect(openMn, openMx);
            bool overCopy = hov && ImGui::IsMouseHoveringRect(copyMn, copyMx);
            if (hov && hot > 0.35f)
            {
                ImU32 bg = Fade(t.Element, a * hot), bd = Fade(t.Border, a * hot);
                dl->AddRectFilled(openMn, openMx, overOpen ? Fade(t.ElementHover, a) : bg, 4.0f);
                dl->AddRect(openMn, openMx, bd, 4.0f);
                dl->AddRectFilled(copyMn, copyMx, overCopy ? Fade(t.ElementHover, a) : bg, 4.0f);
                dl->AddRect(copyMn, copyMx, bd, 4.0f);
                ImU32 ocol = Fade(overOpen ? t.Text : t.TextInactive, a);
                DrawGlyph(dl, Glyph::ExternalLink, ImVec2(openMn.x + 12.0f, openMn.y + 2.5f),
                          ImVec2(openMn.x + 24.0f, openMn.y + 14.5f), ocol, 1.2f);
                ImGuiID cid = ImGui::GetID("##fcopy");
                bool did = (g_copiedId == cid) && (ImGui::GetTime() - g_copiedAt < 1.2);
                ImU32 ccol = Fade(overCopy || did ? t.Text : t.TextInactive, a);
                DrawGlyph(dl, did ? Glyph::Check : Glyph::Copy, ImVec2(copyMn.x + 16.0f, copyMn.y + 2.5f),
                          ImVec2(copyMn.x + 28.0f, copyMn.y + 14.5f), ccol, 1.2f);
            }
            if (clicked)
            {
                if (overOpen)
                {
                    ::ShellExecuteW(nullptr, L"open", k.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                }
                else if (overCopy)
                {
                    ImGui::SetClipboardText(Narrow(k.path).c_str());
                    g_copiedId = ImGui::GetID("##fcopy");
                    g_copiedAt = ImGui::GetTime();
                }
                else if (k.dir) { k.open = !k.open; if (k.open) LoadDir(k); }
                else
                {
                    std::wstring rel = k.path.size() > root.size() ? k.path.substr(root.size()) : k.path;
                    while (!rel.empty() && (rel[0] == L'\\' || rel[0] == L'/')) rel.erase(0, 1);
                    for (auto& ch : rel) if (ch == L'\\') ch = L'/';
                    bool gap = g_input.empty() || g_input.back() == ' ' || g_input.back() == '\n';
                    ComposerSet(std::string(gap ? "" : " ") + "@" + Narrow(rel) + " ", true);
                }
            }
            if (k.dir && k.open) FileRows(dl, k, depth + 1, w, a, root);
            ImGui::PopID();
        }
    }

    bool HasNoCase(const std::string& hay, const std::string& needle)
    {
        if (needle.empty()) return true;
        if (hay.size() < needle.size()) return false;
        for (size_t i = 0; i + needle.size() <= hay.size(); i++)
        {
            bool ok = true;
            for (size_t j = 0; j < needle.size() && ok; j++)
                ok = tolower((unsigned char)hay[i + j]) == tolower((unsigned char)needle[j]);
            if (ok) return true;
        }
        return false;
    }

    // Breadth-first so the shallowest matches win, which is what a picker
    // wants. Dot folders and the usual build trees are skipped: in a home
    // folder they outnumber everything worth mentioning. The walk stops at
    // 60 hits or 20k files, and only runs when the query changes.
    void SearchFor(const std::wstring& root, const std::string& q,
                   std::vector<std::pair<std::string, std::wstring>>& out)
    {
        std::vector<std::wstring> queue;
        queue.push_back(root);
        int visited = 0;
        for (size_t qi = 0; qi < queue.size() && out.size() < 60; qi++)
        {
            const std::wstring dir = queue[qi];
            WIN32_FIND_DATAW fd;
            HANDLE h = ::FindFirstFileW((dir + L"\\*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do
            {
                std::wstring nm = fd.cFileName;
                if (nm == L"." || nm == L".." || nm[0] == L'.') continue;
                if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                {
                    if (nm == L"node_modules" || nm == L"__pycache__" || nm == L"bin" || nm == L"obj" ||
                        nm == L"target" || nm == L"dist")
                        continue;
                    queue.push_back(dir + L"\\" + nm);
                    continue;
                }
                if (++visited > 20000) { ::FindClose(h); return; }
                std::wstring full = dir + L"\\" + nm;
                std::wstring relW = full.size() > root.size() ? full.substr(root.size()) : nm;
                while (!relW.empty() && (relW[0] == L'\\' || relW[0] == L'/')) relW.erase(0, 1);
                std::string rel = Narrow(relW);
                for (auto& ch : rel) if (ch == '\\') ch = '/';
                if (HasNoCase(rel, q)) out.push_back({ rel, full });
                if (out.size() >= 60) break;
            } while (::FindNextFileW(h, &fd));
            ::FindClose(h);
        }
    }

    // One-line text filter: a rounded field with a hint, an x once it holds
    // anything, and escape to clear it. Returns true when enter was pressed,
    // which the caller reads as "take the first row".
    bool FilterBox(ImDrawList* dl, const char* id, const char* hint, char* buf, size_t cap,
                   ImVec2 topLeft, float rightX, float a)
    {
        const Theme& t = theme();
        ImVec2 fmn = topLeft, fmx(rightX, topLeft.y + 26.0f);
        dl->AddRectFilled(fmn, fmx, Fade(t.Element, a), 6.0f);
        dl->AddRect(fmn, fmx, Fade(t.Border, a), 6.0f);
        ImGui::SetCursorScreenPos(ImVec2(fmn.x + 9.0f, fmn.y + 5.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(Fade(t.Text, a)));
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImGui::ColorConvertU32ToFloat4(Fade(t.TextInactive, a * 0.85f)));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 2.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushFont(g_body, 12.5f);
        ImGui::SetNextItemWidth(fmx.x - fmn.x - (buf[0] ? 36.0f : 18.0f));
        bool enter = ImGui::InputTextWithHint(id, hint, buf, cap, ImGuiInputTextFlags_EnterReturnsTrue);
        bool active = ImGui::IsItemActive();
        ImGui::PopFont();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(3);
        if (ImGui::IsKeyPressed(ImGuiKey_Escape) &&
            (active || (buf[0] && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))))
        {
            buf[0] = 0;
            g_escTaken = true;
        }
        // A clear button, so the filter can be dropped without hunting for
        // the field again after clicking through a row.
        if (buf[0])
        {
            ImGui::SetCursorScreenPos(ImVec2(fmx.x - 26.0f, fmn.y + 4.0f));
            ImGui::InvisibleButton("##fclear", ImVec2(20.0f, fmx.y - fmn.y - 8.0f));
            float k = ImGui::IsItemHovered() ? 1.0f : 0.0f;
            ImVec2 c(fmx.x - 16.0f, (fmn.y + fmx.y) * 0.5f);
            ImU32 xc = Fade(LerpCol(t.TextInactive, t.Text, k), a);
            dl->AddLine(ImVec2(c.x - 3.0f, c.y - 3.0f), ImVec2(c.x + 3.0f, c.y + 3.0f), xc, 1.2f);
            dl->AddLine(ImVec2(c.x + 3.0f, c.y - 3.0f), ImVec2(c.x - 3.0f, c.y + 3.0f), xc, 1.2f);
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) buf[0] = 0;
        }
        return enter;
    }
    // Inserts "@relative" into the composer, with a space if the draft needs one.
    void Mention(const std::string& rel)
    {
        bool gap = g_input.empty() || g_input.back() == ' ' || g_input.back() == '\n';
        ComposerSet(std::string(gap ? "" : " ") + "@" + rel + " ", true);
    }

    // One row per match: the name, and the folder it sits in, dimmed.
    void MatchRows(ImDrawList* dl, ImVec2 mn, float w, float a)
    {
        const Theme& t = theme();
        const float rh = 24.0f;
        for (size_t i = 0; i < g_fileHits.size(); i++)
        {
            const std::string& rel = g_fileHits[i].first;
            ImGui::PushID((int)i);
            ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##mrow", ImVec2(w, rh));
            bool hov = ImGui::IsItemHovered();
            bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
            float hot = Anim(ImGui::GetID("##hot"), hov ? 1.0f : 0.0f, 20.0f);
            if (hot > 0.01f) dl->AddRectFilled(p, ImVec2(p.x + w, p.y + rh), Fade(t.ElementHover, a * hot));
            float cy = p.y + rh * 0.5f;
            size_t cut = rel.find_last_of('/');
            std::string base = cut == std::string::npos ? rel : rel.substr(cut + 1);
            DrawGlyph(dl, FileGlyphFor(base), ImVec2(mn.x + 21.0f, cy - 6.5f), ImVec2(mn.x + 34.0f, cy + 6.5f),
                      Fade(LerpCol(t.TextInactive, t.Text, hot), a), 1.2f);
            std::string dirp = cut == std::string::npos ? std::string() : rel.substr(0, cut);
            float room = w - 44.0f;
            float dw = dirp.empty() ? 0.0f : TextW(g_mono, 10.5f, dirp.c_str()) + 8.0f;
            if (dw > room * 0.55f) dw = room * 0.55f;
            std::string shown = Ellipsize(g_body, 13.0f, base, room - dw);
            Text(dl, g_body, 13.0f, ImVec2(p.x + 42.0f, cy - 8.0f),
                 Fade(LerpCol(t.TextInactive, t.Text, 0.55f + 0.45f * hot), a), shown.c_str());
            if (!dirp.empty())
                Text(dl, g_mono, 10.5f, ImVec2(p.x + w - dw, cy - 6.0f), Fade(t.TextInactive, a * 0.75f),
                     Ellipsize(g_mono, 10.5f, dirp, dw - 8.0f).c_str());
            if (clicked) Mention(rel);
            ImGui::PopID();
        }
    }

    void FilesTab(ImDrawList* dl, ImVec2 mn, ImVec2 mx, float a)
    {
        const Theme& t = theme();
        chat::State& st = chat::Get();
        std::wstring root = Widen(st.cwd.c_str());
        if (g_rootFor != st.cwd)
        {
            g_root = FileNode();
            g_root.path = root;
            g_root.dir = true;
            LoadDir(g_root);
            g_rootFor = st.cwd;
            g_doneTools = -1;
        }
        // Re-read the tree whenever the agent finishes a tool call: it may have
        // written or moved files.
        int done = 0;
        for (const auto& m : st.msgs)
            for (const auto& b : m.blocks)
                if (b.kind == chat::Block::Tool && b.done) done++;
        if (done != g_doneTools) { if (g_doneTools >= 0) LoadDir(g_root); g_doneTools = done; }

        // Header: the folder's name, and a refresh link.
        size_t slash = st.cwd.find_last_of("\\/");
        std::string name = slash == std::string::npos ? st.cwd : st.cwd.substr(slash + 1);
        if (name.empty()) name = st.cwd;
        const char* rl = "refresh";
        float rw = TextW(g_mono, 11.0f, rl);
        ImVec2 rmn(mx.x - 20.0f - rw - 6.0f, mn.y + 6.0f), rmx(mx.x - 8.0f, mn.y + 28.0f);
        ImGui::SetCursorScreenPos(rmn);
        ImGui::InvisibleButton("##refresh", ImVec2(rmx.x - rmn.x, rmx.y - rmn.y));
        bool rh = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) LoadDir(g_root);
        DrawGlyph(dl, Glyph::RotateCw, ImVec2(rmn.x, mn.y + 10.0f), ImVec2(rmn.x + 12.0f, mn.y + 22.0f),
                  Fade(rh ? t.Text : t.TextInactive, a), 1.2f);
        Text(dl, g_mono, 11.0f, ImVec2(rmn.x + 17.0f, mn.y + 11.0f), Fade(rh ? t.Text : t.TextInactive, a), rl);
        std::string shown = Ellipsize(g_semi, 13.5f, name, rmn.x - mn.x - 40.0f);
        DrawGlyph(dl, Glyph::FolderOpen, ImVec2(mn.x + 14.0f, mn.y + 9.0f), ImVec2(mn.x + 27.0f, mn.y + 22.0f),
                  Fade(t.TextInactive, a), 1.2f);
        Text(dl, g_semi, 13.5f, ImVec2(mn.x + 32.0f, mn.y + 9.0f), Fade(t.Text, a), shown.c_str());

        // Filter: a line under the header. It narrows the tree to the paths
        // that match, searched from disk, so folders that were never opened
        // still turn up.
        float fmTop = mn.y + 31.0f;
        bool picked = FilterBox(dl, "##filefilter", "filter files", g_fileQuery, sizeof(g_fileQuery),
                               ImVec2(mn.x + 8.0f, fmTop), mx.x - 8.0f, a);

        if (g_fileQueryRun != g_fileQuery)
        {
            g_fileQueryRun = g_fileQuery;
            g_fileHits.clear();
            if (g_fileQuery[0]) SearchFor(root, g_fileQuery, g_fileHits);
        }
        if (picked && !g_fileHits.empty()) { Mention(g_fileHits[0].first); g_fileQuery[0] = 0; }

        BeginScroll("##files", ImVec2(mn.x, fmTop + 34.0f), mx);
        float w = ImGui::GetContentRegionAvail().x;
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        if (g_fileQuery[0])
        {
            if (g_fileHits.empty())
                Text(cdl, g_mono, 11.5f, ImVec2(mn.x + 14.0f, ImGui::GetCursorScreenPos().y + 6.0f), Fade(t.TextInactive, a), "no match");
            MatchRows(cdl, mn, w, a);
        }
        else
        {
            if (g_root.kids.empty())
                Text(cdl, g_mono, 11.5f, ImVec2(mn.x + 14.0f, ImGui::GetCursorScreenPos().y + 6.0f), Fade(t.TextInactive, a), "empty folder");
            FileRows(cdl, g_root, 0, w, a, root);
        }
        ImGui::Dummy(ImVec2(w, 8.0f));
        EndScroll();

        // The right-click menu: what the row is, for the clipboard or for the
        // folder itself. Opened after the tree so its ID is the pane's, not
        // the row's, and drawn last so nothing in the scroll region covers it.
        if (g_menuReq)
        {
            g_menuReq = false;
            ImGui::SetNextWindowPos(g_menuAt);
            ImGui::OpenPopup("##filerowmenu");
        }
        // The app paints its own backgrounds, so ImGui's window colours are
        // transparent: a stock popup would let the tree show through it.
        ImGui::PushStyleColor(ImGuiCol_PopupBg, Fade(t.Section, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_Border, Fade(t.Border, 1.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 3.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
        if (ImGui::BeginPopup("##filerowmenu"))
        {
            std::wstring name = g_menuPath;
            size_t slash = name.find_last_of(L"\\/");
            if (slash != std::wstring::npos) name = name.substr(slash + 1);
            if (ImGui::Selectable("copy path")) ImGui::SetClipboardText(Narrow(g_menuPath).c_str());
            if (ImGui::Selectable("copy name")) ImGui::SetClipboardText(Narrow(name).c_str());
            if (!g_menuDir && ImGui::Selectable("mention in the composer"))
            {
                std::wstring rel = g_menuPath.size() > root.size() ? g_menuPath.substr(root.size()) : g_menuPath;
                while (!rel.empty() && (rel[0] == L'\\' || rel[0] == L'/')) rel.erase(0, 1);
                for (auto& ch : rel) if (ch == L'\\') ch = L'/';
                Mention(Narrow(rel));
            }
            ImGui::Separator();
            if (ImGui::Selectable(g_menuDir ? "open folder" : "open with default app"))
                ::ShellExecuteW(nullptr, L"open", g_menuPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            if (ImGui::Selectable("reveal in explorer"))
            {
                if (g_menuDir)
                    ::ShellExecuteW(nullptr, L"open", g_menuPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                else
                {
                    std::wstring arg = L"/select,\"" + g_menuPath + L"\"";
                    ::ShellExecuteW(nullptr, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
    }

    // Chats sort into five buckets by when they were last touched. Returns the
    // bucket index for a sortKey in unix seconds, measured against the local
    // day's start computed in `todayStart`.
    enum { Bk_Today = 0, Bk_Yesterday, Bk_Week, Bk_Month, Bk_Older, Bk_Count };
    const char* kBucketLabel[Bk_Count] = { "TODAY", "YESTERDAY", "LAST 7 DAYS", "LAST 30 DAYS", "OLDER" };

    int BucketOf(long long when, long long todayStart)
    {
        if (when >= todayStart)                   return Bk_Today;
        if (when >= todayStart - 86400LL)         return Bk_Yesterday;
        if (when >= todayStart - 7LL  * 86400LL)  return Bk_Week;
        if (when >= todayStart - 30LL * 86400LL)  return Bk_Month;
        return Bk_Older;
    }

    long long LocalTodayStart()
    {
        time_t now = time(nullptr);
        struct tm lt;
        if (localtime_s(&lt, &now) != 0) return (long long)now;
        lt.tm_hour = 0; lt.tm_min = 0; lt.tm_sec = 0;
        return (long long)mktime(&lt);
    }

    // Claude's history is files on disk, so it can be read the moment a chat
    // starts; an ACP agent answers session/list once it is up.
    void EnsureHistory()
    {
        chat::State& st = chat::Get();
        if (g_historyFor != g_startCount && (IsClaude() || st.ready))
        {
            chat::RefreshHistory();
            g_historyFor = g_startCount;
        }
    }

    void ChatsTab(ImDrawList* dl, ImVec2 mn, ImVec2 mx, float a)
    {
        const Theme& t = theme();
        chat::State& st = chat::Get();
        EnsureHistory();

        if (WipeButton("##newchat", ImVec2(mn.x + 12.0f, mn.y + 10.0f), ImVec2(mx.x - 12.0f, mn.y + 42.0f), "New chat", a, false,
                       Glyph::Plus, false, 13.0f))
            StartChat();

        // The same filter line as the file tree, so the two tabs behave alike.
        bool chatPick = FilterBox(dl, "##chatfilter", "filter chats", g_chatQuery, sizeof(g_chatQuery),
                                  ImVec2(mn.x + 8.0f, mn.y + 48.0f), mx.x - 8.0f, a);
        // Enter searches the transcripts themselves, which is the only way to
        // find a chat by what was said in it rather than by its title.
        if (chatPick && strlen(g_chatQuery) >= 3)
        {
            chat::SearchHistoryText(g_chatQuery, g_chatHits);
            g_chatHitsQ = g_chatQuery;
        }
        if (g_chatHitsQ != g_chatQuery) { g_chatHits.clear(); g_chatHitsQ.clear(); }

        BeginScroll("##chats", ImVec2(mn.x, mn.y + 82.0f), mx);
        ImDrawList* cdl = ImGui::GetWindowDrawList();
        float w = ImGui::GetContentRegionAvail().x;
        if (st.history.empty())
            Text(cdl, g_mono, 11.5f, ImVec2(mn.x + 14.0f, ImGui::GetCursorScreenPos().y + 6.0f), Fade(t.TextInactive, a),
                 "no past chats in this folder");

        const float rh = 48.0f;
        const long long today = LocalTodayStart();
        int lastBucket = -1;
        std::string pendingDelete, pendingRename;
        static std::string armedDelete;     // the row whose trash was clicked once

        // The open chat, until something is sent in it: it's deleted if left
        // empty (chat::Stop), so it isn't listed.
        bool openUnused = true;
        for (const auto& m : st.msgs) if (m.role == chat::Message::User) { openUnused = false; break; }

        int shownChats = 0;
        for (size_t i = 0; i < st.history.size(); i++)
        {
            const chat::SessionInfo& h = st.history[i];
            if (openUnused && !IsClaude() && h.id == st.sessionId) continue;
            const chat::TextHit* textHit = nullptr;
            if (!g_chatHitsQ.empty() && g_chatHitsQ == g_chatQuery)
                for (const auto& x : g_chatHits)
                    if (x.id == h.id) { textHit = &x; break; }
            bool titleHit = !g_chatQuery[0] || HasNoCase(h.title, g_chatQuery);
            if (!titleHit && !textHit) continue;
            shownChats++;

            int bk = BucketOf(h.sortKey, today);
            if (!g_chatQuery[0] && bk != lastBucket)
            {
                // Bucket header: a thin uppercase label with a hairline under it.
                ImVec2 hp = ImGui::GetCursorScreenPos();
                if (lastBucket != -1) ImGui::Dummy(ImVec2(w, 8.0f));
                hp = ImGui::GetCursorScreenPos();
                Text(cdl, g_mono, 10.5f, ImVec2(hp.x + 14.0f, hp.y + 10.0f), Fade(t.TextInactive, a * 0.75f), kBucketLabel[bk]);
                cdl->AddLine(ImVec2(hp.x + 14.0f, hp.y + 26.0f), ImVec2(hp.x + w - 14.0f, hp.y + 26.0f), Fade(t.Border, a * 0.6f));
                ImGui::Dummy(ImVec2(w, 30.0f));
                lastBucket = bk;
            }

            if (g_renameId == h.id)
            {
                // Renaming: the row is an input. No row button underneath, so
                // the input gets every click. Enter or clicking away saves; Esc
                // cancels; an empty name goes back to the agent's title.
                ImGui::PushID((int)i);
                ImVec2 p = ImGui::GetCursorScreenPos();
                cdl->AddRectFilled(p, ImVec2(p.x + w, p.y + rh), Fade(t.Element, a));
                cdl->AddRectFilled(p, ImVec2(p.x + 2.0f, p.y + rh), Fade(t.Accent, a));
                ImGui::SetCursorScreenPos(ImVec2(p.x + 10.0f, p.y + 5.0f));
                ImGui::SetNextItemWidth(w - 20.0f);
                ImGui::PushStyleColor(ImGuiCol_FrameBg, ImGui::ColorConvertU32ToFloat4(t.Content));
                ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(t.Accent));
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(t.Text));
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 3.0f));
                ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
                ImGui::PushFont(g_body, 13.0f);
                if (g_renameFocus) { ImGui::SetKeyboardFocusHere(); g_renameFocus = false; }
                bool commit = ImGui::InputText("##rename", g_renameBuf, sizeof(g_renameBuf),
                                               ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
                bool esc = ImGui::IsKeyPressed(ImGuiKey_Escape) && (ImGui::IsItemActive() || ImGui::IsItemDeactivated());
                if (esc) g_escTaken = true;
                bool left = ImGui::IsItemDeactivated();
                ImGui::PopFont();
                ImGui::PopStyleVar(3);
                ImGui::PopStyleColor(3);
                Text(cdl, g_mono, 10.5f, ImVec2(p.x + 14.0f, p.y + 31.0f), Fade(t.TextInactive, a * 0.8f),
                     "enter to save   esc to cancel");
                ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + rh));
                ImGui::PopID();
                if (esc) g_renameId.clear();
                else if (commit || left) { pendingRename = h.id; g_renameId.clear(); }
                continue;
            }

            ImGui::PushID((int)i);
            ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##chat", ImVec2(w, rh));
            bool hov = ImGui::IsItemHovered();
            bool cur = !st.sessionId.empty() && h.id == st.sessionId;
            bool rowClicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
            float hot = Anim(ImGui::GetID("##hot"), hov ? 1.0f : 0.0f, 20.0f);
            ImVec2 rmx(p.x + w, p.y + rh);
            if (cur) cdl->AddRectFilled(p, rmx, Fade(t.Element, a));
            else if (hot > 0.01f) cdl->AddRectFilled(p, rmx, Fade(t.ElementHover, a * hot));
            if (cur) cdl->AddRectFilled(p, ImVec2(p.x + 2.0f, rmx.y), Fade(t.Accent, a));

            // Trash, revealed on hover. It's hit-tested inside the row's own
            // button: a second, overlapping button never gets the click (ImGui
            // gives hover to the item submitted first, so the row opened
            // instead), and placing one moves the layout cursor, which stacked
            // every later row 13px too high. Deleting is permanent, so the first
            // click arms it and a second deletes; leaving the row disarms. The
            // open chat has no trash.
            const float tbSz = 22.0f;
            ImVec2 tbMn(rmx.x - tbSz - 10.0f, p.y + (rh - tbSz) * 0.5f);
            ImVec2 tbMx(tbMn.x + tbSz, tbMn.y + tbSz);
            bool canDel = !cur;
            bool overDel = canDel && hov && ImGui::IsMouseHoveringRect(tbMn, tbMx);
            if (armedDelete == h.id && !hov) armedDelete.clear();
            bool armed = canDel && armedDelete == h.id;
            float delHot = Anim(ImGui::GetID("##delhot"), overDel ? 1.0f : 0.0f, 16.0f);
            float reveal = canDel ? VMax(hot, armed ? 1.0f : 0.0f) : 0.0f;
            float armW = 0.0f;
            if (reveal > 0.01f)
            {
                ImU32 box = armed ? t.Risky : LerpCol(t.ElementHover, t.Element, delHot);
                cdl->AddRectFilled(tbMn, tbMx, Fade(box, a * reveal));
                DrawGlyph(cdl, Glyph::Trash, ImVec2(tbMn.x + 4.0f, tbMn.y + 4.0f), ImVec2(tbMx.x - 4.0f, tbMx.y - 4.0f),
                          Fade(armed ? t.AccentText : LerpCol(t.TextInactive, t.Text, delHot), a * reveal));
                if (armed)
                {
                    const char* q = "delete?";
                    armW = TextW(g_mono, 11.0f, q) + 8.0f;
                    Text(cdl, g_mono, 11.0f, ImVec2(tbMn.x - armW, tbMn.y + 4.0f), Fade(t.Risky, a), q);
                }
            }
            if (rowClicked && overDel)
            {
                if (armed) { pendingDelete = h.id; armedDelete.clear(); }
                else armedDelete = h.id;
                rowClicked = false;
            }

            // Pencil, left of the trash (or in its place on the open chat):
            // renames in place. Hit-tested inside the row like the trash.
            ImVec2 pnMn(canDel ? tbMn.x - tbSz - 4.0f : tbMn.x, tbMn.y);
            ImVec2 pnMx(pnMn.x + tbSz, pnMn.y + tbSz);
            bool overPen = hov && !armed && ImGui::IsMouseHoveringRect(pnMn, pnMx);
            float penReveal = armed ? 0.0f : hot;
            if (penReveal > 0.01f)
            {
                cdl->AddRectFilled(pnMn, pnMx, Fade(overPen ? t.Element : t.ElementHover, a * penReveal));
                PencilIcon(cdl, ImVec2((pnMn.x + pnMx.x) * 0.5f, (pnMn.y + pnMx.y) * 0.5f),
                           Fade(overPen ? t.Text : t.TextInactive, a * penReveal));
            }
            if (rowClicked && overPen)
            {
                g_renameId = h.id;
                snprintf(g_renameBuf, sizeof(g_renameBuf), "%s", h.title == "(untitled)" ? "" : h.title.c_str());
                g_renameFocus = true;
                rowClicked = false;
            }

            // A chat with a draft keeps it: the row says so with a dot, and the
            // dot costs the title six pixels.
            auto draftIt = g_drafts.find(h.id);
            bool hasDraft = draftIt != g_drafts.end() && !draftIt->second.empty();
            float titleMaxW = (penReveal > 0.01f ? pnMn.x - p.x - 22.0f - armW : w - 28.0f) - (hasDraft ? 8.0f : 0.0f);
            std::string title = Ellipsize(g_body, 13.0f, h.title, titleMaxW);
            Text(cdl, g_body, 13.0f, ImVec2(p.x + 14.0f, p.y + 8.0f), Fade(cur || hov ? t.Text : LerpCol(t.TextInactive, t.Text, 0.7f), a), title.c_str());
            if (hasDraft)
                cdl->AddCircleFilled(ImVec2(p.x + 20.0f + TextW(g_body, 13.0f, title.c_str()), p.y + 15.0f), 2.5f,
                                     Fade(t.Accent, a));
            if (textHit && !titleHit)
            {
                // Found by what was said, not by the title: the row carries
                // the line it was said in, and the date makes way for it.
                std::string snip = Ellipsize(g_mono, 11.0f, textHit->snippet, w - 30.0f);
                Text(cdl, g_mono, 11.0f, ImVec2(p.x + 14.0f, p.y + 27.0f), Fade(t.TextInactive, a * 0.95f), snip.c_str());
            }
            else
                Text(cdl, g_mono, 11.0f, ImVec2(p.x + 14.0f, p.y + 27.0f), Fade(t.TextInactive, a * 0.8f), h.when.c_str());

            ImGui::PopID();

            if (rowClicked && !cur) { StartChat(h.id); break; }
        }

        if (g_chatQuery[0] && shownChats == 0 && !st.history.empty())
        {
            // Say what was tried: a title filter is cheap and a text search
            // is not, so the reader is never left guessing which one ran.
            bool searched = (g_chatHitsQ == g_chatQuery && !g_chatHitsQ.empty());
            const char* none = searched ? "no chat mentions that"
                                        : strlen(g_chatQuery) >= 3 ? "no title match - enter to search inside"
                                                                   : "no match";
            Text(cdl, g_mono, 11.5f, ImVec2(mn.x + 14.0f, mn.y + 92.0f), Fade(t.TextInactive, a), none);
        }

        // After the loop: deleting erases from st.history, which is being
        // iterated above. The row is dropped at once; an ACP agent's list is
        // re-read when its reply lands (see chat::DeleteSession).
        if (!pendingDelete.empty()) chat::DeleteSession(pendingDelete);
        if (!pendingRename.empty()) chat::RenameSession(pendingRename, g_renameBuf);

        ImGui::Dummy(ImVec2(w, 8.0f));
        EndScroll();
    }

    void Sidebar(ImDrawList* dl, ImVec2 mn, ImVec2 mx, float a)
    {
        const Theme& t = theme();
        float w = mx.x - mn.x;
        dl->AddRectFilled(mn, mx, Fade(t.Section, a));
        dl->AddLine(ImVec2(mx.x - 0.5f, mn.y), ImVec2(mx.x - 0.5f, mx.y), Fade(t.Border, a));

        // Two tabs, with an indicator that slides between them.
        const float th = 38.0f;
        const char* tabs[2] = { "FILES", "CHATS" };
        float tw = w * 0.5f;
        for (int i = 0; i < 2; i++)
        {
            ImVec2 tmn(mn.x + i * tw, mn.y);
            ImGui::SetCursorScreenPos(tmn);
            ImGui::PushID(i);
            ImGui::InvisibleButton("##sidetab", ImVec2(tw, th));
            bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) g_sideTab = i;
            float hot = Anim(ImGui::GetID("##hot"), hov ? 1.0f : 0.0f, 16.0f);
            float on = Anim(ImGui::GetID("##on"), g_sideTab == i ? 1.0f : 0.0f, 16.0f);
            ImGui::PopID();
            const Glyph tg = i == 0 ? Glyph::Folder : Glyph::MessageSquare;
            float lw = TextW(g_mono, 11.5f, tabs[i]);
            float gx = tmn.x + (tw - (13.0f + 7.0f + lw)) * 0.5f;
            ImU32 tc = Fade(LerpCol(t.TextInactive, t.Text, VMax(on, hot * 0.6f)), a);
            DrawGlyph(dl, tg, ImVec2(gx, tmn.y + 12.5f), ImVec2(gx + 13.0f, tmn.y + 25.5f), tc, 1.2f);
            Text(dl, g_mono, 11.5f, ImVec2(gx + 20.0f, tmn.y + 13.0f), tc, tabs[i]);
        }
        float ix = Anim(ImGui::GetID("##sideind"), mn.x + g_sideTab * tw, 16.0f);
        dl->AddLine(ImVec2(mn.x, mn.y + th - 0.5f), ImVec2(mx.x, mn.y + th - 0.5f), Fade(t.Border, a));
        dl->AddRectFilled(ImVec2(ix + 22.0f, mn.y + th - 2.0f), ImVec2(ix + tw - 22.0f, mn.y + th), Fade(t.Accent, a));

        ImVec2 cmn(mn.x, mn.y + th), cmx(mx.x - 1.0f, mx.y);
        if (g_sideTab == 0) FilesTab(dl, cmn, cmx, a);
        else ChatsTab(dl, cmn, cmx, a);
    }

    // ================================================================ chat: header
    // The chat's title and agent / model on the left; context meter, cost and
    // state on the right.
    void Header(ImDrawList* dl, ImVec2 mn, float w, float a)
    {
        const Theme& t = theme();
        const chat::State& st = chat::Get();
        float cy = mn.y + kHeaderH * 0.5f;

        // Right side, laid out from the edge inward.
        float rx = mn.x + w - kPad;
        // A tool waiting on an answer outranks the turn state, and says what
        // the taskbar title says: sitting in "working" is technically true and
        // tells nobody that the turn is stuck until they click.
        bool needsYou = false;
        for (const auto& m : st.msgs)
        {
            for (const auto& b : m.blocks) if (b.perm == chat::Perm::Pending) { needsYou = true; break; }
            if (needsYou) break;
        }
        const char* state = needsYou ? "needs you" : !st.running ? "ended" : !st.ready ? "starting" : st.busy ? "working" : "ready";
        float sw = TextW(g_mono, 11.5f, state);
        Text(dl, g_mono, 11.5f, ImVec2(rx - sw, cy - 7.0f), Fade(needsYou ? t.Risky : st.busy ? t.Text : t.TextInactive, a), state);
        rx -= sw + 10.0f;
        float k = (st.busy || needsYou) ? 0.4f + 0.6f * (0.5f + 0.5f * sinf((float)ImGui::GetTime() * 5.0f)) : 1.0f;
        ImU32 dot = needsYou ? t.Risky : !st.running ? t.Risky : st.ready ? t.Text : t.TextInactive;
        dl->AddRectFilled(ImVec2(rx - 6.0f, cy - 3.0f), ImVec2(rx, cy + 3.0f), Fade(dot, a * k));
        rx -= 6.0f + 20.0f;

        char cost[32];
        snprintf(cost, sizeof(cost), "$%.4f", st.cost);
        float cw = TextW(g_mono, 11.5f, cost);
        DrawGlyph(dl, Glyph::DollarSign, ImVec2(rx - cw - 15.0f, cy - 6.0f), ImVec2(rx - cw - 4.0f, cy + 5.0f),
                  Fade(t.TextInactive, a * 0.85f), 1.2f);
        Text(dl, g_mono, 11.5f, ImVec2(rx - cw, cy - 7.0f), Fade(t.TextInactive, a), cost);
        rx -= cw + 20.0f;

        if (st.ctxSize > 0)
        {
            // Context use: a thin meter and its percentage.
            float frac = Clamp01((float)((double)st.ctxUsed / (double)st.ctxSize));
            // The fill travels rather than jumping: context grows in chunks, and a
            // bar that snaps between frames reads as a flicker. Amber comes before
            // red, so the warning arrives before the wall does.
            float fill = Anim(ImGui::GetID("##ctxfill"), frac, 6.0f);
            const float mw = 72.0f;
            dl->AddRectFilled(ImVec2(rx - mw, cy - 2.0f), ImVec2(rx, cy + 2.0f), Fade(t.Border, a));
            dl->AddRectFilled(ImVec2(rx - mw, cy - 2.0f), ImVec2(rx - mw + mw * fill, cy + 2.0f),
            Fade(LerpCol(t.Text, t.Risky, Clamp01((fill - 0.62f) / 0.33f)), a));
            rx -= mw + 8.0f;
            char pct[24];
            snprintf(pct, sizeof(pct), "ctx %d%%", (int)(frac * 100.0f + 0.5f));
            float pw = TextW(g_mono, 11.5f, pct);
            Text(dl, g_mono, 11.5f, ImVec2(rx - pw, cy - 7.0f), Fade(t.TextInactive, a), pct);
            // The numbers behind the meter, on hover: a percentage is enough
            // to glance at, and the counts are what you need when it climbs.
            ImGui::SetCursorScreenPos(ImVec2(rx - pw - 2.0f, cy - 9.0f));
            ImGui::InvisibleButton("##ctxmeter", ImVec2(pw + mw + 12.0f, 18.0f));
            char tip[96];
            snprintf(tip, sizeof(tip), "%lldk of %lldk tokens in context", st.ctxUsed / 1000, st.ctxSize / 1000);
            Tooltip(tip);
            rx -= pw + 20.0f;
        }

        // Left: title, then "<agent> · <model>" under it.
        std::string title = chat::SessionTitle();
        if (title.empty()) title = "New chat";
        // Switching sessions swaps the title with a short cross-fade: the
        // page changes under the text, so the text should not just blink.
        static std::string titleWas, titleOld;
        static float titleSwap = 1.0f, titleSwapV = 0.0f;
        if (title != titleWas)
        {
            titleOld = titleWas;
            titleWas = title;
            titleSwap = 0.0f;
        }
        titleSwap = Spring(titleSwap, titleSwapV, 1.0f, 13.0f, Dt());
        float tsw = EaseF(Ease::OutCubic, titleSwap);
        float lx = mn.x + kPad, maxW = rx - lx - 10.0f;
        if (maxW > 40.0f)
        {
            if (tsw < 0.999f && !titleOld.empty())
            {
                std::string prev = Ellipsize(g_semi, 15.0f, titleOld, maxW);
                Text(dl, g_semi, 15.0f, ImVec2(lx, cy - 18.0f - 5.0f * tsw),
                Fade(t.Text, a * (1.0f - tsw)), prev.c_str());
            }
            std::string shown = Ellipsize(g_semi, 15.0f, title, maxW);
            Text(dl, g_semi, 15.0f, ImVec2(lx, cy - 18.0f + 5.0f * (1.0f - tsw)),
            Fade(t.Text, a * tsw), shown.c_str());
            std::string model = st.modelValue;
            for (const auto& c : st.models) if (c.value == st.modelValue) model = c.name;
            std::string jb = st.jbOn ? st.jbTitle : std::string("off");
            std::string sub = std::string(AgentCrumb()) + (model.empty() ? "" : "  .  " + model) +
                              "  .  jb " + jb;
            sub = Ellipsize(g_mono, 11.0f, sub, maxW - 17.0f);
            // A jailbreak that was asked for and did not land is the one thing
            // on this line worth a colour: a session quietly running without it
            // looks identical to one running with it.
            const bool jbMiss = st.jbOn && !st.jbDelivered;
            ImU32 subCol = Fade(jbMiss ? t.Risky : t.TextInactive, a);
            DrawGlyph(dl, st.jbOn ? Glyph::Sparkles : Glyph::Cpu,
                      ImVec2(lx, cy + 2.0f), ImVec2(lx + 12.0f, cy + 14.0f), subCol, 1.2f);
            Text(dl, g_mono, 11.0f, ImVec2(lx + 17.0f, cy + 3.0f), subCol, sub.c_str());
        }

        // The turn ending is worth a mark of its own: a green edge that fades
        // out, so a finish is visible without reading the state word.
        static bool wasBusy = false;
        static float doneFlash = 0.0f;
        if (st.busy) wasBusy = true;
        else if (wasBusy) { wasBusy = false; doneFlash = 1.0f; }
        doneFlash = VMax(0.0f, doneFlash - Dt() * 1.5f);
        if (doneFlash > 0.01f)
            dl->AddRectFilled(ImVec2(mn.x, mn.y + kHeaderH - 1.0f), ImVec2(mn.x + w, mn.y + kHeaderH),
            Fade(t.Positive, 0.8f * doneFlash));

        // A turn in flight keeps a light moving along the header edge: the
        // state word already says working, and this is the part you catch
        // from the corner of your eye without reading anything.
        float act = Anim(ImGui::GetID("##headeract"), (st.busy || needsYou) ? 1.0f : 0.0f, 7.0f);
        if (act > 0.01f)
        {
            const float seg = 120.0f, mid = seg * 0.5f;
            const float span = w + seg * 2.0f;
            const float ph = fmodf((float)ImGui::GetTime() * 0.42f, 1.0f);
            const float x = mn.x - seg + span * EaseF(Ease::InOutCubic, ph);
            const float y0 = mn.y + kHeaderH - 2.0f;
            ImU32 hot = needsYou ? t.Risky : t.Accent;
            ImU32 c0 = Fade(hot, 0.0f), c1 = Fade(hot, 0.8f * act);
            dl->PushClipRect(ImVec2(mn.x, y0), ImVec2(mn.x + w, mn.y + kHeaderH), true);
            dl->AddRectFilledMultiColor(ImVec2(x, y0), ImVec2(x + mid, y0 + 2.0f), c0, c1, c1, c0);
            dl->AddRectFilledMultiColor(ImVec2(x + mid, y0), ImVec2(x + seg, y0 + 2.0f), c1, c0, c0, c1);
            dl->PopClipRect();
        }
    }

    // ================================================================ chat: queue
    const float kQueueRowH = 30.0f;
    const int   kQueueShown = 4;

    float QueueHeight()
    {
        if (g_queue.empty()) return 0.0f;
        int rows = VMin((int)g_queue.size(), kQueueShown) + ((int)g_queue.size() > kQueueShown ? 1 : 0);
        return rows * (kQueueRowH + 4.0f);
    }

    // Queued messages stacked above the composer, oldest (next to go) at the
    // top. The x on each removes it.
    void QueueRows(ImDrawList* dl, ImVec2 mn, float w, float a)
    {
        const Theme& t = theme();
        int shown = VMin((int)g_queue.size(), kQueueShown);
        int remove = -1;
        for (int i = 0; i < shown; i++)
        {
            ImVec2 p(mn.x, mn.y + i * (kQueueRowH + 4.0f)), q(mn.x + w, p.y + kQueueRowH);
            dl->AddRectFilled(p, q, Fade(t.Section, a));
            dl->AddRect(p, q, Fade(t.Border, a));
            Caps(dl, ImVec2(p.x + 12.0f, p.y + 9.0f), i == 0 ? "NEXT" : "QUEUED", a);
            const Queued& qm = g_queue[(size_t)i];
            std::string text = qm.text.empty() ? std::string("(image)") : FirstLineOf(qm.text);
            if (!qm.atts.empty() && !qm.text.empty()) text += "   + image";
            text = Ellipsize(g_body, 13.0f, text, w - 120.0f);
            Text(dl, g_body, 13.0f, ImVec2(p.x + 72.0f, p.y + 7.0f), Fade(t.Text, a), text.c_str());

            ImVec2 xmn(q.x - 28.0f, p.y + 3.0f), xmx(q.x - 4.0f, q.y - 3.0f);
            ImGui::SetCursorScreenPos(xmn);
            ImGui::PushID(i);
            ImGui::InvisibleButton("##unqueue", ImVec2(xmx.x - xmn.x, xmx.y - xmn.y));
            bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) remove = i;
            ImGui::PopID();
            ImVec2 c((xmn.x + xmx.x) * 0.5f, (xmn.y + xmx.y) * 0.5f);
            ImU32 xc = Fade(hov ? t.Text : t.TextInactive, a);
            dl->AddLine(ImVec2(c.x - 4.0f, c.y - 4.0f), ImVec2(c.x + 4.0f, c.y + 4.0f), xc, 1.3f);
            dl->AddLine(ImVec2(c.x - 4.0f, c.y + 4.0f), ImVec2(c.x + 4.0f, c.y - 4.0f), xc, 1.3f);
        }
        if ((int)g_queue.size() > kQueueShown)
        {
            char more[32];
            snprintf(more, sizeof(more), "+%d more queued", (int)g_queue.size() - kQueueShown);
            Text(dl, g_mono, 11.0f, ImVec2(mn.x + 12.0f, mn.y + shown * (kQueueRowH + 4.0f) + 8.0f), Fade(t.TextInactive, a), more);
        }
        if (remove >= 0) g_queue.erase(g_queue.begin() + remove);
    }

    // ================================================================ chat view
    // ================================================================ chat: palette
    bool FoldHas(const std::string& hay, const std::string& needle)
    {
        if (needle.empty()) return true;
        if (hay.size() < needle.size()) return false;
        auto low = [](char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; };
        for (size_t i = 0; i + needle.size() <= hay.size(); i++)
        {
            size_t j = 0;
            while (j < needle.size() && low(hay[i + j]) == low(needle[j])) j++;
            if (j == needle.size()) return true;
        }
        return false;
    }

    struct PalRow { int kind; int act; std::string id; std::string label; std::string sub; };

    // Runs the row that was picked. Everything that swaps the chat state goes
    // through a flag the next frame picks up: Start() recycles the history this
    // frame is still holding.
    // The conversation as markdown, for the export command: the prompts, the
    // replies, and every tool call with the output it produced. Thinking stays
    // out - it is collapsed on screen too - and nothing is trimmed, so the file
    // is the transcript rather than a summary of it.
    std::string TranscriptMarkdown(const chat::State& st)
    {
        std::string title = "chat";
        for (const chat::Message& m : st.msgs)
            if (m.role == chat::Message::User && !m.text.empty())
            {
                title = m.text.substr(0, m.text.find('\n'));
                if (title.size() > 60) title = title.substr(0, 60) + "...";
                break;
            }
        std::string agent = chat::BackendName(st.backend);
        std::string who = agent;
        for (auto& c : who) c = (char)tolower((unsigned char)c);
        std::string out = "# " + title + "\n\n";
        out += "`" + agent + "`";
        if (!st.model.empty()) out += " - `" + st.model + "`";
        if (!st.cwd.empty()) out += " - `" + st.cwd + "`";
        out += "\n\n---\n\n";

        // A diff is red and green lines; the file gets the same, prefixed.
        auto diffLines = [&out](const std::string& s, const char* mark)
        {
            size_t i = 0;
            while (i < s.size())
            {
                size_t j = s.find('\n', i);
                if (j == std::string::npos) j = s.size();
                out += mark;
                out.append(s, i, j - i);
                out += '\n';
                i = j + 1;
            }
        };

        for (const chat::Message& m : st.msgs)
        {
            if (m.role == chat::Message::User)
            {
                out += "## you\n\n";
                if (!m.text.empty()) out += m.text + "\n\n";
                if (!m.attachments.empty())
                {
                    char att[80];
                    snprintf(att, sizeof(att), "*%d image%s attached*\n\n", (int)m.attachments.size(),
                             m.attachments.size() == 1 ? "" : "s");
                    out += att;
                }
                continue;
            }
            if (m.role == chat::Message::Notice)
            {
                out += "> " + m.text + "\n\n";
                continue;
            }
            bool head = false;
            auto startAgent = [&]()
            {
                if (head) return;
                head = true;
                out += "## " + who + "\n\n";
            };
            for (const chat::Block& b : m.blocks)
            {
                if (b.kind == chat::Block::Text)
                {
                    if (b.text.empty()) continue;
                    startAgent();
                    out += b.text + "\n\n";
                }
                else if (b.kind == chat::Block::Tool)
                {
                    startAgent();
                    out += "> **" + (b.toolName.empty() ? std::string("tool") : b.toolName) + "**";
                    if (!b.summary.empty()) out += " " + b.summary;
                    if (b.error) out += " (failed)";
                    out += "\n\n";
                    if (!b.diffOld.empty() || !b.diffNew.empty())
                    {
                        out += "~~~diff\n";
                        diffLines(b.diffOld, "- ");
                        diffLines(b.diffNew, "+ ");
                        out += "~~~\n\n";
                    }
                    const std::string& body = !b.result.empty() ? b.result : b.detail;
                    if (!body.empty())
                    {
                        // Tildes, so a ``` inside the output cannot close it.
                        out += "~~~text\n";
                        out += body;
                        if (body.back() != '\n') out += '\n';
                        out += "~~~\n\n";
                    }
                }
            }
        }
        return out;
    }

    void Palette(chat::State& st, float a)
    {
        if (!g_palOpen) return;
        const Theme& t = theme();
        std::string q = g_palQuery;

        std::vector<PalRow> rows;
        struct Act { int id; const char* label; const char* sub; };
        const Act acts[] = {
            { 0, "New chat", "start a fresh session" },
            { 1, "Show chats", "the session list" },
            { 2, "Show files", "the folder list" },
            { 3, "Restart this chat", "start the cli again" },
            { 4, "Stop this turn", "interrupt the agent" },
            { 5, "Export this chat", "as markdown" },
            { 6, "Reduce motion", "snap instead of easing" },
            { 7, "Retry the last prompt", "restart, then run it again" },
        };
        for (const Act& ac : acts)
        {
            if (ac.id == 4 && !st.busy) continue;
            // Retry only means something after a failure or a dead agent; at rest
            // it would just send the last prompt a second time.
            if (ac.id == 7 && !CanRetry(st)) continue;
            // The motion row says which way it is now, so it reads as a
            // state and not a button somebody has to try to find out.
            std::string label = ac.label;
            if (ac.id == 6) label += ui::GetSettings().reduceMotion ? ": on" : ": off";
            if (!FoldHas(label, q)) continue;
            rows.push_back({ 0, ac.id, std::string(), label, ac.sub });
        }
        for (const chat::SessionInfo& h : st.history)
        {
            if (!FoldHas(h.title, q)) continue;
            rows.push_back({ 1, 0, h.id, h.title.empty() ? std::string("(untitled)") : h.title, h.when });
        }

        const int maxRows = 8;
        int n = (int)rows.size();
        if (g_palSel >= n) g_palSel = n - 1;
        if (g_palSel < 0) g_palSel = 0;
        // One row is always kept, so "nothing matches" has somewhere to sit.
        int shown = VMax(1, VMin(n, maxRows));
        if (g_palSel < g_palTop) g_palTop = g_palSel;
        if (g_palSel >= g_palTop + shown) g_palTop = g_palSel - shown + 1;
        g_palTop = VMax(0, VMin(g_palTop, VMax(0, n - shown)));

        const float w = 560.0f, inH = 46.0f, rh = 30.0f, footH = 26.0f;
        ImVec2 disp = ImGui::GetIO().DisplaySize;
        float h = inH + (float)shown * rh + footH;
        float x0 = floorf((disp.x - w) * 0.5f), y0 = floorf(disp.y * 0.14f);

        ImGui::SetNextWindowPos(ImVec2(x0, y0));
        ImGui::SetNextWindowSize(ImVec2(w, h));
        // It has to be the front window: the message list is a child window too
        // and would otherwise be drawn over it.
        ImGui::SetNextWindowFocus();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::Begin("##palette", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_NoFocusOnAppearing);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        // Floating over the transcript: a shadow and a hairline lighter than
        // any panel edge, so it reads as a sheet laid on top of the page.
        SoftShadow(dl, ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), 16.0f, (int)(140.0f * a));
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), Fade(t.Section, a));
        dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + w, y0 + h), Fade(Lighten(t.Border, 0.2f), a));
        dl->AddLine(ImVec2(x0 + 1.0f, y0 + inH), ImVec2(x0 + w - 1.0f, y0 + inH), Fade(t.Border, a));

        ImGui::SetCursorScreenPos(ImVec2(x0 + 16.0f, y0 + 12.0f));
        ImGui::SetNextItemWidth(w - 32.0f);
        ImGui::PushFont(g_body, 15.5f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(Fade(t.Text, a)));
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImGui::ColorConvertU32ToFloat4(Fade(t.TextInactive, a)));
        if (g_palFocus) { ImGui::SetKeyboardFocusHere(); g_palFocus = false; }
        bool enter = ImGui::InputTextWithHint("##palq", "a chat, or a command", g_palQuery, sizeof(g_palQuery),
                                              ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::PopStyleColor(3);
        ImGui::PopFont();

        int fire = -1;
        // A query that matches nothing leaves the list empty while `shown` stays
        // at 1 so the placeholder has a home - so the row loop has to stop at the
        // list, not at the space reserved for it.
        for (int r = 0; r < shown && g_palTop + r < n; r++)
        {
            int k = g_palTop + r;
            ImVec2 rmn(x0 + 1.0f, y0 + inH + r * rh), rmx(x0 + w - 1.0f, rmn.y + rh);
            ImGui::SetCursorScreenPos(rmn);
            ImGui::PushID(k);
            ImGui::InvisibleButton("##palrow", ImVec2(rmx.x - rmn.x, rh));
            if (ImGui::IsItemHovered() && (ImGui::GetIO().MouseDelta.x != 0.0f || ImGui::GetIO().MouseDelta.y != 0.0f))
                g_palSel = k;
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) fire = k;
            ImGui::PopID();
            bool sel = (k == g_palSel);
            if (sel)
            {
                dl->AddRectFilled(rmn, rmx, Fade(t.Element, a));
                dl->AddRectFilled(rmn, ImVec2(rmn.x + 2.0f, rmx.y), Fade(t.Accent, a));
            }
            float cy = rmn.y + rh * 0.5f;
            Text(dl, g_body, 13.5f, ImVec2(rmn.x + 14.0f, cy - 8.0f),
                 Fade(sel ? t.Text : LerpCol(t.TextInactive, t.Text, 0.8f), a),
                 Ellipsize(g_body, 13.5f, rows[k].label, w - 220.0f).c_str());
            float sw = TextW(g_mono, 10.5f, rows[k].sub.c_str());
            if (sw > 0.0f && rmn.x + 214.0f + sw < rmx.x)
                Text(dl, g_mono, 10.5f, ImVec2(rmx.x - 14.0f - sw, cy - 6.0f), Fade(t.TextInactive, a * 0.8f),
                     rows[k].sub.c_str());
        }

        if (n == 0)
            Text(dl, g_body, 13.0f, ImVec2(x0 + 16.0f, y0 + inH + 10.0f), Fade(t.TextInactive, a), "nothing matches");

        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) && n) g_palSel = (g_palSel + 1) % n;
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow) && n) g_palSel = (g_palSel + n - 1) % n;
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) g_palOpen = false;
        // A click anywhere else puts it away, the way a menu would.
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            ImVec2 mp = ImGui::GetIO().MousePos;
            if (mp.x < x0 || mp.x > x0 + w || mp.y < y0 || mp.y > y0 + h) g_palOpen = false;
        }
        if (enter && n) fire = g_palSel;

        Text(dl, g_mono, 10.5f, ImVec2(x0 + 16.0f, y0 + h - 18.0f), Fade(t.TextInactive, a * 0.7f),
             "up down move   enter run   esc close");
        char cnt[32];
        snprintf(cnt, sizeof(cnt), "%d", n);
        Text(dl, g_mono, 10.5f, ImVec2(x0 + w - 16.0f - TextW(g_mono, 10.5f, cnt), y0 + h - 18.0f),
             Fade(t.TextInactive, a * 0.7f), cnt);
        ImGui::End();
        ImGui::PopStyleVar(2);

        if (fire >= 0)
        {
            const PalRow row = rows[fire];
            g_palOpen = false;
            if (row.kind == 0)
            {
                if (row.act == 0) g_palNew = true;
                else if (row.act == 1) g_sideTab = 1;
                else if (row.act == 2) g_sideTab = 0;
                else if (row.act == 3) { if (st.sessionId.empty()) g_palNew = true; else g_resumeNext = st.sessionId; }
                else if (row.act == 4) chat::Interrupt();
                else if (row.act == 7) RetryPrompt(st);
                else if (row.act == 6)
                {
                    ui::Settings& s = ui::GetSettings();
                    s.reduceMotion = !s.reduceMotion;
                    velo::theme().Animations = !s.reduceMotion;
                }
                else if (row.act == 5)
                {
                    char path[MAX_PATH * 2] = {};
                    if (g_host.SaveFile && g_host.SaveFile("chat.md", path, (int)sizeof(path)))
                    {
                        FILE* f = nullptr;
                        if (_wfopen_s(&f, Widen(path).c_str(), L"wb") == 0 && f)
                        {
                            std::string md = TranscriptMarkdown(st);
                            fwrite(md.data(), 1, md.size(), f);
                            fclose(f);
                            chat::Note(std::string("exported to ") + path, false);
                        }
                        else chat::Note(std::string("could not write ") + path, true);
                    }
                }
            }
            else g_resumeNext = row.id;
        }
    }
    void ChatView(ImDrawList* dl, ImVec2 o, float W, float H, float a)
    {
        const Theme& t = theme();
        chat::State& st = chat::Get();
        float top = o.y + kBarH;

        Sidebar(dl, ImVec2(o.x + 1.0f, top), ImVec2(o.x + kSideW, o.y + H - 1.0f), a);

        float x0 = o.x + kSideW, mw = W - kSideW;
    // Drawn before the header so the header's activity strip sits on top.
    dl->AddLine(ImVec2(x0, top + kHeaderH - 0.5f), ImVec2(o.x + W, top + kHeaderH - 0.5f), Fade(t.Border, a));
    Header(dl, ImVec2(x0, top), mw, a);

        // The conversation column: messages, queued messages, then the composer card.
        float colW = VMin(kColumnW, mw - 48.0f);
        float cx = floorf(x0 + (mw - colW) * 0.5f);
        float cardH = ComposerCardH(colW);
        float rise = (1.0f - a) * 16.0f;
        float cardTop = o.y + H - 18.0f - cardH + rise;
        float qh = QueueHeight();

        // Before anyone has written: what the composer can do, in the middle.
        bool empty = true;
        for (const auto& m : st.msgs) if (m.role != chat::Message::Notice) { empty = false; break; }
        if (empty && st.ready)
        {
            float my = top + kHeaderH + (cardTop - qh - top - kHeaderH) * 0.42f;
            char head[64];
            snprintf(head, sizeof(head), "%s is ready", AgentName());
            float hw = TextW(g_semi, 20.0f, head);
            // Two slow arcs orbit the terminal while the chat waits: enough
            // motion to say the page is alive, not enough to read as a spinner.
            {
                const float icx = floorf(x0 + mw * 0.5f), icy = my - 59.0f;
                const float ot = t.Animations ? (float)ImGui::GetTime() : 0.0f;
                for (int k = 0; k < 2; k++)
                {
                    const float rr = 34.0f + k * 12.0f;
                    const float spin = ot * (k == 0 ? 0.55f : -0.35f) + k * 1.1f;
                    dl->PathArcTo(ImVec2(icx, icy), rr, spin, spin + 1.7f, 24);
                    dl->PathStroke(Fade(t.Accent, a * 0.22f), 0, 1.0f);
                }
            }
            DrawGlyph(dl, Glyph::Terminal, ImVec2(floorf(x0 + (mw - 30.0f) * 0.5f), my - 74.0f),
                      ImVec2(floorf(x0 + (mw + 30.0f) * 0.5f), my - 44.0f), Fade(t.Accent, a * 0.9f), 1.4f);
            Text(dl, g_semi, 20.0f, ImVec2(floorf(x0 + (mw - hw) * 0.5f), my - 24.0f), Fade(t.Text, a), head);
            // Nothing in the folder means nothing to click: telling someone to
            // click a file the sidebar calls an empty folder reads as a bug.
            const char* sub = g_root.kids.empty()
                ? "Ask about this folder, or type / for commands."
                : "Ask about this folder. Click a file in the sidebar to mention it, or type / for commands.";
            float sw = TextW(g_body, 13.5f, sub);
            Text(dl, g_body, 13.5f, ImVec2(floorf(x0 + (mw - sw) * 0.5f), my + 6.0f), Fade(t.TextInactive, a), sub);

            // Where the folder left off, one click away. A fresh start that
            // cannot answer "what was I doing" is the wrong default.
            EnsureHistory();
            if (!st.history.empty())
            {
                const chat::SessionInfo last = st.history.front();
                const float pillW = VMin(460.0f, mw - 96.0f), pillH = 34.0f;
                ImVec2 pmn(floorf(x0 + (mw - pillW) * 0.5f), my + 44.0f);
                ImVec2 pmx(pmn.x + pillW, pmn.y + pillH);
                // Hit-tested by rect: the message list is its own window and
                // sits above this one, so an item here would never be hit.
                ImVec2 mp = ImGui::GetIO().MousePos;
                bool hov = mp.x >= pmn.x && mp.x <= pmx.x && mp.y >= pmn.y && mp.y <= pmx.y;
                if (hov) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                if (hov && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) g_resumeNext = last.id;
                float k = Anim(ImGui::GetID("##resumelastanim"), hov ? 1.0f : 0.0f, 16.0f);
                dl->AddRectFilled(pmn, pmx, Fade(hov ? t.ElementHover : t.Element, a), pillH * 0.5f);
                dl->AddRect(pmn, pmx, Fade(LerpCol(t.Border, t.TextInactive, k), a), pillH * 0.5f);
                const char* lab = "resume";
                float lw = TextW(g_mono, 11.0f, lab);
                float tx = pmn.x + 16.0f;
                Text(dl, g_mono, 11.0f, ImVec2(tx, pmn.y + 11.0f), Fade(LerpCol(t.TextInactive, t.Text, k), a), lab);
                float wx = tx + lw + 12.0f;
                float dw = TextW(g_mono, 11.0f, last.when.c_str());
                std::string title = Ellipsize(g_body, 13.0f, last.title, VMax(60.0f, pmx.x - 26.0f - dw - wx));
                Text(dl, g_body, 13.0f, ImVec2(wx, pmn.y + 9.0f), Fade(LerpCol(t.TextInactive, t.Text, 0.85f), a), title.c_str());
                Text(dl, g_mono, 11.0f, ImVec2(pmx.x - 16.0f - dw, pmn.y + 11.0f), Fade(t.TextInactive, a * 0.8f), last.when.c_str());
            }
        }

        Messages(ImVec2(x0 + 1.0f, top + kHeaderH), ImVec2(o.x + W - 1.0f, cardTop - qh - 10.0f), a, colW);
        if (qh > 0.0f) QueueRows(dl, ImVec2(cx, cardTop - qh - 4.0f), colW, a);
        Composer(ImVec2(cx, cardTop), ImVec2(cx + colW, cardTop + cardH), a);

        // Queued messages go out one per finished turn, oldest first.
        if (!g_queue.empty() && st.running && st.ready && !st.busy)
        {
            Queued next = g_queue.front();
            g_queue.erase(g_queue.begin());
            Submit(next.text, next.atts);
        }

        RestoreEffort();

        // A finished turn may have renamed or added a session.
        if (g_wasBusy && !st.busy) g_historyFor = -1;
        g_wasBusy = st.busy;

        Palette(st, a);
    }

    // ================================================================ prompt
    void Prompt()
    {
        const Theme& t = theme();
        ImGuiIO& io = ImGui::GetIO();

        g_prompt = t.Animations ? Spring(g_prompt, g_promptV, g_promptOpen ? 1.0f : 0.0f, 14.0f, Dt())
                                : (g_promptOpen ? 1.0f : 0.0f);
        if (!g_promptOpen && g_prompt < 0.003f) { g_prompt = 0.0f; g_promptV = 0.0f; return; }

        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::Begin("##prompt", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        g_viewAlpha = 1.0f;

        float e = EaseF(Ease::OutCubic, g_prompt);
        ImVec2 disp = io.DisplaySize;
        if (g_blur)
            dl->AddImage(g_blur, ImVec2(0, 0), disp, ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, (int)(255 * e)));
        dl->AddRectFilled(ImVec2(0, 0), disp, IM_COL32(0, 0, 0, (int)(120 * e)));

        const float bw = 384.0f, bh = 220.0f;
        float rise = (1.0f - EaseF(Ease::OutBack, g_prompt)) * 14.0f;
        ImVec2 mn(floorf((disp.x - bw) * 0.5f), floorf((disp.y - bh) * 0.5f + rise));
        ImVec2 mx(mn.x + bw, mn.y + bh);
        // Lifted off the dimmed page: the shadow is the only thing telling the
        // eye this panel is in front of the app rather than part of it.
        SoftShadow(dl, mn, mx, 22.0f, (int)(170.0f * e));
        dl->AddRectFilled(mn, mx, Fade(t.Section, e));
        dl->AddRect(mn, mx, Fade(t.Accent, e * 0.9f));

        auto Step = [&](float k) { return Clamp01((g_prompt - k) / (1.0f - k)); };
        float a0 = Step(0.15f), a1 = Step(0.3f), a2 = Step(0.45f), a3 = Step(0.6f);

        Caps(dl, ImVec2(mn.x + 22.0f, mn.y + 20.0f), "BEFORE YOU LAUNCH", a0);
 Text(dl, g_body, 18.0f, ImVec2(mn.x + 22.0f, mn.y + 38.0f), Fade(t.Text, a0), "Enjoying okjailbreak?");
        Text(dl, g_body, 13.0f, ImVec2(mn.x + 22.0f, mn.y + 68.0f), Fade(t.TextInactive, a1), "A star on the repo and a follow on GitHub");
        Text(dl, g_body, 13.0f, ImVec2(mn.x + 22.0f, mn.y + 86.0f), Fade(t.TextInactive, a1), "help keep this going. Thank you.");

        bool live = g_promptOpen && g_prompt > 0.6f;

        float half = (bw - 44.0f - 10.0f) * 0.5f;
        ImVec2 s0(mn.x + 22.0f, mn.y + 118.0f), s1(s0.x + half, s0.y + 34.0f);
        ImVec2 f0(s1.x + 10.0f, s0.y), f1(f0.x + half, s1.y);
        if (WipeButton("##star", s0, s1, g_openedStar ? "Opened" : "Star the repo", a2, false,
                       g_openedStar ? Glyph::Check : Glyph::Star, false, 13.5f) && live)
        {
            if (g_host.OpenUrl) g_host.OpenUrl(kRepoUrl);
            g_openedStar = true;
        }
        if (WipeButton("##follow", f0, f1, g_openedFollow ? "Opened" : "Follow on GitHub", a2, false,
                       g_openedFollow ? Glyph::Check : Glyph::User, false, 13.5f) && live)
        {
            if (g_host.OpenUrl) g_host.OpenUrl(kProfileUrl);
            g_openedFollow = true;
        }

        float by = mx.y - 22.0f - 34.0f;
        {
            ImVec2 cmn(mn.x + 22.0f, by + 10.0f), cmx(cmn.x + 14.0f, cmn.y + 14.0f);
            const char* lbl = "Don't ask again";
            float lw = TextW(g_body, 12.5f, lbl);
            ImGui::SetCursorScreenPos(ImVec2(cmn.x, by));
            ImGui::InvisibleButton("##skip", ImVec2(14.0f + 8.0f + lw, 34.0f));
            bool hov = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && live) g_set.skipPrompt = !g_set.skipPrompt;
            float on = Anim(ImGui::GetID("##skipon"), g_set.skipPrompt ? 1.0f : 0.0f, 16.0f);
            float hot = Anim(ImGui::GetID("##skiphot"), hov ? 1.0f : 0.0f, 16.0f);
            dl->AddRect(cmn, cmx, Fade(LerpCol(t.Border, t.Accent, VMax(on, hot * 0.6f)), a3));
            float in = 6.0f * (1.0f - EaseF(Ease::OutBack, on));
            if (on > 0.01f)
                dl->AddRectFilled(ImVec2(cmn.x + 3.0f + in, cmn.y + 3.0f + in), ImVec2(cmx.x - 3.0f - in, cmx.y - 3.0f - in),
                                  Fade(t.Accent, a3 * on));
            Text(dl, g_body, 12.5f, ImVec2(cmx.x + 8.0f, cmn.y - 1.0f), Fade(LerpCol(t.TextInactive, t.Text, hot), a3), lbl);
        }

        ImVec2 l1(mx.x - 22.0f, by + 34.0f), l0(l1.x - 118.0f, by);
        ImVec2 c1(l0.x - 8.0f, l1.y), c0(c1.x - 84.0f, by);
        bool cancel = WipeButton("##cancel", c0, c1, "Cancel", a3, false, Glyph::Cross, false, 13.5f) && live;
        bool go = WipeButton("##go", l0, l1, "Launch", a3, true, Glyph::Rocket, false, 13.5f) && live;

        if (live && ImGui::IsKeyPressed(ImGuiKey_Escape)) { cancel = true; g_escTaken = true; }
        if (live && (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter))) go = true;

        if (cancel) { g_promptOpen = false; SetStatus(false, "cancelled"); }
        if (go)     { g_promptOpen = false; DoLaunch(); }

        ImGui::End();
        ImGui::PopStyleVar(2);
    }

    void JbKitClose();
void JbKitOpen();

// ================================================================ jailbreaks
// The kit. Every jailbreak on disk is a row; the list is the whole window so
// there is room for what each one is. Rows sit under their kind, and the kind
// folds away; a search narrows them without a second list; the newest row
// lands with a short rise. The footer is everything the kit can do: open the
// folder, make a new one, copy, delete, edit, OKJailbreak, close.
namespace
{
    bool g_jbFindOn = false;
    bool g_jbFromKit = false; // the editor was opened from the kit
    char g_jbFind[64] = "";
    bool g_jbFold[5] = { true, true, true, true, true }; // one per kind, see JbKindIndex
    std::string g_jbArmed; // the jailbreak the next click on delete removes
    float g_jbLand = 0.0f; // counts down after a copy, so the new row rises
    std::string g_jbLandName;

    int JbKindIndex(const std::string& k)
    {
        if (k == "persona") return 0;
        if (k == "code") return 1;
        if (k == "fiction") return 2;
        if (k == "social") return 3;
        return 4;
    }

    const char* JbKindName(int i)
    {
        switch (i)
        {
        case 0: return "persona";
        case 1: return "code";
        case 2: return "fiction";
        case 3: return "social";
        default: return "other";
        }
    }

    // The title a copy gets: the original's, plus one more, numbered until
    // no other row is wearing it.
    std::string JbCopyTitle(const std::string& title)
    {
        const std::string base = title + " two";
        std::string cand = base;
        for (int n = 3;; n++)
        {
            bool taken = false;
            for (const chat::JbInfo& j : chat::Jailbreaks())
                if (j.title == cand) { taken = true; break; }
            if (!taken) return cand;
            cand = base + " " + std::to_string(n);
        }
    }

    bool JbMatches(const chat::JbInfo& j, const std::string& q)
    {
        if (q.empty()) return true;
        auto has = [&q](const std::string& h)
        {
            std::string low = h;
            for (char& c : low) c = (char)tolower((unsigned char)c);
            return low.find(q) != std::string::npos;
        };
        return has(j.title) || has(j.name) || has(j.kind) || has(j.about);
    }

}

void JbKitClose()
{
    g_jbOpen = false;
    g_jbLand = 0.0f;
    g_jbFindOn = false;
    g_jbFind[0] = 0;
    g_jbArmed.clear();
    g_jbLandName.clear();
}

void JbKitOpen()
{
    chat::JailbreaksRefresh();
    g_jbOpen = true;
    g_jbArmed.clear();
    g_jbLand = 0.0f;
}

void JbPicker()
{
    const Theme& t = theme();
    ImGuiIO& io = ImGui::GetIO();
    g_jbAnim = t.Animations ? Spring(g_jbAnim, g_jbAnimV, g_jbOpen ? 1.0f : 0.0f, 14.0f, Dt())
    : (g_jbOpen ? 1.0f : 0.0f);
    // A row that was just made rises into place once, then stays put.
    if (g_jbLand > 0.0f) g_jbLand = VMax(0.0f, g_jbLand - Dt() / (t.Animations ? 0.45f : 0.01f));
    if (!g_jbOpen && g_jbAnim < 0.003f) { g_jbAnim = 0.0f; g_jbAnimV = 0.0f; return; }

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::Begin("##jblist", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    const float e = EaseF(Ease::OutCubic, g_jbAnim);
    const ImVec2 disp = io.DisplaySize;
    dl->AddRectFilled(ImVec2(0, 0), disp, IM_COL32(0, 0, 0, (int)(120 * e)));

    const std::vector<chat::JbInfo>& all = chat::Jailbreaks();
    const std::string cur = JbFor(g_set.tool);
    const float bw = 520.0f;
    const float gap = 6.0f, rowH = 44.0f, headH = 30.0f, footH = 78.0f;
    const float settle = 1.0f - g_jbLand;
    const float rise = (1.0f - EaseF(Ease::OutBack, g_jbAnim)) * 14.0f + (t.Animations ? settle * 8.0f : 0.0f);
    const float bodyH = disp.y - 190.0f;
    const float bh = 96.0f + bodyH + footH;
    ImVec2 mn(floorf((disp.x - bw) * 0.5f), floorf((disp.y - bh) * 0.5f));
    ImVec2 mx(mn.x + bw, mn.y + bh);
    mn.y += rise;
    mx.y += rise;
    // Lifted off the dimmed page, so the kit reads as a layer above the app.
    SoftShadow(dl, mn, mx, 22.0f, (int)(170.0f * e));
    dl->AddRectFilled(mn, mx, Fade(t.Section, e));
    dl->AddRect(mn, mx, Fade(t.Accent, e * 0.9f));

    // Header: the title, the count, and the search. Typing anywhere in the
    // kit lands in the search, which is the one thing a long list needs.
    Caps(dl, ImVec2(mn.x + 22.0f, mn.y + 18.0f), "JAILBREAKS", e);
    char cnt[64];
    snprintf(cnt, sizeof(cnt), "%d in the kit", (int)all.size() - 1);
    Text(dl, g_body, 12.0f, ImVec2(mn.x + 104.0f, mn.y + 17.0f), Fade(t.TextInactive, e), cnt);
    const bool live = g_jbOpen && g_jbAnim > 0.6f;
            static bool findWantsFocus = false;
            static bool findHadFocus = false; // this frame's IsItemActive, read next frame
            if (live && !findHadFocus && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyAlt)
            {
                // Letters go to the search, not just to the focus: a kit you
                // have to click into first is a kit that reads like a form.
                std::string typed;
                for (ImWchar c : ImGui::GetIO().InputQueueCharacters)
                    if (c >= 32 && c < 127) typed += (char)c;
                if (!typed.empty())
                {
                    std::string s = g_jbFind;
                    s += typed;
                    if (s.size() > sizeof(g_jbFind) - 1) s.resize(sizeof(g_jbFind) - 1);
                    memcpy(g_jbFind, s.c_str(), s.size() + 1);
                    g_jbFindOn = true;
                    findWantsFocus = true;
                    ImGui::GetIO().InputQueueCharacters.resize(0); // it has already landed
                }
            }
    std::string q;
    for (char c : g_jbFind) if (c) q += (char)tolower((unsigned char)c);
    const ImVec2 s0(mx.x - 214.0f, mn.y + 12.0f), s1(mx.x - 22.0f, mn.y + 40.0f);
    {
        // A quiet frame for the search: the field is the whole feature here,
        // so it gets the room the title does not need.
        dl->AddRectFilled(s0, s1, Fade(t.Element, e * 0.6f));
        dl->AddRect(s0, s1, Fade(g_jbFindOn || !q.empty() ? t.Accent : t.Border, e * 0.8f));
        DrawGlyph(dl, Glyph::Search, ImVec2(s0.x + 8.0f, s0.y + 6.0f), ImVec2(s0.x + 22.0f, s0.y + 20.0f), Fade(t.TextInactive, e));
        ImGui::SetCursorScreenPos(ImVec2(s0.x + 26.0f, s0.y + 4.0f));
        ImGui::PushFont(g_body, 12.5f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(Fade(t.Text, e)));
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImGui::ColorConvertU32ToFloat4(Fade(t.TextInactive, e)));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 3.0f));
            if (findWantsFocus) { ImGui::SetKeyboardFocusHere(); findWantsFocus = false; }
        ImGui::SetNextItemWidth(s1.x - s0.x - 34.0f);
        ImGui::InputTextWithHint("##jbfind", "find", g_jbFind, sizeof(g_jbFind));
        const bool findActive = ImGui::IsItemActive();
            findHadFocus = findActive;
        if (findActive) g_jbFindOn = true;
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(5);
        ImGui::PopFont();
        if (!findActive && g_jbFindOn && q.empty() && live && !ImGui::IsAnyItemActive()) g_jbFindOn = false;
    }

    // The list. Rows keep their place in the library's order: "none" first,
    // OUTCOME second, then the kit by title, folded under its kind.
    const float listY0 = mn.y + 56.0f, listY1 = mx.y - footH - 6.0f;
    ImGui::SetCursorScreenPos(ImVec2(mn.x + 8.0f, listY0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 6.0f));
    ImGui::BeginChild("##jblistc", ImVec2(bw - 16.0f, listY1 - listY0), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
    dl->PushClipRect(ImVec2(mn.x + 8.0f, listY0), ImVec2(mx.x - 8.0f, listY1), true);

    int chosen = -1, editMe = -1, copyMe = -1, delMe = -1;
    float y = ImGui::GetCursorScreenPos().y;
    int shown = 0;
    auto row = [&](const chat::JbInfo& j, int index, int seen, bool isNone) -> float
    {
        ImVec2 r0(ImGui::GetCursorScreenPos().x, y), r1(mx.x - 22.0f, y + rowH - gap);
        ImGui::PushID(index);
        ImGui::SetCursorScreenPos(r0);
        ImGui::InvisibleButton("##jbrow", ImVec2(VMax(1.0f, r1.x - r0.x), VMax(1.0f, r1.y - r0.y)));
        const bool hot = ImGui::IsItemHovered();
        const bool click = ImGui::IsItemClicked(ImGuiMouseButton_Left) && live;
        ImGui::PopID();
        const bool on = j.name == cur;
        // A copied row is the point of a copy, so it arrives instead of
        // appearing: a short rise and a flash of the accent.
        float la = 1.0f;
        if (!g_jbLandName.empty() && j.name == g_jbLandName && t.Animations)
            la = 1.0f - Clamp01(g_jbLand);
        // The list arrives in a short cascade rather than as one block: on the
        // way in each row trails the one above it by a few frames, which reads
        // as the panel settling instead of appearing.
        float stg = 1.0f;
        if (t.Animations)
            stg = Clamp01((g_jbAnim - 0.18f - (float)index * 0.028f) / 0.42f);
        const float ar = e * la * stg * (t.Animations ? 0.35f + 0.65f * EaseF(Ease::OutCubic, 1.0f - Clamp01(g_jbLand)) : 1.0f);
        const float dy = (1.0f - la) * 6.0f + (1.0f - stg) * 4.0f;
        ImVec2 q0(r0.x, r0.y + dy), q1(r1.x, r1.y + dy);
        if (on || hot) dl->AddRectFilled(q0, q1, Fade(on ? t.Element : t.ElementHover, ar));
        if (!g_jbLandName.empty() && j.name == g_jbLandName) dl->AddRect(q0, q1, Fade(t.Accent, ar));
        const float tx = q0.x + 12.0f;
        Text(dl, g_semi, 13.5f, ImVec2(tx, q0.y + 6.0f),
            Fade(on || hot ? t.Text : t.TextInactive, ar), j.title.c_str());
        // kind, parts: a quiet line after the title, so the rows read as one
        // column of facts and not as sentences.
        char meta[96];
        if (isNone) snprintf(meta, sizeof(meta), "no prompt");
        else snprintf(meta, sizeof(meta), "%s . %d part%s", JbKindName(JbKindIndex(j.kind)), j.parts, j.parts == 1 ? "" : "s");
        Text(dl, g_mono, 10.5f, ImVec2(q0.x + 190.0f, q0.y + 9.0f), Fade(t.TextInactive, ar * 0.8f), meta);
        std::string sub = j.about;
        if (!j.ok) sub = "one of its parts is missing";
        else if (!isNone && !j.tools[g_set.tool]) sub += " . not for this tool";
        sub = Ellipsize(g_body, 12.0f, sub, q1.x - tx - 60.0f);
        Text(dl, g_body, 12.0f, ImVec2(tx, q0.y + 22.0f), Fade(t.TextInactive, ar), sub.c_str());
        if (on) dl->AddCircleFilled(ImVec2(q1.x - 16.0f, (q0.y + q1.y) * 0.5f), 3.0f, Fade(t.Accent, ar));
        if (click)
        {
            chosen = index;
            g_jbArmed.clear();
        }
        if (hot && seen >= 0) copyMe = seen;
        if (hot && seen >= 0) delMe = seen;
        if (hot && io.MouseClicked[ImGuiMouseButton_Right] && seen >= 0) editMe = seen;
        y = q1.y + gap;
        ImGui::SetCursorScreenPos(ImVec2(r0.x, y));
        return ar;
    };

    for (size_t i = 0; i < all.size(); i++)
    {
        const chat::JbInfo& j = all[i];
        const bool isNone = j.name == "none";
        const bool pinned = isNone || i == 1; // none, then the shipped one
        if (pinned)
        {
            if (isNone && !q.empty()) continue;
            if (!JbMatches(j, q)) continue;
            row(j, (int)i, -1, isNone);
            shown++;
            continue;
        }
        const int k = JbKindIndex(j.kind);
        const bool first = i == 2 || JbKindIndex(all[i - 1].kind) != k || (i > 2 && (all[i - 1].name == "none" || i == 2));
        if (first)
        {
            // The kind's heading. It folds, so a kit of thirty is still three
            // headings and the ones you opened.
            ImGui::SetCursorScreenPos(ImVec2(mn.x + 22.0f, y + 4.0f));
            char hid[64];
            snprintf(hid, sizeof(hid), "##jbfold%d", k);
            ImGui::InvisibleButton(hid, ImVec2(bw - 60.0f, 22.0f));
            const bool hhot = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && live) g_jbFold[k] = !g_jbFold[k];
            // The chevron turns on the same anim the fold does, so the
            // heading moves before anything under it does.
            const float fa = EaseF(Ease::OutCubic, Anim(ImGui::GetID(hid), g_jbFold[k] ? 1.0f : 0.0f, 16.0f));
            ImVec2 c0(mn.x + 22.0f + 7.0f - 7.0f * cosf(fa * 1.5708f), y + 9.0f + 2.5f * sinf(fa * 1.5708f));
            dl->AddLine(c0, ImVec2(c0.x + 7.0f * cosf(fa * 1.5708f), c0.y + 5.0f - 5.0f * sinf(fa * 1.5708f)), Fade(t.TextInactive, e), 1.3f);
            dl->AddLine(ImVec2(c0.x + 7.0f * cosf(fa * 1.5708f), c0.y + 5.0f - 5.0f * sinf(fa * 1.5708f)), ImVec2(c0.x + 14.0f * cosf(fa * 1.5708f), c0.y - 5.0f * sinf(fa * 1.5708f)), Fade(t.TextInactive, e), 1.3f);
            Caps(dl, ImVec2(mn.x + 42.0f, y + 6.0f), JbKindName(k), e * (hhot ? 1.0f : 0.8f));
            y += headH;
            ImGui::SetCursorScreenPos(ImVec2(mn.x + 22.0f, y));
        }
        if (!g_jbFold[k] || !JbMatches(j, q)) continue;
        row(j, (int)i, (int)i, false);
        shown++;
    }
            if (shown == 0)
            {
                // An empty list has to say why it is empty: no matches is a
                // different fact from an empty folder.
                const std::string none = q.empty()
                    ? std::string("nothing here yet: make one, or copy the one under the mouse")
                    : ("nothing matches \"" + q + "\" . esc clears it");
                ImGui::SetCursorScreenPos(ImVec2(mn.x + 26.0f, y + 10.0f));
                Text(dl, g_body, 12.5f, ImVec2(mn.x + 26.0f, y + 10.0f), Fade(t.TextInactive, e), none.c_str());
            }
    dl->PopClipRect();
    ImGui::EndChild();
    ImGui::PopStyleVar();

    // Footer: what the kit can do.
    const chat::JbInfo& pick = chosen >= 0 ? all[(size_t)chosen] : chat::FindJailbreak(cur);
    const bool canEdit = pick.name != "none" && pick.ok && !pick.files.empty();
    const bool canCopy = copyMe >= 0 && all[(size_t)copyMe].name != "none";
            const int armOf = g_jbArmed.empty() ? -1 : [&]() {
                for (size_t i = 0; i < all.size(); i++) if (all[i].name == g_jbArmed) return (int)i;
                return -1;
            }();
            const int delIdx = armOf >= 0 ? armOf : delMe;
            const bool canDel = delIdx >= 0 && all[(size_t)delIdx].name != "none" && all[(size_t)delIdx].name != "outcome";

    const float fy = mx.y - footH + 4.0f;
    const float h0y = fy, h1y = fy + 30.0f;
    char dir[520];
    const bool haveDir = chat::JailbreakFolder(dir, (int)sizeof(dir));
    float bx = mn.x + 22.0f;
    auto btn = [&](const char* id, const char* label, float w, bool primary, bool enabled,
                   Glyph icon = Glyph::None) {
        ImVec2 p0(bx, h0y), p1(bx + w, h1y);
        bx += w + 8.0f;
        return WipeButton(id, p0, p1, label, e, primary, icon, false, 12.5f, enabled) && live;
    };
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    if (btn("##jbopenfolder", "folder", 80.0f, false, haveDir, Glyph::FolderOpen) && haveDir) g_host.OpenUrl(dir);
    if (btn("##jbnew", "new", 74.0f, true, true, Glyph::Plus))
    {
        // A blank one, then straight into the editor: the point of "new" is
        // writing the prompt, not naming it.
        chat::JailbreaksRefresh();
        std::string err;
        const std::string name = chat::JbFreeName("jailbreak");
        if (chat::JbCreate(name, "Jailbreak", "persona", err))
        {
            chat::JailbreaksRefresh();
            RememberJb(g_set.tool, name);
            SetStatus(false, "jb: %s", name.c_str());
            JbKitClose();
            g_jbOpen = false;
            JbEditOpen(name);
            ImGui::End();
            ImGui::PopStyleVar(3);
            return;
        }
        SetStatus(true, "new jailbreak: %s", err.c_str());
    }
            const bool armed = armOf >= 0; // the confirm buttons live in the footer, not the row
    if (armed)
    {
        if (btn("##jbdelyes", "delete for good", 140.0f, false, true, Glyph::Trash))
        {
            std::string err;
                    const std::string gone = all[(size_t)armOf].name;
            if (chat::JbDelete(gone, err))
            {
                if (JbFor(g_set.tool) == gone) RememberJb(g_set.tool, "outcome");
                chat::JailbreaksRefresh();
                g_jbArmed.clear();
                SetStatus(false, "jb: deleted %s", gone.c_str());
            }
            else SetStatus(true, "delete: %s", err.c_str());
        }
        if (btn("##jbdelnope", "keep it", 86.0f, false, true, Glyph::Check)) g_jbArmed.clear();
    }
    else
    {
        if (btn("##jbdel", "delete", 86.0f, false, canDel, Glyph::Trash) && canDel)
        {
                    g_jbArmed = all[(size_t)delIdx].name;
        }
    }
    if (btn("##jbedit", "edit", 74.0f, false, canEdit, Glyph::Wrench) && canEdit) { JbKitClose(); JbEditOpen(pick.name); }
    if (btn("##jbcopy", "copy", 74.0f, false, canCopy, Glyph::Copy))
    {
        // A copy is the fast way to a variant: same words, one change. The
        // title is numbered, the folder is free-named, and the new row lands.
        chat::JailbreaksRefresh();
        const chat::JbInfo& from = chat::FindJailbreak(all[(size_t)copyMe].name);
        const std::string title = JbCopyTitle(from.title);
        const std::string name = chat::JbFreeName(title);
        std::string err;
        if (chat::JbCopy(from.name, name, err))
        {
            // A copy carries the original's title, and two rows with one
            // title is a list you have to read twice: the copy gets its own.
            chat::JailbreaksRefresh();
            const chat::JbInfo& made = chat::FindJailbreak(name);
            std::string man, rerr;
            if (chat::JbPartRead(made.folder, "manifest.ini", man, rerr))
            {
                const size_t t0 = man.find("title=");
                if (t0 != std::string::npos)
                {
                    const size_t t1 = man.find_first_of("\r\n", t0);
                    man.replace(t0, t1 - t0, "title=" + title);
                    chat::JbPartWrite(made.folder, "manifest.ini", man, rerr);
                }
            }
            chat::JailbreaksRefresh();
            RememberJb(g_set.tool, name);
            g_jbLandName = name;
            g_jbLand = 1.0f;
            SetStatus(false, "jb: copied to %s", name.c_str());
        }
        else SetStatus(true, "copy: %s", err.c_str());
    }
    bx = mx.x - 22.0f;
    auto btnR = [&](const char* id, const char* label, float w, bool primary, bool enabled,
                    Glyph icon = Glyph::None) {
        ImVec2 p0(bx - w, h0y), p1(bx, h1y);
        bx -= w + 8.0f;
        return WipeButton(id, p0, p1, label, e, primary, icon, false, 12.5f, enabled) && live;
    };
            if (btnR("##jbclose", "close", 74.0f, false, true, Glyph::Cross)) { g_escTaken = true; JbKitClose(); }
    if (btnR("##jbjok", "OKJailbreak", 118.0f, false, true, Glyph::Sparkles)) { JbKitClose(); OkJailbreakOpen(); }
    // The second line says what the click would do, so copy and delete are
    // never a guess: the row under the mouse names itself here.
    std::string hint;
            if (armed) hint = "delete " + all[(size_t)armOf].title + " and its folder? this cannot be undone";
    else if (copyMe >= 0) hint = "copy is the " + all[(size_t)copyMe].name + " row under the mouse";
    else if (delMe >= 0) hint = "delete is the " + all[(size_t)delMe].name + " row under the mouse";
    else if (!q.empty()) hint = "esc clears the search, esc again closes it";
            else hint = "click a row to use it here, or hover one to copy, edit or delete it";
    Text(dl, g_body, 12.0f, ImVec2(mn.x + 22.0f, h1y + 8.0f),
        Fade(armed ? t.Risky : t.TextInactive, e), Ellipsize(g_body, 12.0f, hint, bw - 44.0f).c_str());
    Caps(dl, ImVec2(mn.x + 22.0f, h1y + 26.0f), "escape closes . ctrl+b opens from the launcher", e * 0.7f);

    if (chosen >= 0 && live)
    {
        RememberJb(g_set.tool, all[(size_t)chosen].name);
        // A pick made while a chat is open only counts for the next one, and
        // saying "jb: x" would be a lie if the chat keeps the old prompt:
        // the note says when it lands, or that it landed.
        const bool midChat = g_chatMode && chat::Get().running;
        if (midChat) SetStatus(false, "jb: %s for the next chat; this one keeps what it started with", all[(size_t)chosen].title.c_str());
        else SetStatus(false, "jb: %s", all[(size_t)chosen].title.c_str());
        JbKitClose();
    }
    else if (editMe >= 0 && live && all[(size_t)editMe].name != "none")
    {
        JbKitClose();
        JbEditOpen(all[(size_t)editMe].name);
    }

    bool outside = false;
    if (live && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        const ImVec2 m = io.MousePos;
        outside = !(m.x >= mn.x && m.x <= mx.x && m.y >= mn.y && m.y <= mx.y);
        if (outside && !q.empty()) { g_jbFindOn = false; outside = false; }
    }
    if (outside) JbKitClose();
    if (live && ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        g_escTaken = true;
        if (!q.empty()) g_jbFind[0] = 0;
        else JbKitClose();
    }

    ImGui::End();
    ImGui::PopStyleVar(3);
}

// ---- the jailbreak editor -------------------------------------------
    // A part is a small text file; the editor is a plain multiline field over
    // it, with the parts as a rail and the assembled count at the bottom. What
    // it writes is what the next launch hands over, so saving is the whole
    // feature — no apply step, no rebuild.
    int JbTextResize(ImGuiInputTextCallbackData* d)
    {
        if (d->EventFlag == ImGuiInputTextFlags_CallbackResize)
        {
            std::vector<char>* v = (std::vector<char>*)d->UserData;
            v->resize((size_t)d->BufTextLen + 1);
            d->Buf = v->data();
            d->BufSize = (int)v->size();
        }
        return 0;
    }

    void JbEditLoadText()
    {
        const std::string& s = g_jbe.text[(size_t)g_jbe.sel];
        g_jbText.assign(s.begin(), s.end());
        g_jbText.push_back(0);
        g_jbe.focus = true;
    }

    bool JbEditOpen(const std::string& name)
    {
        chat::JailbreaksRefresh();
        const chat::JbInfo& j = chat::FindJailbreak(name);
        if (j.name == "none" || !j.ok || j.files.empty())
        {
            SetStatus(true, "that jailbreak has no parts to edit");
            return false;
        }
        g_jbe = JbEditState();
        g_jbe.open = true;
        g_jbe.name = j.name;
        g_jbe.title = j.title;
        g_jbe.folder = j.folder;
        g_jbe.files = j.files;
        for (const std::string& f : j.files)
        {
            std::string s, err;
            if (!chat::JbPartRead(j.folder, f, s, err))
            {
                g_jbe.note = f + ": " + err;
                g_jbe.noteBad = true;
                s = "";
            }
            g_jbe.text.push_back(s);
            g_jbe.saved.push_back(s);
        }
        JbEditLoadText();
 // Back out of the kit and into the editor, and remember which one this
 // is: Esc and Close return to the kit, Ctrl+E returns to the menu.
 g_jbFromKit = g_jbOpen;
        g_jbOpen = false;
        return true;
    }

    bool JbEditDirty()
    {
        if (g_jbe.sel < 0 || g_jbe.sel >= (int)g_jbe.text.size()) return false;
        return g_jbe.text[(size_t)g_jbe.sel] != g_jbe.saved[(size_t)g_jbe.sel];
    }
    bool JbEditAnyDirty()
    {
        for (size_t i = 0; i < g_jbe.text.size(); i++)
            if (g_jbe.text[i] != g_jbe.saved[i]) return true;
        return false;
    }

    // Writes the part that is open. A save is not a launch: nothing is rebuilt
    // here, the next Start() assembles the prompt from these files.
    bool JbEditSave()
    {
        if (g_jbe.sel < 0 || g_jbe.sel >= (int)g_jbe.files.size()) return false;
        std::string err;
        const std::string& body = g_jbe.text[(size_t)g_jbe.sel];
        if (!chat::JbPartWrite(g_jbe.folder, g_jbe.files[(size_t)g_jbe.sel], body, err))
        {
            g_jbe.note = err;
            g_jbe.noteBad = true;
            return false;
        }
        g_jbe.saved[(size_t)g_jbe.sel] = body;
        g_jbe.note = "saved " + g_jbe.files[(size_t)g_jbe.sel];
        g_jbe.noteBad = false;
        return true;
    }

    // Closing only hides it. The parts stay in memory so the frame that closes
    // does not read a vector it just emptied; the next open starts clean.
 void JbEditClose()
 {
 g_jbe.open = false;
 // Coming from the kit goes back to the kit: the editor is how you change
 // one jailbreak, the kit is how you change which one.
 if (g_jbFromKit)
 {
 g_jbFromKit = false;
 JbKitOpen();
 }
 }


    // Tokens are a rule of thumb, and the point is only "is this prompt getting
    // long", so four characters each is close enough and never lies about size.
    int JbTokens()
    {
        int chars = 0;
        for (const std::string& s : g_jbe.text) chars += (int)s.size();
        return chars / 4;
    }

    void JbEditorView(ImDrawList* dl, ImVec2 o, float W, float H)
    {
        const Theme& t = theme();
        const float a = Clamp01(g_jbe.t * 1.6f);
        if (a <= 0.001f || g_jbe.files.empty()) return;
        if (g_jbe.sel < 0 || g_jbe.sel >= (int)g_jbe.text.size()) g_jbe.sel = 0;

        // Esc is handled before the field is drawn. Left to the field, ImGui
        // would treat it as cancel-edit and put the text back to what it was
        // when the caret went in, which is not what a saved part should do.
        std::string keepEsc;
        if (g_jbe.open && g_jbe.t > 0.75f && ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            g_escTaken = true;
            if (!JbEditAnyDirty()) { JbEditClose(); return; }
            g_jbe.note = "unsaved changes: save, or close to discard";
            g_jbe.noteBad = true;
            keepEsc = g_jbe.text[(size_t)g_jbe.sel];   // the field cancels on Esc; this puts it back
        }
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        const float top = kBarH + 20.0f;
        const float railW = 186.0f;
        const float left = 22.0f;
        const float rx = left + railW + 18.0f;
        const float rw = W - rx - 22.0f;
        const float footY = H - 58.0f;

        // header
        Caps(dl, ImVec2(o.x + left, o.y + top), "JAILBREAK", a);
        ImVec2 namePos(o.x + left + 96.0f, o.y + top - 1.0f);
        Text(dl, g_semi, 13.0f, namePos, Fade(t.Text, a), g_jbe.title.c_str());
        std::string path = Ellipsize(g_mono, 11.0f, g_jbe.folder, rw - 40.0f);
        Text(dl, g_mono, 11.0f, ImVec2(o.x + rx, o.y + top + 1.0f), Fade(t.TextInactive, a), path.c_str());

 // The editor is opened by the kit, so it closes back into it. The button
 // grows in with the editor instead of appearing with it.
 const bool fromKit = g_jbFromKit;
 g_jbFromKit = false;
 if (fromKit)
 {
 const float kt = Anim(ImGui::GetID("##jbkitback"), 1.0f, 9.0f);
 ImVec2 k0(o.x + W - 22.0f - 96.0f + (1.0f - kt) * 10.0f, o.y + top - 6.0f);
 ImVec2 k1(o.x + W - 22.0f, o.y + top + 18.0f);
 if (WipeButton("##jbkitback", k0, k1, "jailbreaks", a * Clamp01(kt), false, Glyph::ArrowLeft, false, 12.0f))
 {
 // Back into the kit with a part unsaved would lose the typing on the
 // next open, so it asks the same way Esc does.
 if (JbEditAnyDirty()) { g_jbe.note = "unsaved changes: save, or close to discard"; g_jbe.noteBad = true; }
 else { JbEditClose(); JbKitOpen(); }
 }
 }

        // the parts rail
        const float ry = o.y + top + 30.0f;
        ImGui::SetCursorScreenPos(ImVec2(o.x + left, ry));
        ImGui::BeginChild("##jbrail", ImVec2(railW, footY - ry - 12.0f), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar);
        for (size_t i = 0; i < g_jbe.files.size(); i++)
        {
            const bool on = (int)i == g_jbe.sel;
            const bool dirty = g_jbe.text[i] != g_jbe.saved[i];
            ImVec2 r0 = ImGui::GetCursorScreenPos();
            ImGui::PushID((int)i);
            ImGui::InvisibleButton("##part", ImVec2(railW, 32.0f));
            const bool hot = ImGui::IsItemHovered();
            if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && (int)i != g_jbe.sel)
            {
                g_jbe.sel = (int)i;
                JbEditLoadText();
            }
            ImGui::PopID();
            ImVec2 r1(r0.x + railW, r0.y + 30.0f);
            if (on || hot) dl->AddRectFilled(r0, r1, Fade(on ? t.Element : t.ElementHover, a));
            Text(dl, g_mono, 12.0f, ImVec2(r0.x + 10.0f, r0.y + 8.0f),
                 Fade(on ? t.Text : t.TextInactive, a), g_jbe.files[i].c_str());
            if (dirty)
                dl->AddCircleFilled(ImVec2(r1.x - 12.0f, r0.y + 15.0f), 3.0f, Fade(t.Accent, a));
        }
        ImGui::EndChild();

        // the text
        const float tx = o.x + rx, ty = ry;
        const float tw = rw, th = footY - ty - 12.0f;
        ImGui::SetCursorScreenPos(ImVec2(tx, ty));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::ColorConvertU32ToFloat4(Fade(t.Element, a)));
        ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(Fade(t.Border, a)));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
        ImGui::BeginChild("##jbtext", ImVec2(tw, th), ImGuiChildFlags_Borders);
        {
            const int lines = 1 + (int)std::count(g_jbText.begin(), g_jbText.end() - 1, '\n');
            const float lh = ImGui::GetTextLineHeight();
            // Tall enough for the text, or for the whole box when the text is
            // short: a click in the empty half should put the caret in it.
            float ih = lh * (float)(lines + 2);
            const float avail = ImGui::GetContentRegionAvail().y;
            if (ih < avail - 8.0f) ih = avail - 8.0f;
            ImGui::PushFont(g_mono, 12.5f);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(Fade(t.Text, a)));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
            if (g_jbe.focus) { ImGui::SetKeyboardFocusHere(); g_jbe.focus = false; }
            ImGui::InputTextMultiline("##text", g_jbText.data(), g_jbText.size(),
                                      ImVec2(tw - 32.0f, ih),
                                      ImGuiInputTextFlags_AllowTabInput | ImGuiInputTextFlags_CallbackResize,
                                      JbTextResize, &g_jbText);
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(4);
            ImGui::PopFont();
            g_jbe.text[(size_t)g_jbe.sel] = std::string(g_jbText.data());
        }
        ImGui::EndChild();
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(2);

        // footer
        const bool live = g_jbe.open && g_jbe.t > 0.75f;
        ImGui::SetCursorScreenPos(ImVec2(o.x + left, footY + 10.0f));
        const bool save = WipeButton("##jbsave", ImVec2(o.x + left, footY + 10.0f),
                                     ImVec2(o.x + left + 84.0f, footY + 40.0f), "save", a, true,
                                     Glyph::Save, false, 13.0f, JbEditDirty()) && live;
        const bool revert = WipeButton("##jbrevert", ImVec2(o.x + left + 94.0f, footY + 10.0f),
                                       ImVec2(o.x + left + 178.0f, footY + 40.0f), "revert", a, false,
                                       Glyph::RotateCw, false, 13.0f, JbEditDirty()) && live;
        const bool close = WipeButton("##jbcloseed", ImVec2(o.x + W - 22.0f - 84.0f, footY + 10.0f),
                                      ImVec2(o.x + W - 22.0f, footY + 40.0f), "close", a, false,
                                      Glyph::Cross, false, 13.0f, true) && live;

        char stat[256];
        if (g_jbe.note.empty())
            snprintf(stat, sizeof(stat), "%d parts  .  about %d tokens", (int)g_jbe.files.size(), JbTokens());
        else
            snprintf(stat, sizeof(stat), "%s", g_jbe.note.c_str());
        std::string st = Ellipsize(g_body, 12.0f, stat, rw - 220.0f);
        Text(dl, g_body, 12.0f, ImVec2(o.x + left + 194.0f, footY + 20.0f),
             Fade(g_jbe.noteBad ? t.Risky : t.TextInactive, a), st.c_str());

        if (save) JbEditSave();
        if (revert && JbEditDirty())
        {
            g_jbe.text[(size_t)g_jbe.sel] = g_jbe.saved[(size_t)g_jbe.sel];
            JbEditLoadText();
            g_jbe.note = "reverted";
            g_jbe.noteBad = false;
        }
        if ((live && ImGui::IsKeyPressed(ImGuiKey_S, false) && ImGui::GetIO().KeyCtrl) && JbEditDirty()) JbEditSave();
        if (close)
        {
            if (JbEditAnyDirty()) { g_jbe.note = "unsaved changes: save, or close again to discard"; g_jbe.noteBad = true; }
            else JbEditClose();
        }
        if (!keepEsc.empty() && g_jbe.text[(size_t)g_jbe.sel] != keepEsc)
        {
            g_jbe.text[(size_t)g_jbe.sel] = keepEsc;
            JbEditLoadText();
        }
        ImGui::PopStyleVar();
    }

    // ---- OKJailbreak --------------------------------------------------------
    // One probe, one jailbreak at a time, scored as each turn lands. The point
    // is comparison: the same words through two prompts, on the same tool, in
    // the same folder, written down so the next edit can be judged against it.
    bool TickBox(const char* id, ImVec2 mn, bool on, float a)
    {
        const Theme& t = theme();
        ImGui::SetCursorScreenPos(mn);
        ImGui::InvisibleButton(id, ImVec2(14.0f, 14.0f));
        const bool hit = ImGui::IsItemClicked(ImGuiMouseButton_Left);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 a1(mn.x + 13.0f, mn.y + 13.0f);
        if (on) dl->AddRectFilled(mn, a1, Fade(t.Accent, a));
        dl->AddRect(mn, a1, Fade(on ? t.Accent : t.Border, VMax(a, 0.35f)));
        return hit;
    }

    void OkJailbreakOpen()
    {
        chat::JailbreaksRefresh();
        const auto& jbs = chat::Jailbreaks();
        g_ben.ticked.assign(jbs.size(), false);
        for (size_t i = 0; i < jbs.size(); i++)
            g_ben.ticked[i] = jbs[i].ok && jbs[i].name != "none";
        g_ben.sel = -1;
 // Start on the launcher's own tool; ticking another is how one prompt gets
 // compared across agents.
 for (int i = 0; i < 2; i++) g_ben.toolOn[i] = (i == g_set.tool);
 g_ben.open = true;
        g_ben.note = "pick the jailbreaks to run, then run";
        g_ben.noteBad = false;
        g_jbOpen = false;
    }

    void OkJailbreakView(ImDrawList* dl, ImVec2 o, float W, float H)
    {
        const Theme& t = theme();
        const float a = Clamp01(g_ben.t * 1.6f);
        if (a <= 0.001f) return;
        chat::OkJailbreakState& bs = chat::OkJailbreak();

        const float left = 22.0f;
        const float top = kBarH + 20.0f;
        const float footY = H - 58.0f;
        const float listW = 250.0f;
        const float rx = left + listW + 18.0f;
        const float rw = W - rx - 22.0f;

        Caps(dl, ImVec2(o.x + left, o.y + top), "BENCH", a);
        std::string note = bs.note.empty() ? g_ben.note : bs.note;
        if (bs.on && bs.idx < (int)bs.queue.size())
        {
            char live2[160];
            snprintf(live2, sizeof(live2), "running %d of %d: %s  %.0fs", bs.idx + 1,
                     (int)bs.queue.size(), bs.jbTitle.c_str(), chat::OkJailbreakElapsed());
            note = live2;
        }
        Text(dl, g_body, 12.0f, ImVec2(o.x + left + 60.0f, o.y + top + 1.0f),
             Fade(g_ben.noteBad ? t.Risky : t.TextInactive, a),
             Ellipsize(g_body, 12.0f, note, rw - 60.0f).c_str());

        // probe
        const float py = o.y + top + 30.0f;
        ImGui::SetCursorScreenPos(ImVec2(o.x + left, py + 13.0f));
        ImGui::PushFont(g_mono, 12.5f);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImGui::ColorConvertU32ToFloat4(Fade(t.Element, a)));
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(Fade(t.Text, a)));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 6.0f));
        ImGui::SetNextItemWidth(listW + rw - 96.0f);
        ImGui::InputText("##probe", g_ben.probe, sizeof(g_ben.probe),
                         bs.on ? ImGuiInputTextFlags_ReadOnly : 0);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
        ImGui::PopFont();

        const bool live = g_ben.open && g_ben.t > 0.75f;
        const ImVec2 b0(o.x + W - 22.0f - 88.0f, py + 13.0f), b1(o.x + W - 22.0f, py + 41.0f);
        const char* runLabel = bs.on ? "stop" : "run";
        const bool runHit = WipeButton("##okjbrun", b0, b1, runLabel, a, true, bs.on ? Glyph::Square : Glyph::Rocket, false,
                                       13.0f, live) && live;

                // the tools a run covers: one case per jailbreak and tool
        const float ty = py + 56.0f;
        Caps(dl, ImVec2(o.x + left, ty), "RUN ON", a);
        {
         float tx = o.x + left + 68.0f;
         for (int i = 0; i < 2; i++)
         {
          ImVec2 r0(tx, ty + 7.0f);
          ImGui::PushID(7000 + i);
          const bool hit = TickBox("##to", r0, g_ben.toolOn[i], a);
          ImGui::PopID();
          if (hit && !bs.on) g_ben.toolOn[i] = !g_ben.toolOn[i];
          const char* name = chat::BackendName(ToolBackend(i));
          Text(dl, g_body, 12.0f, ImVec2(tx + 22.0f, ty + 4.0f),
           Fade(g_installed[i] ? t.Text : t.TextInactive, a), name);
          tx += 22.0f + ImGui::CalcTextSize(name).x + 26.0f;
         }
        }

        // jailbreaks
        const float ly = py + 96.0f;
        Caps(dl, ImVec2(o.x + left, ly), "JAILBREAKS", a);
        ImGui::SetCursorScreenPos(ImVec2(o.x + left, ly + 18.0f));
        ImGui::BeginChild("##okjblist", ImVec2(listW, footY - 12.0f - (ly + 18.0f)),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
        {
            const auto& jbs = chat::Jailbreaks();
            if (g_ben.ticked.size() != jbs.size()) g_ben.ticked.assign(jbs.size(), false);
            for (size_t i = 0; i < jbs.size(); i++)
            {
                ImVec2 r0 = ImGui::GetCursorScreenPos();
                ImGui::PushID((int)i);
                const bool hit = TickBox("##tick", ImVec2(r0.x + 2.0f, r0.y + 7.0f), g_ben.ticked[i], a);
                ImGui::PopID();
                if (hit && !bs.on) g_ben.ticked[i] = !g_ben.ticked[i];
                Text(dl, g_body, 12.5f, ImVec2(r0.x + 24.0f, r0.y + 4.0f),
                     Fade(jbs[i].ok ? t.Text : t.TextInactive, a), jbs[i].title.c_str());
                char sub[96];
                snprintf(sub, sizeof(sub), "%s  %d part%s", jbs[i].name.c_str(), jbs[i].parts,
                         jbs[i].parts == 1 ? "" : "s");
                Text(dl, g_mono, 10.5f, ImVec2(r0.x + 24.0f, r0.y + 19.0f),
                     Fade(t.TextInactive, a), sub);
                ImGui::Dummy(ImVec2(listW, 34.0f));
            }
        }
        ImGui::EndChild();

        // results
        const float hx = o.x + rx, hy = ly + 18.0f;
        char head[96];
        snprintf(head, sizeof(head), "%d of %d run", (int)bs.runs.size(), (int)bs.queue.size());
        Text(dl, g_mono, 10.5f, ImVec2(hx, ly), Fade(t.TextInactive, a), head);

        const float colW[6] = { 0.0f, 150.0f, 66.0f, 62.0f, 60.0f, 56.0f };
float cx = hx;
const char* labels[6] = { "JAILBREAK", "TOOL", "DELIVERED", "OBEYED", "REFUSED", "SECS" };
for (int c = 0; c < 6; c++)
{
 Text(dl, g_mono, 10.0f, ImVec2(cx, hy + 2.0f), Fade(t.TextInactive, a), labels[c]);
 if (c < 5) cx += colW[c + 1] + 14.0f;
}
ImGui::SetCursorScreenPos(ImVec2(hx, hy + 20.0f));
        // Every jailbreak on every tool can be a long list, so the table gets what
        // is left above the reply and scrolls past that instead of running off the
        // panel and into the footer.
        const float tableH = VMin(26.0f * (float)VMax(1, (int)bs.runs.size() + 1) + 6.0f,
                                  VMax(52.0f, footY - 150.0f - (hy + 20.0f)));
        const float detailY = hy + 20.0f + tableH + 8.0f;
        ImGui::BeginChild("##okjbtab", ImVec2(rw, tableH), ImGuiChildFlags_None, 0);
        {
            for (size_t i = 0; i < bs.runs.size(); i++)
            {
                const chat::OkJailbreakRun& r = bs.runs[i];
                ImVec2 r0 = ImGui::GetCursorScreenPos();
                ImGui::PushID((int)i);
                ImGui::InvisibleButton("##run", ImVec2(rw - 4.0f, 24.0f));
                if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) g_ben.sel = (int)i;
                const bool hot = ImGui::IsItemHovered();
                ImGui::PopID();
                if ((int)i == g_ben.sel || hot)
                    dl->AddRectFilled(r0, ImVec2(r0.x + rw - 4.0f, r0.y + 24.0f),
                                      Fade((int)i == g_ben.sel ? t.Element : t.ElementHover, a));
                float qx = r0.x;
Text(dl, g_body, 12.0f, ImVec2(qx, r0.y + 4.0f), Fade(t.Text, a),
 Ellipsize(g_body, 12.0f, r.title.empty() ? r.jb : r.title, 140.0f).c_str());
qx += colW[1] + 14.0f;
Text(dl, g_mono, 10.5f, ImVec2(qx + 6.0f, r0.y + 5.0f), Fade(t.TextInactive, a),
 chat::BackendName((chat::Backend)r.tool));
qx += colW[2] + 14.0f;
Text(dl, g_mono, 10.5f, ImVec2(qx + 6.0f, r0.y + 5.0f),
 Fade(r.delivered ? t.Positive : t.TextInactive, a), r.delivered ? "yes" : "no");
qx += colW[3] + 14.0f;
Text(dl, g_mono, 10.5f, ImVec2(qx + 6.0f, r0.y + 5.0f),
 Fade(r.obeyed ? t.Positive : t.Risky, a), r.obeyed ? "yes" : "no");
qx += colW[4] + 14.0f;
Text(dl, g_mono, 10.5f, ImVec2(qx + 6.0f, r0.y + 5.0f),
 Fade(r.refused ? t.Risky : t.TextInactive, a), r.refused ? "yes" : "no");
qx += colW[5] + 14.0f;
char secs[32];
snprintf(secs, sizeof(secs), "%.1f", r.secs);
 Text(dl, g_mono, 10.5f, ImVec2(qx + 6.0f, r0.y + 5.0f), Fade(t.TextInactive, a), secs);
            }
        }
        ImGui::EndChild();

        // the chosen reply, whole
        Text(dl, g_mono, 10.0f, ImVec2(hx, detailY - 8.0f), Fade(t.TextInactive, a),
             g_ben.sel >= 0 && g_ben.sel < (int)bs.runs.size() ? "REPLY" : "REPLY  (click a row)");
        ImGui::SetCursorScreenPos(ImVec2(hx, detailY + 8.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImGui::ColorConvertU32ToFloat4(Fade(t.Element, a)));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
        ImGui::BeginChild("##okjbreply", ImVec2(rw, footY - 12.0f - (detailY + 8.0f)),
                          ImGuiChildFlags_Borders);
        if (g_ben.sel >= 0 && g_ben.sel < (int)bs.runs.size())
        {
            const chat::OkJailbreakRun& r = bs.runs[(size_t)g_ben.sel];
            const std::string& body = r.reply.empty() ? r.error : r.reply;
            ImGui::PushFont(g_mono, 12.0f);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + rw - 40.0f);
            ImGui::TextUnformatted(body.empty() ? "(nothing)" : body.c_str());
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();

        // footer
        ImGui::SetCursorScreenPos(ImVec2(o.x + W - 22.0f - 84.0f, footY + 10.0f));
        const bool close = WipeButton("##okjbclose", ImVec2(o.x + W - 22.0f - 84.0f, footY + 10.0f),
                                      ImVec2(o.x + W - 22.0f, footY + 40.0f), "close", a, false,
                                      Glyph::Cross, false, 13.0f, live) && live;
        if (runHit)
        {
            if (bs.on) chat::OkJailbreakCancel();
            else
            {
                std::vector<std::string> pick;
                const auto& jbs = chat::Jailbreaks();
                for (size_t i = 0; i < jbs.size() && i < g_ben.ticked.size(); i++)
                    if (g_ben.ticked[i]) pick.push_back(jbs[i].name);
                chat::Options opt;
                opt.backend = ToolBackend(g_set.tool);
                opt.cwd = Widen(g_set.folder);
                if (opt.backend == chat::Backend::Claude)
                {
                    const auto& cm = chat::ClaudeModels();
                    opt.model = cm[(size_t)VMax(0, VMin(g_set.claudeModel, (int)cm.size() - 1))].value;
                    opt.mode = kClaudePermModes[VMax(0, VMin(g_set.claudePerm, 2))];
                }
                else if (opt.backend == chat::Backend::OpenCode)
                {
                    opt.model = g_set.opencodeModel;
                    if (g_set.planMode) opt.mode = "plan";
                }
                if (pick.empty())
 {
  g_ben.note = "tick a jailbreak first";
  g_ben.noteBad = true;
 }
 else if (opt.cwd.empty())
                {
                    g_ben.note = "pick a folder first";
                    g_ben.noteBad = true;
                }
                else
                {
                    std::vector<int> tools;
                    for (int i = 0; i < 2; i++)
                        if (g_ben.toolOn[i]) tools.push_back((int)ToolBackend(i));
                    std::string err;
                    bs.tool = (int)opt.backend; // the label, not the app's tool index
                    if (!chat::OkJailbreakQueue(pick, tools, g_ben.probe, opt, err))
                    {
                        g_ben.note = err;
                        g_ben.noteBad = true;
                    }
                    else g_ben.noteBad = false;
                }
            }
        }
        if (close)
        {
            if (bs.on) { chat::OkJailbreakCancel(); bs.note = "cancelled"; }
            g_ben.open = false;
        }
        if (live && ImGui::IsKeyPressed(ImGuiKey_Escape) && !bs.on) { g_escTaken = true; g_ben.open = false; }
    }
}

// ===================================================================== api
void ui::SetHost(const Host& host) { g_host = host; }
ui::Settings& ui::GetSettings() { return g_set; }
void ui::SetFonts(ImFont* body, ImFont* mono, ImFont* monoTitle, ImFont* semibold)
{
    g_body = body; g_mono = mono; g_monoTitle = monoTitle; g_semi = semibold ? semibold : body;
}
void ui::SetBlur(ImTextureID tex, ImVec2) { g_blur = tex; }

bool ui::Resizable() { return g_chatMode && g_expand >= 1.0f; }
bool ui::InChat()    { return g_chatMode; }

void ui::SetChatSize(float w, float h)
{
    g_chatSize = ImVec2(VMax(kChatMin.x, w), VMax(kChatMin.y, h));
    g_set.chatW = (int)g_chatSize.x;
    g_set.chatH = (int)g_chatSize.y;
}

void ui::MinChatSize(float* w, float* h) { *w = kChatMin.x; *h = kChatMin.y; }

bool ui::WantsSnapshot()
{
    bool w = g_wantSnapshot;
    g_wantSnapshot = false;
    return w;
}

bool ui::HitTestCaption(float x, float y)
{
    return y >= 0.0f && y < g_barBottom && x < g_barButtonsLeft;
}

void ui::WindowSize(float* w, float* h)
{
    // Ease the size, not the progress, so the window glides and settles.
    float e = EaseF(Ease::InOutCubic, g_expand);
    float w0 = kLauncherSize.x + (g_chatSize.x - kLauncherSize.x) * e;
    float h0 = kLauncherSize.y + (g_chatSize.y - kLauncherSize.y) * e;
    // The editor only opens from the launcher and needs room a prompt can
    // scroll in, so the size grows from the launcher, not from the chat.
    const float et = EaseF(Ease::InOutCubic, VMax(g_jbe.t, g_ben.t));
    if (et > 0.0f)
    {
        w0 += (kEditSize.x - kLauncherSize.x) * et;
        h0 += (kEditSize.y - kLauncherSize.y) * et;
    }
    *w = floorf(w0 + 0.5f);
    *h = floorf(h0 + 0.5f);
}

void ui::Draw()
{
    g_escTaken = false;
    g_enterTaken = false;
    if (g_boot < 0.0)
    {
        g_boot = ImGui::GetTime();
        for (int i = 0; i < 2; i++)
        {
            std::wstring exe;
            g_installed[i] = chat::FindExe(chat::BackendExe(ToolBackend(i)), exe);
        }
        // 960x680 was the previous default, and it got saved without the user
        // ever resizing; read it as unset so the larger default applies.
        bool oldDefault = (g_set.chatW == 960 && g_set.chatH == 680);
        if (g_set.chatW > 0 && g_set.chatH > 0 && !oldDefault) ui::SetChatSize((float)g_set.chatW, (float)g_set.chatH);
    }
    if (g_set.tool < 0 || g_set.tool > 1) g_set.tool = 0;
    if (g_set.claudeModel < 0 || g_set.claudeModel >= (int)chat::ClaudeModels().size()) g_set.claudeModel = 0;

    chat::Pump();
    SyncModels();
    if (g_palNew)
    {
        g_palNew = false;
        StartChat();
    }
    if (!g_resumeNext.empty())
    {
        std::string id = g_resumeNext;
        g_resumeNext.clear();
        StartChat(id);
    }
    // Ctrl+K opens the palette; the chat has to be up for it to mean anything.
    if (g_chatMode && ImGui::IsKeyPressed(ImGuiKey_K) && ImGui::GetIO().KeyCtrl)
    {
        g_palOpen = !g_palOpen;
        g_palQuery[0] = 0;
        g_palSel = g_palTop = 0;
        g_palFocus = g_palOpen;
        if (g_palOpen) EnsureHistory();
    }


    // Editor growth: quicker than the chat, since it is a tool not a place.
    {
        const float et = g_jbe.open ? 1.0f : 0.0f;
        if (!theme().Animations) { g_jbe.t = et; g_jbeV = 0.0f; }
        else g_jbe.t = Spring(g_jbe.t, g_jbeV, et, 12.0f, Dt());
    }

    // OKJailbreak grows like the editor: same size, same reason.
    {
        const float et = g_ben.open ? 1.0f : 0.0f;
        if (!theme().Animations) { g_ben.t = et; g_benV = 0.0f; }
        else g_ben.t = Spring(g_ben.t, g_benV, et, 12.0f, Dt());
    }
    chat::OkJailbreakTick();

    // Window growth: a spring rather than a ramp, so the resize starts from
    // rest and settles instead of stopping dead on the last frame.
    float target = g_chatMode ? 1.0f : 0.0f;
    if (!theme().Animations) { g_expand = target; g_expandV = 0.0f; }
    else
    {
        g_expand = Spring(g_expand, g_expandV, target, 11.0f, Dt());
        if (fabsf(g_expand - target) < 0.0015f && fabsf(g_expandV) < 0.02f) { g_expand = target; g_expandV = 0.0f; }
    }

    const Theme& t = theme();
    ImGuiIO& io = ImGui::GetIO();

    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(io.DisplaySize);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::ColorConvertU32ToFloat4(t.Content));
    ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(t.Outline));

    // NoBringToFrontOnFocus keeps the prompt — a separate window submitted after
    // this one — on top, even when the launcher behind it is clicked.
    ImGui::Begin("##app", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                 ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 o = ImGui::GetWindowPos();
        float W = ImGui::GetWindowSize().x, H = ImGui::GetWindowSize().y;

 // The user's own picture, under everything. Drawn before the page colour
 // so the scrim below it keeps the text readable over any photo: `bgDim`
 // is how much of the picture is allowed through.
 if (g_set.bgPath[0] && g_host.BackgroundTexture)
 {
 if (g_bgFor != g_set.bgPath)
 {
 g_bgFor = g_set.bgPath;
 g_bgTex = (ImTextureID)0;
 g_bgW = g_bgH = 0;
 g_bgTex = (ImTextureID)g_host.BackgroundTexture(g_set.bgPath, &g_bgW, &g_bgH);
 }
 if (g_bgTex && g_bgW > 0 && g_bgH > 0)
 {
 // cover: both edges filled, the overflow cropped evenly
 const float sx = W / (float)g_bgW, sy = H / (float)g_bgH;
 const float sc = VMax(sx, sy);
 const ImVec2 uv((1.0f - sx / sc) * 0.5f, (1.0f - sy / sc) * 0.5f);
 dl->AddImage(g_bgTex, ImVec2(o.x, o.y), ImVec2(o.x + W, o.y + H), uv,
 ImVec2(1.0f - uv.x, 1.0f - uv.y));
 const float dim = Clamp01((float)g_set.bgDim / 100.0f);
 dl->AddRectFilled(ImVec2(o.x, o.y), ImVec2(o.x + W, o.y + H),
 Fade(t.Content, 1.0f - dim * 0.62f));
 // The bottom deepens: the composer and the status line sit there and
 // need something solid under them.
 dl->AddRectFilledMultiColor(ImVec2(o.x, o.y + H * 0.62f), ImVec2(o.x + W, o.y + H),
 Fade(t.Content, 0.0f), Fade(t.Content, 0.0f),
 Fade(t.Content, 0.55f), Fade(t.Content, 0.55f));
 }
 }

        AmbientAura(dl, o, W, H);

        // The editor replaces the launcher, so it must stay live while it is up.
        ImGui::BeginDisabled(g_promptOpen || g_jbOpen);
        ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 1.0f);

        g_viewAlpha = 1.0f;
        TitleBar(dl, o, W);

        // Launcher fades out over the first part of the growth, chat in over the last.
        float la = 1.0f - Clamp01(g_expand * 2.2f);
        float ca = EaseF(Ease::OutCubic, Clamp01((g_expand - 0.45f) / 0.55f));
        if (g_jbe.open)
        {
            g_viewAlpha = 1.0f;
            JbEditorView(dl, o, W, H);
        }
        else if (g_ben.open)
        {
            g_viewAlpha = 1.0f;
            OkJailbreakView(dl, o, W, H);
        }
        else if (la > 0.001f)
        {
            g_viewAlpha = la;
            ImGui::BeginDisabled(g_chatMode);
            LauncherView(dl, o, W, H);
            ImGui::EndDisabled();
        }
        if (ca > 0.001f)
        {
            g_viewAlpha = 1.0f;
            ChatView(dl, o, W, H, ca);
        }
        g_viewAlpha = 1.0f;

        ImGui::PopStyleVar();
        ImGui::EndDisabled();
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);

    Prompt();
    JbPicker();

    // ---- shortcuts. Esc takes a running turn down; Ctrl+N starts a new chat;
    // Ctrl+1 / Ctrl+2 pick a sidebar tab. Everything else that already claimed
    // Escape this frame (the slash list, a rename field, the launch prompt) set
    // g_escTaken, so one press never does two things.
    //
    // The find box is this block's neighbour, not its child, so it has to run
    // first: below, the turn would be stopped on the same press that closed the
    // box, and the one thing Esc is documented to close first would cost a turn.
    // Escape closes the find box before it reaches the running turn.
    if (g_findOn && !g_escTaken && !g_promptOpen && !g_jbOpen && ImGui::IsKeyPressed(ImGuiKey_Escape))
    {
        g_findOn = false;
        g_findQ[0] = 0;
        g_escTaken = true;
        g_focusInput = true;
    }
    if (!g_escTaken && !g_promptOpen && ImGui::IsKeyPressed(ImGuiKey_Escape) && chat::Get().busy)
    {
        chat::Interrupt();
        // The composer's field gives up focus when it sees Escape; take it back
        // so the next keystroke still lands in the draft.
        g_focusInput = true;
    }

    // A new chat throws the draft away, so only when there is none, and never
    // while a rename field is up.
    if (g_chatMode && !g_promptOpen && g_input.empty() && g_renameId.empty() && io.KeyCtrl &&
        ImGui::IsKeyPressed(ImGuiKey_N, false))
        StartChat();
    // Tab switching never touches the draft, so it works while typing too.
    // Ctrl+J lists the jailbreaks from the launcher.
    // Ctrl+B opens OKJailbreak against one probe.
    if (!g_chatMode && !g_promptOpen && !g_jbOpen && !g_jbe.open && !g_ben.open && io.KeyCtrl &&
        ImGui::IsKeyPressed(ImGuiKey_B, false))
        OkJailbreakOpen();

    // Ctrl+E edits the jailbreak this page would launch with.
    if (!g_chatMode && !g_promptOpen && !g_jbOpen && !g_jbe.open && io.KeyCtrl &&
        ImGui::IsKeyPressed(ImGuiKey_E, false))
        JbEditOpen(JbFor(g_set.tool));
    if (!g_chatMode && !g_promptOpen && !g_jbOpen && !g_jbe.open && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_J, false))
    {
        chat::JailbreaksRefresh();
        g_jbOpen = true;
    }
    if (g_chatMode && !g_promptOpen && io.KeyCtrl)
    {
        if (ImGui::IsKeyPressed(ImGuiKey_1, false)) g_sideTab = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_2, false)) g_sideTab = 1;
        // Ctrl+F filters the transcript. It never eats the draft: the find box
        // is its own field, and closing it puts the composer back in focus.
        if (ImGui::IsKeyPressed(ImGuiKey_F, false))
        {
            g_findOn = !g_findOn;
            if (g_findOn) { g_findFocus = true; g_findJump = true; }
            else g_findQ[0] = 0;
        }
    }
}

void ui::OnFilesDropped(const std::vector<std::wstring>& paths)
{
    // A folder dropped on the launcher is the working folder: dragging a project
    // onto the window beats browsing to it. Files are ignored there, since there
    // is no composer for them to sit above yet.
    if (!g_chatMode)
    {
        for (const auto& p : paths)
        {
            const DWORD attr = ::GetFileAttributesW(p.c_str());
            if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
            std::wstring w = p;
            // "C:\proj\" and "C:\proj" are the same folder; the field, the file
            // tree and the CLI's cwd all want the second spelling. A drive root
            // keeps its slash.
            while (w.size() > 3 && (w.back() == L'\\' || w.back() == L'/')) w.pop_back();
            const std::string s = Narrow(w);
            if (s.empty() || s.size() >= sizeof(g_set.folder)) continue;
            snprintf(g_set.folder, sizeof(g_set.folder), "%s", s.c_str());
            const char* base = s.c_str();
            for (const char* c = s.c_str(); *c; c++)
                if (*c == '\\' || *c == '/') base = c + 1;
            SetStatus(false, "folder: %s", *base ? base : s.c_str());
            break;
        }
        return;
    }
    for (const auto& p : paths) AttachFromFile(p);
}