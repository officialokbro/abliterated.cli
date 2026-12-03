//
// abliterated.cli — a small launcher for OpenCode and Claude CLI, built on velo.
//
// Black and white, square, animated. Either tool opens as a chat inside the app
// (see chat/session.h), and the window grows to make room for it. Platform
// work — links, the folder picker, moving and closing the window — goes
// through the callbacks in Host.

#pragma once
#include "velo.h"
#include <string>
#include <vector>

namespace ui
{
    enum Tool { Tool_OpenCode = 0, Tool_Claude = 1, Tool_Omp = 2 };

    // Platform callbacks the host fills in.
    struct Host
    {
        void (*Minimize)() = nullptr;
        // Snaps to the work area and back. The window is frameless, so these
        // are the only maximise controls there are (plus a title-bar double
        // click, which Windows itself turns into the same thing).
        void (*ToggleMaximize)() = nullptr;
        bool (*IsMaximized)() = nullptr;
        void (*Close)() = nullptr;
        void (*OpenUrl)(const char* url) = nullptr;
        // Folder picker; writes a UTF-8 path and returns true if one was chosen.
        bool (*PickFolder)(char* out, int outSize) = nullptr;
        // Decodes a png/jpeg into a texture the draw list can place, capped at
        // 128 px on the long side, and reports the size it made. The host keeps
        // the copy, keyed on the bytes, so the same image is uploaded once.
        // Returns an ImTextureID (0 when the bytes are not an image).
 void* (*ImageTexture)(const void* bytes, int size, int* w, int* h) = nullptr;
 // The same, from a path and at wallpaper size (2560 on the long side).
 // Cached by path and last-write time, so asking every frame is a stat
 // call and swapping the file on disk is picked up on its own.
 void* (*BackgroundTexture)(const char* path, int* w, int* h) = nullptr;
 // File dialog for a picture. False when cancelled.
 bool (*PickImage)(char* out, int outSize) = nullptr;
        // Asks the user where to write a file, with `suggested` as the name it
        // starts on. False when the dialog was cancelled.
        bool (*SaveFile)(const char* suggested, char* out, int outSize) = nullptr;
    };

    // What persists between runs. The host loads and saves it.
    struct Settings
    {
        int  tool = Tool_OpenCode;
        char opencodeModel[160] = ""; // provider/model id; "" = OpenCode's own default
        bool planMode = false;        // OpenCode's read-only "plan" mode
        bool skipPrompt = false;      // "don't ask again" on the star / follow prompt
        char folder[520] = "";        // working folder for either tool (UTF-8)
 // The user's own picture behind the page: a path the host decodes, and
 // how much of it shows through (0..100). Empty means no picture.
 char bgPath[520] = "";
 int bgDim = 62;
        int  claudeModel = 0;         // index into chat::ClaudeModels()
        // The same pick as a value ("opus", "sonnet", a full id). The list is
        // whatever the installed CLI serves, so the index alone can't be
        // trusted across versions; this is what gets matched on load.
        char claudeModelId[80] = "";
        // Claude's permission policy: 0 ask, 1 auto-accept edits, 2 skip
        // everything. A launch flag, not a live switch — the CLI can't leave
        // bypass once it started in it. A first run asks: the card is where
        // the work is shown, and nothing should touch the folder unasked
        // because a default said so.
        int  claudePerm = 0;
        // Folders launched into, newest first, so the picker does not have to be
        // retyped. recentN says how many of the five are live.
        char recent[5][520] = {};
        int  recentN = 0;
        // The jailbreak choice: the working folder first, then the tool, then
        // this default. "none" is a real choice at any level.
        char jbDefault[64] = "";
        char jbTool[3][64] = {};
        std::vector<std::pair<std::string, std::string>> jbAt;   // folder -> name

        int  chatW = 0, chatH = 0;    // the chat's size, once the user has resized it
        // Where the window was, in screen pixels, so it opens where it was
        // left. winPos says whether there is a position to trust yet.
        int  winX = 0, winY = 0;
        bool winPos = false;
        // No easing anywhere: every animation lands on its end state at once.
        bool reduceMotion = false;
        // Effort chosen per model, keyed "<agent>|<model id>" (e.g.
        // "opencode|opencode/big-pickle"), re-applied whenever that model is picked.
        std::vector<std::pair<std::string, std::string>> efforts;
    };

    void SetHost(const Host& host);
    Settings& GetSettings();

    // Body, monospace, monospace title, and semibold (chat headings).
    void SetFonts(ImFont* body, ImFont* mono, ImFont* monoTitle, ImFont* semibold);

    // Build the whole app. Fills the client area; call once per frame between
    // ImGui::NewFrame() and ImGui::Render(). The first call starts a background
    // `opencode models` to fill the model list.
    void Draw();

    // The client size the UI wants this frame. It animates between the launcher
    // and the chat; the host resizes the window to match, around its centre.
    void WindowSize(float* w, float* h);

    // The open chat can be resized by its edges. While Resizable() the host
    // reports user resizes through SetChatSize(); the launcher stays fixed.
    bool Resizable();

    // True once the chat is up (and stays true while it comes and goes), so
    // the host can put the chat's name in the window title.
    bool InChat();
    void SetChatSize(float w, float h);
    void MinChatSize(float* w, float* h);

    // True on the frame the launch prompt opens. The host should copy that
    // frame's back buffer, blur it, and hand it back with SetBlur().
    bool WantsSnapshot();
    void SetBlur(ImTextureID tex, ImVec2 size);

    // For WM_NCHITTEST: true where a press should drag the window (the top bar,
    // minus its buttons). Client coordinates.
    bool HitTestCaption(float x, float y);

    // Called from main.cpp's WM_DROPFILES. Any supported image file in the drop
    // (png / jpg / jpeg / webp / gif) is loaded and queued as a pending
    // attachment on the composer; non-image files are ignored.
    void OnFilesDropped(const std::vector<std::wstring>& paths);
}
