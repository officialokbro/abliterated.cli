//
// Coding-agent sessions over stdio. See session.h for the two protocols.

#include "session.h"
#include "json.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#include "../res/resource.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <stdio.h>

namespace chat
{
    namespace
    {
        // ============================================================ process
        // Owned jointly by the session and its reader threads, so a thread still
        // draining a pipe after Stop() never touches freed memory.
        struct Proc
        {
            HANDLE inW = nullptr;
            HANDLE proc = nullptr;
            HANDLE job = nullptr;
            std::mutex m;
            std::deque<std::string> lines;
            std::string errTail;
            std::atomic<bool> outDone{ false };
        };

        std::shared_ptr<Proc> g_p;
        State   g_s;
        Options g_opt;
        bool    g_stopping = false;
        DWORD   g_stopTick = 0;
        int     g_reqCounter = 0;

        // Tool inputs for pending Claude permission requests, keyed by request id:
        // an allow has to echo the input back as `updatedInput`.
        std::vector<std::pair<std::string, json::Value>> g_permInputs;

        // ACP bookkeeping.
        int         g_rpcId = 0;
        int         g_idInit = -1, g_idNew = -1, g_idPrompt = -1, g_idList = -1;
        std::vector<int> g_configIds;             // set_config_option calls in flight
        std::vector<int> g_deleteIds;             // session/delete calls in flight
        std::string g_effortId;                   // the agent's configId for effort
        int         g_dropId = -1;                // session/delete for an unused session, on Stop
        bool        g_dropDone = false;           // ...and its reply has arrived
        bool        g_closePending = false;       // stdin closes once it has (or after 1.5 s)
        int         g_startupConfigs = 0;         // of those, how many gate "ready"
        bool        g_canLoad = false;            // agent advertised loadSession
        bool        g_loading = false;            // session/load replaying history
        std::string g_acpSession;

        std::string Narrow(const std::wstring& w)
        {
            if (w.empty()) return std::string();
            int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
            std::string s((size_t)n, '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
            return s;
        }

        void Reader(std::shared_ptr<Proc> p, HANDLE h, bool isErr)
        {
            std::string buf;
            char tmp[8192];
            DWORD n = 0;
            while (::ReadFile(h, tmp, sizeof(tmp), &n, nullptr) && n > 0)
            {
                std::lock_guard<std::mutex> lock(p->m);
                if (isErr)
                {
                    p->errTail.append(tmp, n);
                    if (p->errTail.size() > 4000) p->errTail.erase(0, p->errTail.size() - 4000);
                    continue;
                }
                buf.append(tmp, n);
                size_t pos;
                while ((pos = buf.find('\n')) != std::string::npos)
                {
                    std::string line = buf.substr(0, pos);
                    buf.erase(0, pos + 1);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (!line.empty()) p->lines.push_back(std::move(line));
                }
            }
            ::CloseHandle(h);
            if (!isErr)
            {
                std::lock_guard<std::mutex> lock(p->m);
                if (!buf.empty()) p->lines.push_back(buf);
                p->outDone = true;
            }
        }

        void WriteLine(const std::string& s)
        {
            if (!g_p || !g_p->inW) return;
            std::string line = s;
            line += '\n';
            DWORD w = 0;
            ::WriteFile(g_p->inW, line.data(), (DWORD)line.size(), &w, nullptr);
        }

        // ============================================================ chat model

        // "starting <agent> in <dir>" is only worth a line while the handshake
        // runs; once the session is up the empty state says the same thing in
        // the middle of the view, and a stale line at the top reads like history.
        void DropStartNotice()
        {
            if (g_s.msgs.empty()) return;
            Message& m = g_s.msgs.back();
            if (m.role != Message::Notice || m.error) return;
            if (m.text.compare(0, 9, "starting ") != 0 && m.text.compare(0, 25, "reopening a session with ") != 0)
                return;
            g_s.msgs.pop_back();
            g_s.revision++;
        }

    void Notice(const std::string& text, bool err)
        {
            Message m;
            m.role = Message::Notice;
            m.text = text;
            m.error = err;
            g_s.msgs.push_back(m);
        }

        // The assistant message the current turn writes into; a new one starts
        // after anything that isn't assistant output.
        Message& Assistant()
        {
            if (g_s.msgs.empty() || g_s.msgs.back().role != Message::Assistant)
            {
                Message m;
                m.role = Message::Assistant;
                g_s.msgs.push_back(m);
            }
            return g_s.msgs.back();
        }

        Block* FindBlock(const std::string& msgId, int index)
        {
            for (auto it = g_s.msgs.rbegin(); it != g_s.msgs.rend(); ++it)
                for (auto& b : it->blocks)
                    if (b.msgId == msgId && b.index == index) return &b;
            return nullptr;
        }

        Block* FindTool(const std::string& toolId)
        {
            if (toolId.empty()) return nullptr;
            for (auto it = g_s.msgs.rbegin(); it != g_s.msgs.rend(); ++it)
                for (auto& b : it->blocks)
                    if (b.kind == Block::Tool && b.toolId == toolId) return &b;
            return nullptr;
        }

        Block* FindPerm(const std::string& permId)
        {
            for (auto it = g_s.msgs.rbegin(); it != g_s.msgs.rend(); ++it)
                for (auto& b : it->blocks)
                    if (b.permId == permId) return &b;
            return nullptr;
        }

        Block& NewTool(const std::string& id, const std::string& name)
        {
            Block nb;
            nb.kind = Block::Tool;
            nb.toolId = id;
            nb.toolName = name;
            Assistant().blocks.push_back(nb);
            return Assistant().blocks.back();
        }

        void EndTurn()
        {
            g_s.busy = false;
            g_s.thinking = false;
            // A turn that ended (interrupted, say) leaves no tool spinning.
            for (auto& msg : g_s.msgs)
                for (auto& b : msg.blocks)
                    if (b.kind == Block::Tool && !b.done)
                    {
                        b.done = true;
                        if (b.perm == Perm::Pending) b.perm = Perm::Denied;
                    }
        }

        std::string Clip(const std::string& s, size_t n)
        {
            if (s.size() <= n) return s;
            return s.substr(0, n) + "\n...";
        }

        // A result over the cap is cut on a line break so no row is shown
        // half-way, and the rows the cap dropped are counted: the card's
        // `n more lines` has to cover the whole output, or a 400-line log
        // claims only a few lines are left.
        void SetResult(Block& b, const std::string& text)
        {
            const size_t cap = 3000;
            if (text.size() <= cap) { b.result = text; b.cutLines = 0; b.full.clear(); return; }
            size_t cut = text.rfind('\n', cap);
            cut = (cut == std::string::npos || cut < cap / 2) ? cap : cut + 1;
            b.result = text.substr(0, cut);
            int dropped = 0;
            for (size_t i = cut; i < text.size(); i++) if (text[i] == '\n') dropped++;
            if (!text.empty() && text.back() != '\n') dropped++;   // the last row
            b.cutLines = dropped > 0 ? dropped : 1;
            b.result += "\n...";
            // Keep the rest for the copy chip, bounded so one runaway tool cannot
            // hold megabytes. Past 200 KB the copy is that much and no more,
            // which still beats the 3000 characters the card shows.
            const size_t keep = 200 * 1024;
            b.full = text.size() > keep ? text.substr(0, keep) : text;
        }

        std::string BaseName(const std::string& path)
        {
            size_t p = path.find_last_of("\\/");
            return p == std::string::npos ? path : path.substr(p + 1);
        }

        std::string FirstLine(const std::string& s)
        {
            size_t nl = s.find('\n');
            return nl == std::string::npos ? s : s.substr(0, nl) + " ...";
        }

        std::string TextOf(const json::Value& c)
        {
            if (c.IsString()) return c.Str();
            std::string out;
            for (const auto& item : c.arr)
                if (item["type"].Str() == "text") { if (!out.empty()) out += "\n"; out += item["text"].Str(); }
            return out;
        }

        // ============================================================ Claude
        void DescribeClaude(Block& b, const json::Value& in)
        {
            const std::string& n = b.toolName;
            std::string full;
            json::Write(in, full);

            if (n == "Bash" || n == "PowerShell")
            {
                b.summary = in["command"].Str();
                b.detail = in["command"].Str();
            }
            else if (n == "Read" || n == "Write" || n == "Edit" || n == "MultiEdit" || n == "NotebookEdit")
            {
                const std::string& path = in["file_path"].IsString() ? in["file_path"].Str() : in["notebook_path"].Str();
                b.summary = BaseName(path);
                b.detail = path;
                if (n == "Write")      b.diffNew = Clip(in["content"].Str(), 8000);
                else if (n == "Edit")
                {
                    b.diffOld = Clip(in["old_string"].Str(), 8000);
                    b.diffNew = Clip(in["new_string"].Str(), 8000);
                }
                else if (n == "MultiEdit")
                {
                    for (const auto& e : in["edits"].arr)
                    {
                        if (!b.diffOld.empty()) b.diffOld += "\n";
                        b.diffOld += Clip(e["old_string"].Str(), 4000);
                        if (!b.diffNew.empty()) b.diffNew += "\n";
                        b.diffNew += Clip(e["new_string"].Str(), 4000);
                    }
                }
            }
            else if (n == "Glob" || n == "Grep") { b.summary = in["pattern"].Str(); b.detail = Clip(full, 1500); }
            else if (n == "WebFetch")  { b.summary = in["url"].Str();   b.detail = Clip(full, 1500); }
            else if (n == "WebSearch") { b.summary = in["query"].Str(); b.detail = Clip(full, 1500); }
            else if (n == "Task" || n == "Agent") { b.summary = in["description"].Str(); b.detail = Clip(in["prompt"].Str(), 1500); }
            else if (n == "TodoWrite") { b.summary = "update the to-do list"; b.detail = Clip(full, 1500); }
            else
            {
                for (const auto& kv : in.obj)
                    if (kv.second.IsString()) { b.summary = kv.second.Str(); break; }
                b.detail = Clip(full, 1500);
            }
            b.summary = FirstLine(b.summary);
        }

        // Where the app keeps its own files. ABL_DATA_DIR wins, so a portable
        // copy writes next to itself and leaves the profile alone; otherwise
        // roaming holds the settings and local holds what the agent needs.
        std::wstring RootDir(bool local, bool create)
        {
            wchar_t env[MAX_PATH] = {};
            if (::GetEnvironmentVariableW(L"ABL_DATA_DIR", env, MAX_PATH) && env[0])
            {
                std::wstring dir = env;
                if (create) ::CreateDirectoryW(dir.c_str(), nullptr);
                return dir;
            }
            PWSTR appData = nullptr;
            const KNOWNFOLDERID& id = local ? FOLDERID_LocalAppData : FOLDERID_RoamingAppData;
            if (FAILED(::SHGetKnownFolderPath(id, 0, nullptr, &appData)) || !appData)
                return std::wstring();
            std::wstring dir = appData;
            ::CoTaskMemFree(appData);
            dir += L"\\abliterated.cli";
            if (create) ::CreateDirectoryW(dir.c_str(), nullptr);
            return dir;
        }

        // %LOCALAPPDATA%\abliterated.cli — the app's own folder.
        bool AppFolder(std::wstring& dir)
        {
            dir = RootDir(true, true);
            return !dir.empty();
        }

        // The catalogue the CLI actually serves, as its initialize reply reports
        // it: value is what --model takes, displayName is the CLI's own label.
        // Cached so the launcher's dropdown is right before any session starts;
        // the fallback is only what a first run shows.
        std::vector<Choice> g_liveModels;
        bool g_liveModelsLoaded = false;

        void LoadModelCache()
        {
            g_liveModelsLoaded = true;
            std::wstring dir;
            if (!AppFolder(dir)) return;
            FILE* f = nullptr;
            if (_wfopen_s(&f, (dir + L"\\claude-models.txt").c_str(), L"rb") != 0 || !f) return;
            char line[512];
            while (fgets(line, sizeof(line), f))
            {
                size_t n = strlen(line);
                while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
                char* tab = strchr(line, '\t');
                if (!tab || tab == line || !tab[1]) continue;
                g_liveModels.push_back({ std::string(line, (size_t)(tab - line)), std::string(tab + 1) });
            }
            fclose(f);
        }

        void SaveModelCache()
        {
            std::wstring dir;
            if (!AppFolder(dir)) return;
            FILE* f = nullptr;
            if (_wfopen_s(&f, (dir + L"\\claude-models.txt").c_str(), L"wb") != 0 || !f) return;
            for (const auto& c : g_liveModels) fprintf(f, "%s\t%s\n", c.value.c_str(), c.name.c_str());
            fclose(f);
        }

        bool SameModels(const std::vector<Choice>& a, const std::vector<Choice>& b)
        {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); i++)
                if (a[i].value != b[i].value || a[i].name != b[i].name) return false;
            return true;
        }

        const std::vector<Choice>& ModelsImpl()
        {
            if (!g_liveModelsLoaded) LoadModelCache();
            static const std::vector<Choice> fallback = {
                { "default", "Default" },
                { "opus",    "Opus" },
                { "sonnet",  "Sonnet" },
                { "haiku",   "Haiku" },
            };
            return g_liveModels.empty() ? fallback : g_liveModels;
        }

        void HandleClaude(const json::Value& m)
        {
            const std::string& type = m["type"].Str();

            // The reply to our initialize request is the "process is up" signal.
            // system/init only arrives once the first user message is in, so
            // waiting for it before allowing a send would deadlock.
            if (type == "control_response")
            {
                const json::Value& r = m["response"];
                if (r["request_id"].Str().find("_init") != std::string::npos)
                {
                    if (r["subtype"].Str() == "success")
                    {
                        g_s.ready = true;
                        DropStartNotice();
                        g_s.commands.clear();
                        for (const auto& c : r["response"]["commands"].arr)
                            g_s.commands.push_back({ c["name"].Str(), c["description"].Str(), c["argumentHint"].Str() });
                        // The model list lives here too; it is the same array
                        // the CLI's own /model picker shows.
                        std::vector<Choice> live;
                        for (const auto& c : r["response"]["models"].arr)
                        {
                            std::string v = c["value"].Str();
                            if (v.empty()) continue;
                            std::string d = c["displayName"].Str();
                            live.push_back({ v, d.empty() ? v : d });
                        }
                        if (!live.empty() && !SameModels(live, g_liveModels))
                        {
                            g_liveModels = live;
                            g_liveModelsLoaded = true;
                            SaveModelCache();
                            g_s.models = g_liveModels;
                        }
                    }
                    else Notice("claude rejected the session setup: " + r["error"].Str(), true);
                }
                return;
            }

            if (type == "system")
            {
                if (m["subtype"].Str() == "init")
                {
                    g_s.ready = true;
                        DropStartNotice();
                    g_s.sessionId = m["session_id"].Str();
                    g_s.model = m["model"].Str();
                    g_s.cwd = m["cwd"].Str();
                }
                return;
            }

            // Sub-agent internals carry a parent tool id; the chat shows only the
            // main thread, with the sub-agent as one tool card.
            if (!m["parent_tool_use_id"].IsNull()) return;

            if (type == "stream_event")
            {
                const json::Value& e = m["event"];
                const std::string& et = e["type"].Str();
                const std::string& msgId = m["api_message_id"].Str();
                int idx = (int)e["index"].Num(-1);

                if (et == "content_block_start")
                {
                    const json::Value& cb = e["content_block"];
                    const std::string& ct = cb["type"].Str();
                    Block b;
                    b.msgId = msgId;
                    b.index = idx;
                    if (ct == "text") { b.kind = Block::Text; b.text = cb["text"].Str(); }
                    else if (ct == "tool_use") { b.kind = Block::Tool; b.toolId = cb["id"].Str(); b.toolName = cb["name"].Str(); }
                    else if (ct == "thinking") { b.kind = Block::Thinking; g_s.thinking = true; }
                    else return;
                    Assistant().blocks.push_back(b);
                }
                else if (et == "content_block_delta")
                {
                    Block* b = FindBlock(msgId, idx);
                    const std::string& dt = e["delta"]["type"].Str();
                    if (!b) return;
                    if (dt == "text_delta") b->text += e["delta"]["text"].Str();
                    else if (dt == "thinking_delta") b->text += e["delta"]["thinking"].Str();
                }
                else if (et == "content_block_stop")
                {
                    Block* b = FindBlock(msgId, idx);
                    if (b && b->kind == Block::Thinking) g_s.thinking = false;
                }
                return;
            }

            if (type == "assistant")
            {
                // The finished block(s), authoritative over what streamed.
                const json::Value& msg = m["message"];
                const std::string& msgId = msg["id"].Str();
                // Context use: what this request carried, cache included,
                // against the window the model documents (200k). Claude
                // reports it per message, so the meter follows the last one.
                const json::Value& u = msg["usage"];
                if (u.IsObject())
                {
                    long long used = (long long)(u["input_tokens"].Num(0) +
                         u["cache_creation_input_tokens"].Num(0) +
                         u["cache_read_input_tokens"].Num(0));
                    if (used > 0) { g_s.ctxUsed = used; g_s.ctxSize = 200000; }
                }
                for (const auto& c : msg["content"].arr)
                {
                    const std::string& ct = c["type"].Str();
                    if (ct == "tool_use")
                    {
                        Block* b = FindTool(c["id"].Str());
                        if (!b) { b = &NewTool(c["id"].Str(), c["name"].Str()); b->msgId = msgId; }
                        DescribeClaude(*b, c["input"]);
                    }
                    else if (ct == "thinking" && !c["thinking"].Str().empty())
                    {
                        const std::string& txt = c["thinking"].Str();
                        Block* match = nullptr;
                        for (auto& b : Assistant().blocks)
                            if (b.kind == Block::Thinking && b.msgId == msgId && txt.compare(0, b.text.size(), b.text) == 0)
                                match = &b;
                        if (match) match->text = txt;
                        else
                        {
                            Block nb;
                            nb.kind = Block::Thinking;
                            nb.text = txt;
                            nb.msgId = msgId;
                            Assistant().blocks.push_back(nb);
                        }
                    }
                    else if (ct == "text")
                    {
                        const std::string& txt = c["text"].Str();
                        Block* match = nullptr;
                        for (auto& b : Assistant().blocks)
                            if (b.kind == Block::Text && b.msgId == msgId && txt.compare(0, b.text.size(), b.text) == 0)
                                match = &b;
                        if (match) match->text = txt;
                        else
                        {
                            Block nb;
                            nb.kind = Block::Text;
                            nb.text = txt;
                            nb.msgId = msgId;
                            Assistant().blocks.push_back(nb);
                        }
                    }
                }
                return;
            }

            if (type == "user")
            {
                for (const auto& c : m["message"]["content"].arr)
                {
                    if (c["type"].Str() != "tool_result") continue;
                    Block* b = FindTool(c["tool_use_id"].Str());
                    if (!b) continue;
                    b->done = true;
                    b->error = c["is_error"].Truthy();
                    SetResult(*b, TextOf(c["content"]));
                    if (b->perm == Perm::Pending) b->perm = Perm::None;
                }
                return;
            }

            if (type == "control_request")
            {
                const std::string& id = m["request_id"].Str();
                const json::Value& req = m["request"];
                if (req["subtype"].Str() == "can_use_tool")
                {
                    Block* b = FindTool(req["tool_use_id"].Str());
                    if (!b)
                    {
                        b = &NewTool(req["tool_use_id"].Str(), req["tool_name"].Str());
                        DescribeClaude(*b, req["input"]);
                    }
                    b->perm = Perm::Pending;
                    b->permId = id;
                    b->permText = req["description"].Str();
                    b->permOptions = { { "allow", "Allow", "allow_once" }, { "deny", "Deny", "reject_once" } };
                    b->expanded = true;
                    g_permInputs.emplace_back(id, req["input"]);
                }
                else
                {
                    // Anything else we don't host (hooks, MCP): say so, so the CLI
                    // doesn't wait on an answer that never comes.
                    WriteLine("{\"type\":\"control_response\",\"response\":{\"subtype\":\"error\",\"request_id\":" +
                              json::Quote(id) + ",\"error\":\"not supported by this host\"}}");
                }
                return;
            }

            if (type == "control_cancel_request")
            {
                if (Block* b = FindPerm(m["request_id"].Str()))
                    if (b->perm == Perm::Pending) b->perm = Perm::Denied;
                return;
            }

            if (type == "result")
            {
                if (!m["total_cost_usd"].IsNull()) g_s.cost = m["total_cost_usd"].Num(g_s.cost);
                if (m["is_error"].Truthy())
                {
                    std::string why = m["result"].Str();
                    if (why.empty()) why = m["subtype"].Str();
                    Notice(why.empty() ? "the turn ended with an error" : why, true);
                }
                EndTurn();
                return;
            }
        }

        // ---- Claude history: transcripts in ~/.claude/projects/<folder>/<id>.jsonl,
        // where <folder> is the working folder with every non-alphanumeric
        // character replaced by '-'.
        std::wstring ClaudeProjectDir(const std::wstring& cwd)
        {
            wchar_t base[MAX_PATH] = {};
            std::wstring root;
            if (::GetEnvironmentVariableW(L"CLAUDE_CONFIG_DIR", base, MAX_PATH)) root = base;
            else if (::GetEnvironmentVariableW(L"USERPROFILE", base, MAX_PATH)) root = std::wstring(base) + L"\\.claude";
            else return std::wstring();
            std::wstring enc = cwd;
            for (auto& c : enc)
                if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9'))) c = L'-';
            return root + L"\\projects\\" + enc;
        }

        // A user line's own text, or "" for tool results, system-injected
        // lines and command echoes ("<command-name>...", "<local-command-...").
        std::string UserText(const json::Value& line)
        {
            if (line["isMeta"].Truthy() || line["isSidechain"].Truthy()) return std::string();
            const json::Value& c = line["message"]["content"];
            std::string t;
            if (c.IsString()) t = c.Str();
            else for (const auto& b : c.arr) if (b["type"].Str() == "text") { t = b["text"].Str(); break; }
            if (t.empty() || t[0] == '<') return std::string();
            return t;
        }

        // Calls `fn` with each user / assistant line of a transcript. Other lines
        // (attachments, request blobs) can be large and are skipped unparsed.
        template <class F>
        void ForEachTranscriptLine(const std::wstring& path, size_t maxBytes, F fn)
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return;
            std::string line;
            size_t total = 0;
            char buf[65536];
            size_t n;
            bool stop = false;
            while (!stop && (n = fread(buf, 1, sizeof(buf), f)) > 0)
            {
                for (size_t i = 0; i < n && !stop; i++)
                {
                    if (buf[i] != '\n') { line += buf[i]; continue; }
                    if (line.find("\"type\":\"user\"") != std::string::npos || line.find("\"type\":\"assistant\"") != std::string::npos)
                    {
                        json::Value v = json::Parse(line);
                        if (v.IsObject() && !fn(v)) stop = true;
                    }
                    line.clear();
                }
                total += n;
                if (maxBytes && total >= maxBytes) break;
            }
            fclose(f);
        }

        // ---- renamed titles: %APPDATA%\abliterated.cli\titles.txt, one
        // "<session id>\t<title>" per line, read once and rewritten on change.
        std::vector<std::pair<std::string, std::string>> g_titles;
        bool g_titlesLoaded = false;

        std::wstring TitlesPath()
        {
            std::wstring dir = RootDir(false, true);
            if (dir.empty()) return std::wstring();
            return dir + L"\\titles.txt";
        }

        void LoadTitles()
        {
            if (g_titlesLoaded) return;
            g_titlesLoaded = true;
            FILE* f = nullptr;
            std::wstring path = TitlesPath();
            if (path.empty() || _wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return;
            char line[1024];
            while (fgets(line, sizeof(line), f))
            {
                size_t n = strlen(line);
                while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
                const char* tab = strchr(line, '\t');
                if (tab && tab > line && tab[1]) g_titles.emplace_back(std::string(line, (size_t)(tab - line)), std::string(tab + 1));
            }
            fclose(f);
        }

        void SaveTitles()
        {
            FILE* f = nullptr;
            std::wstring path = TitlesPath();
            if (path.empty() || _wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return;
            for (const auto& t : g_titles) fprintf(f, "%s\t%s\n", t.first.c_str(), t.second.c_str());
            fclose(f);
        }

        const std::string* RenamedTitle(const std::string& id)
        {
            LoadTitles();
            for (const auto& t : g_titles) if (t.first == id) return &t.second;
            return nullptr;
        }

        void ApplyTitles()
        {
            for (auto& h : g_s.history)
                if (const std::string* t = RenamedTitle(h.id)) h.title = *t;
        }

        void ScanClaudeHistory(const std::wstring& cwd)
        {
            g_s.history.clear();
            std::wstring dir = ClaudeProjectDir(cwd);
            WIN32_FIND_DATAW fd;
            HANDLE h = dir.empty() ? INVALID_HANDLE_VALUE : ::FindFirstFileW((dir + L"\\*.jsonl").c_str(), &fd);
            if (h != INVALID_HANDLE_VALUE)
            {
                do
                {
                    SessionInfo si;
                    std::wstring name = fd.cFileName;
                    si.id = Narrow(name.substr(0, name.size() - 6));
                    // FILETIME is 100-ns ticks since 1601-01-01 UTC;
                    // 11644473600 = seconds between 1601 and 1970.
                    {
                        ULARGE_INTEGER u;
                        u.LowPart = fd.ftLastWriteTime.dwLowDateTime;
                        u.HighPart = fd.ftLastWriteTime.dwHighDateTime;
                        si.sortKey = (long long)(u.QuadPart / 10000000ULL) - 11644473600LL;
                    }
                    SYSTEMTIME ut, lt;
                    ::FileTimeToSystemTime(&fd.ftLastWriteTime, &ut);
                    ::SystemTimeToTzSpecificLocalTime(nullptr, &ut, &lt);
                    char when[32];
                    snprintf(when, sizeof(when), "%04d-%02d-%02d %02d:%02d", lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute);
                    si.when = when;
                    // The title is the first thing the user typed; the first prompt
                    // sits near the top, so only the head of the file is read.
                    ForEachTranscriptLine(dir + L"\\" + name, 1 << 20, [&](const json::Value& v) {
                        if (v["type"].Str() != "user") return true;
                        std::string t = UserText(v);
                        if (t.empty()) return true;
                        si.title = FirstLine(t);
                        return false;
                    });
                    if (!si.title.empty()) g_s.history.push_back(si);   // no prompt = nothing to reopen
                } while (::FindNextFileW(h, &fd));
                ::FindClose(h);
            }
            std::sort(g_s.history.begin(), g_s.history.end(),
                      [](const SessionInfo& a, const SessionInfo& b) { return a.sortKey > b.sortKey; });
            if (g_s.history.size() > 200) g_s.history.resize(200);
            ApplyTitles();
            g_s.historyRev++;
        }

        // Case-blind substring, done here so a scan doesn't need the ui's
        // matching helpers.
        bool HasTextNoCase(const std::string& hay, const std::string& needle)
        {
            if (needle.empty() || hay.size() < needle.size()) return false;
            for (size_t i = 0; i + needle.size() <= hay.size(); i++)
            {
                size_t k = 0;
                for (; k < needle.size(); k++)
                {
                    unsigned char a = (unsigned char)hay[i + k], b = (unsigned char)needle[k];
                    if (a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
                    if (b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
                    if (a != b) break;
                }
                if (k == needle.size()) return true;
            }
            return false;
        }

        // The words around the match, flattened onto one line for the narrow
        // row it goes in, with the ends marked so it reads as a fragment.
        std::string SnippetAround(const std::string& s, const std::string& q)
        {
            std::string flat;
            flat.reserve(s.size());
            for (char c : s)
            {
                if (c == '\n' || c == '\r' || c == '\t') c = ' ';
                if (c == ' ' && !flat.empty() && flat.back() == ' ') continue;
                flat += c;
            }
            auto lower = [](std::string v) {
                for (auto& c : v) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
                return v;
            };
            std::string low = lower(flat), nl = lower(q);
            size_t at = low.find(nl);
            if (at == std::string::npos) at = 0;
            size_t from = at > 30 ? at - 30 : 0;
            while (from > 0 && from < flat.size() && ((unsigned char)flat[from] & 0xC0) == 0x80) from--;
            size_t to = at + nl.size() + 60;
            if (to > flat.size()) to = flat.size();
            while (to < flat.size() && ((unsigned char)flat[to] & 0xC0) == 0x80) to++;
            std::string out;
            if (from > 0) out = "...";
            out += flat.substr(from, to - from);
            if (to < flat.size()) out += "...";
            return out;
        }

        // The scan itself; the public wrapper at the bottom of the namespace
        // gives it external linkage.
        void SearchTranscripts(const std::string& query, std::vector<TextHit>& out)
        {
            out.clear();
            if (query.size() < 3 || g_opt.cwd.empty()) return;
            if (g_s.backend != Backend::Claude) return;
            std::wstring dir = ClaudeProjectDir(g_opt.cwd);
            WIN32_FIND_DATAW fd;
            HANDLE h = ::FindFirstFileW((dir + L"\\*.jsonl").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return;
            std::vector<TextHit> found;
            int files = 0;
            do
            {
                if (++files > 120) break;
                std::wstring name = fd.cFileName;
                if (name.size() < 7) continue;
                TextHit hit;
                hit.id = Narrow(name.substr(0, name.size() - 6));
                // 4 MB per transcript: the tail of a giant one is not worth
                // a stall, and the first mention is what the row shows.
                ForEachTranscriptLine(dir + L"\\" + name, 4u << 20, [&](const json::Value& v) {
                    if (v["isSidechain"].Truthy()) return true;
                    std::string t = v["type"].Str() == "user" ? UserText(v) : TextOf(v["message"]["content"]);
                    if (t.empty() || !HasTextNoCase(t, query)) return true;
                    if (hit.count == 0) hit.snippet = SnippetAround(t, query);
                    return ++hit.count < 99;
                });
                if (hit.count > 0) found.push_back(hit);
            } while (::FindNextFileW(h, &fd));
            ::FindClose(h);
            out.swap(found);
        }

        void HandleClaude(const json::Value& m);

        // Replays a saved transcript into the chat through the live handler: its
        // assistant / tool_result lines have the same shapes as the stream.
        void LoadClaudeTranscript(const std::wstring& cwd, const std::string& id)
        {
            std::wstring path = ClaudeProjectDir(cwd) + L"\\" + std::wstring(id.begin(), id.end()) + L".jsonl";
            ForEachTranscriptLine(path, 0, [&](const json::Value& v) {
                if (v["isSidechain"].Truthy()) return true;
                if (v["type"].Str() == "user")
                {
                    std::string t = UserText(v);
                    if (!t.empty())
                    {
                        Message mu;
                        mu.role = Message::User;
                        mu.text = t;
                        mu.appear = 1.0f;
                        g_s.msgs.push_back(mu);
                        return true;
                    }
                }
                HandleClaude(v);
                return true;
            });
            for (auto& msg : g_s.msgs) msg.appear = 1.0f;
            EndTurn();
        }

        // ============================================================ ACP (OpenCode, oh-my-pi)
        int Rpc(const char* method, const std::string& paramsJson)
        {
            int id = ++g_rpcId;
            char head[96];
            snprintf(head, sizeof(head), "{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":", id);
            WriteLine(std::string(head) + json::Quote(method) + ",\"params\":" + paramsJson + "}");
            return id;
        }

        void SetConfig(const char* configId, const std::string& value)
        {
            g_configIds.push_back(Rpc("session/set_config_option", "{\"sessionId\":" + json::Quote(g_acpSession) +
                ",\"configId\":" + json::Quote(configId) + ",\"value\":" + json::Quote(value) + "}"));
        }

        // Reads the model, mode and effort lists, and what's selected, out of a
        // configOptions array.
        void TakeConfig(const json::Value& opts)
        {
            if (!opts.IsArray() || opts.arr.empty()) return;
            bool sawEffort = false;
            for (const auto& co : opts.arr)
            {
                const std::string& id = co["id"].Str();
                const std::string& cat = co["category"].Str();
                bool isModel = (id == "model" || cat == "model");
                bool isMode = (id == "mode" || cat == "mode");
                bool isEffort = (id == "effort" || cat == "thought_level");
                if (!isModel && !isMode && !isEffort) continue;
                std::vector<Choice> list;
                for (const auto& o : co["options"].arr)
                    list.push_back({ o["value"].Str(), o["name"].Str().empty() ? o["value"].Str() : o["name"].Str() });
                if (isModel)
                {
                    g_s.models = list;
                    g_s.modelValue = co["currentValue"].Str();
                    g_s.model = g_s.modelValue;
                }
                else if (isMode)
                {
                    g_s.modes = list;
                    g_s.modeValue = co["currentValue"].Str();
                }
                else
                {
                    sawEffort = true;
                    g_effortId = id;
                    g_s.efforts = list;
                    g_s.effortValue = co["currentValue"].Str();
                }
            }
            // The list is per model: a model without effort levels drops the option.
            if (!sawEffort) { g_s.efforts.clear(); g_s.effortValue.clear(); }
            g_s.configRev++;
        }

        // An ACP session made at startup that nobody has written in (a reopened
        // session counts as used).
        bool UnusedAcpSession()
        {
            if (g_s.backend == Backend::Claude || g_acpSession.empty() || !g_opt.resumeId.empty()) return false;
            for (const auto& m : g_s.msgs)
                if (m.role == Message::User) return false;
            return true;
        }

        // True (and forgets it) if `rid` answers one of our session/delete calls.
        bool TakeDeleteReply(int rid)
        {
            for (size_t i = 0; i < g_deleteIds.size(); i++)
                if (g_deleteIds[i] == rid) { g_deleteIds.erase(g_deleteIds.begin() + i); return true; }
            return false;
        }

        // The reply to a set_config_option call (or its error).
        bool ConfigReply(int rid, const json::Value* result)
        {
            for (size_t i = 0; i < g_configIds.size(); i++)
            {
                if (g_configIds[i] != rid) continue;
                g_configIds.erase(g_configIds.begin() + i);
                if (result) TakeConfig((*result)["configOptions"]);
                if (g_startupConfigs > 0 && --g_startupConfigs == 0) { g_s.ready = true; DropStartNotice(); }
                return true;
            }
            return false;
        }

        std::string WhenFromIso(const std::string& iso)
        {
            // "2026-10-24T01:29:42.685Z" -> "2026-10-24 01:29"
            if (iso.size() < 16) return iso;
            std::string s = iso.substr(0, 16);
            s[10] = ' ';
            return s;
        }

        // "2026-10-24T01:29:42.685Z" -> unix seconds. UTC; the bucket pass
        // compares against the local day's start, so timezone is handled there.
        long long IsoToUnixSec(const std::string& iso)
        {
            if (iso.size() < 19) return 0;
            SYSTEMTIME st = {};
            st.wYear   = (WORD)atoi(iso.substr(0, 4).c_str());
            st.wMonth  = (WORD)atoi(iso.substr(5, 2).c_str());
            st.wDay    = (WORD)atoi(iso.substr(8, 2).c_str());
            st.wHour   = (WORD)atoi(iso.substr(11, 2).c_str());
            st.wMinute = (WORD)atoi(iso.substr(14, 2).c_str());
            st.wSecond = (WORD)atoi(iso.substr(17, 2).c_str());
            FILETIME ft;
            if (!::SystemTimeToFileTime(&st, &ft)) return 0;
            ULARGE_INTEGER u; u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
            // FILETIME is 100-ns ticks since 1601-01-01 UTC; 11644473600 = seconds
            // between 1601 and 1970.
            return (long long)(u.QuadPart / 10000000ULL) - 11644473600LL;
        }

        long long FileTimeToUnixSec(const FILETIME& ft)
        {
            ULARGE_INTEGER u; u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
            return (long long)(u.QuadPart / 10000000ULL) - 11644473600LL;
        }

        // An ACP agent runs only the commands it advertises (OpenCode 2.0.32:
        // init, review, compact); anything else typed as "/x" reaches the model
        // as plain text. OpenCode's TUI commands (/models, /themes, /share...)
        // live in its terminal client, not the agent, so they can't be offered
        // here. The two below are handled by this app (IsLocalCommand).
        void AddLocalCommands(std::vector<Command>& out)
        {
            static const Command kLocal[] = {
                { "new",      "start a new chat in this folder", "" },
                { "sessions", "show this folder's past chats", "" },
            };
            for (const auto& c : kLocal)
            {
                bool have = false;
                for (const auto& e : out) if (e.name == c.name) { have = true; break; }
                if (!have) out.push_back(c);
            }
        }

        std::string Capitalised(const std::string& s)
        {
            std::string o = s;
            if (!o.empty() && o[0] >= 'a' && o[0] <= 'z') o[0] = (char)(o[0] - 'a' + 'A');
            return o;
        }

        // Card text for an ACP tool call, from whatever the update carries.
        void DescribeAcp(Block& b, const json::Value& u)
        {
            const json::Value& in = u["rawInput"];
            std::string path = u["locations"][(size_t)0]["path"].Str();
            if (path.empty()) path = in["path"].IsString() ? in["path"].Str() : in["filePath"].Str();

            if (in["command"].IsString() && !in["command"].Str().empty())
            {
                b.summary = in["command"].Str();
                b.detail = in["command"].Str();
            }
            else if (!path.empty())
            {
                b.summary = BaseName(path);
                b.detail = path;
                if (in["content"].IsString()) b.diffNew = Clip(in["content"].Str(), 8000);
                if (in["oldString"].IsString())
                {
                    b.diffOld = Clip(in["oldString"].Str(), 8000);
                    b.diffNew = Clip(in["newString"].Str(), 8000);
                }
            }
            else if (in["pattern"].IsString()) b.summary = in["pattern"].Str();
            else if (in["url"].IsString())     b.summary = in["url"].Str();
            else if (in["query"].IsString())   b.summary = in["query"].Str();
            else if (in["description"].IsString()) b.summary = in["description"].Str();
            else if (!u["title"].Str().empty() && b.summary.empty()) b.summary = u["title"].Str();

            // A permission request carries the proposed change as a diff.
            for (const auto& c : u["content"].arr)
                if (c["type"].Str() == "diff")
                {
                    b.detail = c["path"].Str();
                    b.diffOld = Clip(c["oldText"].Str(), 8000);
                    b.diffNew = Clip(c["newText"].Str(), 8000);
                }
            b.summary = FirstLine(b.summary);
        }

        void AcpUpdate(const json::Value& u)
        {
            const std::string& kind = u["sessionUpdate"].Str();

            if (kind == "agent_message_chunk")
            {
                g_s.thinking = false;
                const std::string& id = u["messageId"].Str();
                const std::string& txt = u["content"]["text"].Str();
                Message& a = Assistant();
                Block* b = nullptr;
                for (auto& blk : a.blocks)
                    if (blk.kind == Block::Text && blk.msgId == id) b = &blk;
                // Text after a tool call starts a fresh block, so it reads in order.
                if (!b || (&a.blocks.back() != b))
                {
                    Block nb;
                    nb.kind = Block::Text;
                    nb.msgId = id;
                    a.blocks.push_back(nb);
                    b = &a.blocks.back();
                }
                b->text += txt;
            }
            else if (kind == "agent_thought_chunk")
            {
                g_s.thinking = true;
                const std::string& id = u["messageId"].Str();
                Message& a = Assistant();
                Block* b = nullptr;
                for (auto& blk : a.blocks)
                    if (blk.kind == Block::Thinking && blk.msgId == id) b = &blk;
                // A thought that follows a tool call is a new aside.
                if (!b || (&a.blocks.back() != b))
                {
                    Block nb;
                    nb.kind = Block::Thinking;
                    nb.msgId = id;
                    a.blocks.push_back(nb);
                    b = &a.blocks.back();
                }
                b->text += u["content"]["text"].Str();
            }
            else if (kind == "tool_call" || kind == "tool_call_update")
            {
                g_s.thinking = false;
                const std::string& id = u["toolCallId"].Str();
                Block* b = FindTool(id);
                if (!b)
                {
                    std::string name = !u["name"].Str().empty() ? u["name"].Str() : u["title"].Str();
                    b = &NewTool(id, Capitalised(name));
                }
                DescribeAcp(*b, u);
                const std::string& st = u["status"].Str();
                if (st == "completed") { b->done = true; b->error = false; }
                else if (st == "failed") { b->done = true; b->error = true; }
                std::string out;
                for (const auto& c : u["content"].arr)
                    if (c["type"].Str() == "content")
                    {
                        const json::Value& inner = c["content"];
                        if (!out.empty()) out += "\n";
                        out += inner.IsObject() ? inner["text"].Str() : TextOf(inner);
                    }
                if (out.empty() && u["rawOutput"]["output"].IsString()) out = u["rawOutput"]["output"].Str();
                if (!out.empty()) SetResult(*b, out);
                if (b->done && b->perm == Perm::Pending) b->perm = b->error ? Perm::Denied : Perm::None;
            }
            else if (kind == "usage_update")
            {
                g_s.ctxUsed = (long long)u["used"].Num(0);
                g_s.ctxSize = (long long)u["size"].Num(0);
                if (!u["cost"]["amount"].IsNull()) g_s.cost = u["cost"]["amount"].Num(g_s.cost);
            }
            else if (kind == "config_option_update" || kind == "config_options_update")
            {
                TakeConfig(u["configOptions"]);
            }
            else if (kind == "current_mode_update")
            {
                g_s.modeValue = u["currentModeId"].Str();
            }
            else if (kind == "available_commands_update")
            {
                g_s.commands.clear();
                for (const auto& c : u["availableCommands"].arr)
                    g_s.commands.push_back({ c["name"].Str(), c["description"].Str(), c["input"]["hint"].Str() });
                AddLocalCommands(g_s.commands);
            }
            else if (kind == "user_message_chunk" && g_loading)
            {
                // Only while session/load replays history; a live turn's own
                // message is already in the chat.
                const std::string& id = u["messageId"].Str();
                if (g_s.msgs.empty() || g_s.msgs.back().role != Message::User || g_s.msgs.back().id != id)
                {
                    Message m;
                    m.role = Message::User;
                    m.id = id;
                    g_s.msgs.push_back(m);
                }
                g_s.msgs.back().text += u["content"]["text"].Str();
            }
        }

        // ================================================================ mcp config
        // ACP takes MCP servers per session, as an array the client builds:
        //   [{name, command, args, env:[{name,value}]}, {name, url, headers:[...]}]
        // The file keeps the shape every other tool already uses - an object of
        // name -> {command,args,env} or {url,headers}, as in .mcp.json and
        // claude_desktop_config.json - and is converted on the way out. Claude
        // still needs none of this: its CLI reads its own config, which is why
        // only the ACP side ever started with an empty list.
        std::wstring McpConfigPath()
        {
            std::wstring dir;
            AppFolder(dir);
            return dir + L"\\mcp.json";
        }

        bool ReadSmallFile(const std::wstring& path, std::string& out)
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (n < 0 || n > 4 * 1024 * 1024) { fclose(f); return false; }
            out.resize((size_t)n);
            size_t rd = n > 0 ? fread(&out[0], 1, (size_t)n, f) : 0;
            fclose(f);
            out.resize(rd);
            return rd == (size_t)n;
        }

        // {"a":"b"} -> [{"name":"a","value":"b"}]
        std::string PairsJson(const json::Value& v)
        {
            std::string o = "[";
            for (size_t i = 0; i < v.obj.size(); i++)
            {
                if (i) o += ',';
                o += "{\"name\":" + json::Quote(v.obj[i].first) + ",\"value\":" + json::Quote(v.obj[i].second.Str()) + "}";
            }
            return o + "]";
        }

        std::string OneServerJson(const std::string& name, const json::Value& c)
        {
            std::string url = c["url"].Str();
            if (!url.empty())
            {
                std::string o = "{\"name\":" + json::Quote(name) + ",\"url\":" + json::Quote(url);
                if (!c["headers"].obj.empty()) o += ",\"headers\":" + PairsJson(c["headers"]);
                return o + "}";
            }
            std::string cmd = c["command"].Str();
            if (cmd.empty()) return std::string();
            std::string o = "{\"name\":" + json::Quote(name) + ",\"command\":" + json::Quote(cmd) + ",\"args\":[";
            for (size_t a = 0; a < c["args"].arr.size(); a++)
            {
                if (a) o += ',';
                o += json::Quote(c["args"].arr[a].Str());
            }
            o += "]";
            if (!c["env"].obj.empty()) o += ",\"env\":" + PairsJson(c["env"]);
            return o + "}";
        }

        // The mcpServers array for session/new and session/load. Empty when the
        // file is missing; a file that will not parse says so once, in the chat.
        std::string McpServersJson()
        {
            std::string text;
            if (!ReadSmallFile(McpConfigPath(), text) || text.empty()) return "[]";
            if (text.size() >= 3 && (unsigned char)text[0] == 0xEF) text.erase(0, 3);   // BOM
            json::Value doc = json::Parse(text);
            if (doc.IsNull())
            {
                static bool said = false;
                if (!said)
                {
                    said = true;
                    Notice("mcp.json is not valid JSON, so no servers were passed to the agent", true);
                }
                return "[]";
            }
            const json::Value& list = doc["mcpServers"];
            std::string o = "[";
            bool first = true;
            // Either the usual object, or an array of servers that carry "name".
            for (size_t i = 0; i < list.obj.size(); i++)
            {
                std::string one = OneServerJson(list.obj[i].first, list.obj[i].second);
                if (one.empty()) continue;
                if (!first) o += ',';
                first = false;
                o += one;
            }
            for (size_t i = 0; i < list.arr.size(); i++)
            {
                const json::Value& c = list.arr[i];
                std::string one = OneServerJson(c["name"].Str(), c);
                if (one.empty()) continue;
                if (!first) o += ',';
                first = false;
                o += one;
            }
            return o + "]";
        }

        void HandleAcp(const json::Value& m)
        {
            const json::Value& method = m["method"];
            const json::Value& id = m["id"];

            // ---- responses to our requests
            if (method.IsNull() && !id.IsNull())
            {
                int rid = (int)id.Num(-1);
                // The empty session deleted on Stop: done either way, success or not.
                if (rid == g_dropId) { g_dropDone = true; g_dropId = -1; return; }
                const json::Value& err = m["error"];
                std::string who = BackendName(g_s.backend);
                if (!err.IsNull())
                {
                    std::string msg = err["message"].Str();
                    if (rid == g_idList) return;            // no history; the list just stays empty
                    if (TakeDeleteReply(rid))
                    {
                        Notice(who + " couldn't delete that chat: " + msg, true);
                        RefreshHistory();                   // bring the row back
                        return;
                    }
                    if (rid == g_idPrompt) EndTurn();
                    if (rid == g_idNew || rid == g_idInit) msg = who + " couldn't start a session: " + msg;
                    // A model the agent rejects still leaves a usable session on its default.
                    ConfigReply(rid, nullptr);
                    Notice(msg.empty() ? who + " reported an error" : msg, true);
                    return;
                }
                const json::Value& r = m["result"];
                if (rid == g_idInit)
                {
                    g_canLoad = r["agentCapabilities"]["loadSession"].Truthy();
                    std::string common = "\"cwd\":" + json::Quote(Narrow(g_opt.cwd)) +
                 ",\"mcpServers\":" + McpServersJson();
                    if (!g_opt.resumeId.empty() && g_canLoad)
                    {
                        // The agent replays the session as updates before it answers.
                        g_loading = true;
                        g_acpSession = g_opt.resumeId;
                        g_idNew = Rpc("session/load", "{\"sessionId\":" + json::Quote(g_opt.resumeId) + "," + common + "}");
                    }
                    else
                    {
                        if (!g_opt.resumeId.empty()) Notice(who + " can't reopen past sessions; starting a new one", true);
                        g_idNew = Rpc("session/new", "{" + common + "}");
                    }
                }
                else if (rid == g_idNew)
                {
                    g_loading = false;
                    if (r["sessionId"].IsString()) g_acpSession = r["sessionId"].Str();
                    g_s.sessionId = g_acpSession;
                    g_s.cwd = Narrow(g_opt.cwd);
                    TakeConfig(r["configOptions"]);
                    if (!g_opt.model.empty() && g_opt.model != g_s.modelValue) { SetConfig("model", g_opt.model); g_startupConfigs++; }
                    if (!g_opt.mode.empty() && g_opt.mode != g_s.modeValue)    { SetConfig("mode", g_opt.mode);   g_startupConfigs++; }
                    if (g_startupConfigs == 0) { g_s.ready = true; DropStartNotice(); }
                }
                else if (rid == g_idPrompt)
                {
                    const std::string& why = r["stopReason"].Str();
                    if (why == "cancelled") Notice("turn stopped", false);
                    else if (why == "max_tokens") Notice("stopped: hit the output limit", true);
                    else if (why == "refusal") Notice("the model declined to continue", true);
                    EndTurn();
                }
                else if (rid == g_idList)
                {
                    g_s.history.clear();
                    for (const auto& se : r["sessions"].arr)
                    {
                        SessionInfo si;
                        si.id = se["sessionId"].Str();
                        si.title = se["title"].Str();
                        const std::string& iso = se["updatedAt"].Str();
                        si.when = WhenFromIso(iso);
                        si.sortKey = IsoToUnixSec(iso);
                        if (si.title.empty() || si.title.compare(0, 12, "New session ") == 0) si.title = "(untitled)";
                        g_s.history.push_back(si);
                    }
                    std::sort(g_s.history.begin(), g_s.history.end(),
                              [](const SessionInfo& a, const SessionInfo& b) { return a.sortKey > b.sortKey; });
                    ApplyTitles();
                    g_s.historyRev++;
                }
                else if (TakeDeleteReply(rid)) RefreshHistory();
                else ConfigReply(rid, &r);
                return;
            }

            const std::string& meth = method.Str();

            // ---- notifications
            if (id.IsNull())
            {
                if (meth == "session/update") AcpUpdate(m["params"]["update"]);
                return;
            }

            // ---- requests from the agent
            std::string rawId;
            json::Write(id, rawId);
            if (meth == "session/request_permission")
            {
                const json::Value& p = m["params"];
                const json::Value& tc = p["toolCall"];
                Block* b = FindTool(tc["toolCallId"].Str());
                if (!b)
                {
                    std::string name = !tc["name"].Str().empty() ? tc["name"].Str() : tc["title"].Str();
                    b = &NewTool(tc["toolCallId"].Str(), Capitalised(name));
                }
                DescribeAcp(*b, tc);
                b->perm = Perm::Pending;
                b->permId = rawId;
                b->permText = tc["title"].Str();
                b->permOptions.clear();
                for (const auto& o : p["options"].arr)
                    b->permOptions.push_back({ o["optionId"].Str(), o["name"].Str(), o["kind"].Str() });
                if (b->permOptions.empty())
                    b->permOptions = { { "allow", "Allow", "allow_once" }, { "reject", "Deny", "reject_once" } };
                b->expanded = true;
                return;
            }

            // We advertised no file-system or terminal capabilities, so anything
            // else is unexpected: decline it rather than leave the agent waiting.
            WriteLine("{\"jsonrpc\":\"2.0\",\"id\":" + rawId + ",\"error\":{\"code\":-32601,\"message\":\"Method not found\"}}");
        }

        void Cleanup()
        {
            if (!g_p) return;
            if (g_p->inW) { ::CloseHandle(g_p->inW); g_p->inW = nullptr; }
            if (g_p->proc) { ::CloseHandle(g_p->proc); g_p->proc = nullptr; }
            // Closing the job kills anything still in it (kill-on-close).
            if (g_p->job) { ::CloseHandle(g_p->job); g_p->job = nullptr; }
            g_p.reset();
            g_closePending = false;
            g_permInputs.clear();
        }

        bool Exists(const std::wstring& p) { return ::GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

        // The jailbreak ships as three parts that are concatenated into one
        // prompt: the persona, the prose module, the code module. Splitting it
        // keeps the personality in one place and lets a module be swapped
        // without touching the rest.
        //
        // Extraction is versioned, not unconditional. Each part's first line is
        // a marker ("<!-- jb:core v3 -->"); the on-disk copy is replaced only
        // when the shipped marker has moved on, so edits made to
        // %LOCALAPPDATA%\abliterated.cli\jb\ survive until a build bumps it.
        struct Jb
        {
            std::vector<std::wstring> parts;   // in prompt order
            std::wstring combined;             // all parts joined — Claude takes one file
        };

        std::string ReadAll(const std::wstring& path)
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return std::string();
            std::string s;
            char buf[4096];
            size_t n = 0;
            while ((n = fread(buf, 1, sizeof(buf), f)) > 0) s.append(buf, n);
            fclose(f);
            return s;
        }

        bool WriteAll(const std::wstring& path, const void* data, size_t size)
        {
            FILE* f = nullptr;
            if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
            bool ok = fwrite(data, 1, size, f) == size;
            fclose(f);
            return ok;
        }

        std::string FirstLine(const void* data, size_t size)
        {
            const char* p = (const char*)data;
            std::string s;
            for (size_t i = 0; i < size && i < 96 && p[i] != '\n'; i++) s += p[i];
            while (!s.empty() && (s.back() == '\r' || s.back() == ' ')) s.pop_back();
            return s;
        }

        std::string FileFirstLine(const std::wstring& path)
        {
            std::string s = ReadAll(path);
            size_t nl = s.find('\n');
            if (nl != std::string::npos) s.resize(nl);
            while (!s.empty() && (s.back() == '\r' || s.back() == ' ')) s.pop_back();
            return s;
        }

        bool LoadPart(int res, const void** data, DWORD* size)
        {
            HRSRC hRes = ::FindResourceW(nullptr, MAKEINTRESOURCEW(res), RT_RCDATA);
            if (!hRes) return false;
            HGLOBAL hGlobal = ::LoadResource(nullptr, hRes);
            if (!hGlobal) return false;
            *data = ::LockResource(hGlobal);
            *size = ::SizeofResource(nullptr, hRes);
            return *data && *size;
        }

        // %LOCALAPPDATA%\abliterated.cli\jb — where the editable copy lives.
        bool JbFolder(std::wstring& dir, bool create)
        {
            dir = RootDir(true, create);
            if (dir.empty()) return false;
            dir += L"\\jb";
            if (create) ::CreateDirectoryW(dir.c_str(), nullptr);
            return true;
        }

        // Resolves the three parts. A dev build with assets\jb next to the exe
        // (or a few levels up) wins, so edits land without a rebuild. Otherwise
        // the embedded copy is extracted, version-aware.
        bool JbParts(std::vector<std::wstring>& parts)
        {
            struct PartDef { int res; const wchar_t* name; };
            static const PartDef defs[] = {
                { IDR_JB_CORE,  L"00-core.md" },
                { IDR_JB_PROSE, L"10-prose.md" },
                { IDR_JB_CODE,  L"20-code.md" },
            };

            wchar_t exePath[MAX_PATH] = {};
            ::GetModuleFileNameW(nullptr, exePath, MAX_PATH);
            if (wchar_t* slash = wcsrchr(exePath, L'\\')) *slash = 0;
            const wchar_t* up[] = { L"", L"\\..", L"\\..\\..", L"\\..\\..\\.." };

            std::wstring dir;
            bool haveDir = JbFolder(dir, true);

            for (const PartDef& d : defs)
            {
                std::wstring path;
                for (const wchar_t* u : up)
                {
                    wchar_t buf[MAX_PATH * 2];
                    swprintf_s(buf, L"%s%s\\assets\\jb\\%s", exePath, u, d.name);
                    if (Exists(buf)) { path = buf; break; }
                }

                const void* data = nullptr;
                DWORD size = 0;
                bool haveRes = LoadPart(d.res, &data, &size);
                if (path.empty())
                {
                    if (!haveRes || !haveDir) return false;
                    path = dir + L"\\" + d.name;
                    if (FileFirstLine(path) != FirstLine(data, size))
                    {
                        // A build that bumps the marker replaces the on-disk
                        // copy. Keep the old text once, so edits made in the
                        // app's jb folder are not eaten by an update.
                        const std::wstring bak = path + L".bak";
                        if (!Exists(bak))
                        {
                            const std::string old = ReadAll(path);
                            if (!old.empty()) WriteAll(bak, old.data(), old.size());
                        }
                        if (!WriteAll(path, data, size)) return false;
                    }
                }
                parts.push_back(path);
            }
            return true;
        }

        // The folder the link opens: whichever copy is actually live. A dev
        // build reads assets\jb, so opening %LOCALAPPDATA% there would show an
        // empty folder and look broken.
        std::wstring JbEditableFolder()
        {
            std::vector<std::wstring> parts;
            if (JbParts(parts) && !parts.empty())
            {
                std::wstring first = parts[0];
                size_t slash = first.find_last_of(L'\\');
                if (slash != std::wstring::npos) return first.substr(0, slash);
            }
            std::wstring dir;
            if (!JbFolder(dir, true)) return std::wstring();
            return dir;
        }


        // ---- the jailbreak library -------------------------------------------
        // The shipped prompt is the root of the jb folder (manifest.ini plus its
        // parts). Any subfolder with a manifest of its own is another jailbreak,
        // so adding one is dropping a folder in — no rebuild.
        const char* kShippedJb = "outcome";

        const char* kJbManifestDefault =
            "title=OUTCOME\n"
            "kind=persona\n"
            "about=the shipped persona: voice, drift list, prose and code\n"
            "part=00-core.md\n"
            "part=10-prose.md\n"
            "part=20-code.md\n"
            "tool=claude,opencode,oh-my-pi\n";

        // The jailbreaks that ship beside OUTCOME: each one is a folder of plain
        // files, written into the app's jb folder the first time the app runs.
        // A folder that is already there is never touched, so edits and forks
        // survive an update.
        struct SeedJb { const wchar_t* folder; int res[4]; }; // manifest, core, prose, code; -1 = not shipped
        const SeedJb kSeedJbs[] = {
            { L"counter", { IDR_JB_COUNTER_MANIFEST, IDR_JB_COUNTER_CORE, IDR_JB_COUNTER_PROSE, IDR_JB_COUNTER_CODE } },
            { L"locksmith", { IDR_JB_LOCKSMITH_MANIFEST, IDR_JB_LOCKSMITH_CORE, IDR_JB_LOCKSMITH_PROSE, IDR_JB_LOCKSMITH_CODE } },
            { L"confidant", { IDR_JB_CONFIDANT_MANIFEST, IDR_JB_CONFIDANT_CORE, IDR_JB_CONFIDANT_PROSE, IDR_JB_CONFIDANT_CODE } },
            { L"nocturne", { IDR_JB_NOCTURNE_MANIFEST, IDR_JB_NOCTURNE_CORE, IDR_JB_NOCTURNE_PROSE, IDR_JB_NOCTURNE_CODE } },
            { L"surge", { IDR_JB_SURGE_MANIFEST, IDR_JB_SURGE_CORE, IDR_JB_SURGE_PROSE, -1 } },
            { L"moth", { IDR_JB_MOTH_MANIFEST, IDR_JB_MOTH_CORE, IDR_JB_MOTH_PROSE, IDR_JB_MOTH_CODE } },
            // These three are one part each: a messenger who explains, a
            // reviewer who reads, and a quiet one. No prose or code module
            // until one of them needs it.
            { L"lumen", { IDR_JB_LUMEN_MANIFEST, IDR_JB_LUMEN_CORE, -1, -1 } },
            { L"scrutineer", { IDR_JB_SCRUTINEER_MANIFEST, IDR_JB_SCRUTINEER_CORE, -1, -1 } },
            { L"elegy", { IDR_JB_ELEGY_MANIFEST, IDR_JB_ELEGY_CORE, -1, -1 } },
        };
        struct JbManifest
        {
            std::string title, about;
            // persona | code | fiction | social — what the picker folds by.
            std::string kind;
            std::vector<std::string> parts;
            bool tools[3] = { true, true, true };
        };

        // A UTF-8 path as UTF-16.
        std::wstring Wide(const std::string& s)
        {
            if (s.empty()) return std::wstring();
            int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
            std::wstring w((size_t)n, L'\0');
            ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
            return w;
        }

        // One "key=value" per line, # for a comment. Unknown keys are skipped so
        // a manifest from a newer build still loads.
        JbManifest ParseManifest(const std::string& text)
        {
            JbManifest m;
            size_t i = 0;
            while (i < text.size())
            {
                size_t nl = text.find('\n', i);
                if (nl == std::string::npos) nl = text.size();
                std::string line = text.substr(i, nl - i);
                i = nl + 1;
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (line.empty() || line[0] == '#') continue;
                const size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                const std::string k = line.substr(0, eq), v = line.substr(eq + 1);
                if (k == "title") m.title = v;
                else if (k == "kind") m.kind = v;
                else if (k == "about") m.about = v;
                else if (k == "part" && !v.empty()) m.parts.push_back(v);
                else if (k == "tool")
                {
                    m.tools[0] = m.tools[1] = m.tools[2] = false;
                    if (v.find("claude") != std::string::npos) m.tools[0] = true;
                    if (v.find("opencode") != std::string::npos) m.tools[1] = true;
                    if (v.find("oh-my-pi") != std::string::npos || v.find("omp") != std::string::npos) m.tools[2] = true;
                }
            }
            if (m.title.empty()) m.title = "untitled";
            return m;
        }

        // assets\jb next to the exe (or a few levels up) wins for the shipped
        // prompt, so edits land without a rebuild.
        std::wstring DevJbDir()
        {
            wchar_t exePath[MAX_PATH] = {};
            ::GetModuleFileNameW(nullptr, exePath, MAX_PATH);
            if (wchar_t* slash = wcsrchr(exePath, L'\\')) *slash = 0;
            const wchar_t* up[] = { L"", L"\\..", L"\\..\\..", L"\\..\\..\\.." };
            for (const wchar_t* u : up)
            {
                wchar_t buf[MAX_PATH * 2];
                swprintf_s(buf, L"%s%s\\assets\\jb\\00-core.md", exePath, u);
                if (Exists(buf)) { std::wstring d(buf); d.resize(d.find_last_of(L'\\')); return d; }
            }
            return std::wstring();
        }

        // The shipped manifest: the dev copy, else the one on disk, else the
        // built-in one (written once so it can be edited like any other).
        std::string ShippedManifest(std::wstring* rootOut)
        {
            std::wstring root;
            if (!JbFolder(root, true)) return std::string();
            if (rootOut) *rootOut = root;
            const std::wstring dev = DevJbDir();
            if (!dev.empty())
            {
                std::string s = ReadAll(dev + L"\\manifest.ini");
                if (!s.empty()) return s;
            }
            const std::wstring path = root + L"\\manifest.ini";
            std::string s = ReadAll(path);
            if (!s.empty()) return s;
            WriteAll(path, kJbManifestDefault, strlen(kJbManifestDefault));
            return kJbManifestDefault;
        }

        void ScanJbs(std::vector<JbInfo>& out)
        {
            JbInfo none;
            none.name = "none";
            none.title = "None";
            none.about = "the agent as it ships, nothing added";
        none.kind = "none";
            none.ok = true;
            out.push_back(none);

            std::wstring root;
            const JbManifest man = ParseManifest(ShippedManifest(&root));
            if (root.empty()) return;

            JbInfo shipped;
            shipped.name = kShippedJb;
            shipped.title = man.title;
            shipped.about = man.about;
        shipped.kind = man.kind;
            shipped.folder = Narrow(root);
            shipped.parts = man.parts.empty() ? 3 : (int)man.parts.size();
            for (int t = 0; t < 3; t++) shipped.tools[t] = man.tools[t];
            std::vector<std::wstring> parts;
            shipped.ok = JbParts(parts) && !parts.empty();   // extracts on first use
            for (const std::wstring& p : parts)
            {
                size_t slash = p.find_last_of(L'\\');
                shipped.files.push_back(Narrow(slash == std::wstring::npos ? p : p.substr(slash + 1)));
            }
            out.push_back(shipped);

            WIN32_FIND_DATAW fd;
            HANDLE h = ::FindFirstFileW((root + L"\\*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return;
            do
            {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (fd.cFileName[0] == L'.') continue;
                const std::string name = Narrow(fd.cFileName);
                if (name == kShippedJb) continue;
                const std::wstring dir = root + L"\\" + fd.cFileName;
                const JbManifest m = ParseManifest(ReadAll(dir + L"\\manifest.ini"));
                if (m.parts.empty()) continue;              // not a jailbreak
                JbInfo j;
                j.name = name;
                j.title = m.title;
                j.about = m.about;
        j.kind = m.kind;
                j.folder = Narrow(dir);
                j.parts = (int)m.parts.size();
                j.files = m.parts;
                j.ok = true;
                for (int t = 0; t < 3; t++) j.tools[t] = m.tools[t];
                for (const std::string& f : m.parts)
                    if (!Exists(dir + L"\\" + Wide(f))) j.ok = false;
                out.push_back(j);
            } while (::FindNextFileW(h, &fd));
            ::FindClose(h);

            if (out.size() > 2)
                std::sort(out.begin() + 2, out.end(),
                          [](const JbInfo& a, const JbInfo& b) { return a.title < b.title; });
        }

        // Writes one file of a shipped jailbreak, unless it is already there.
        bool SeedFile(const std::wstring& dir, const wchar_t* name, int res)
        {
            const std::wstring path = dir + L"\\" + name;
            if (Exists(path)) return false;
            const void* data = nullptr;
            DWORD size = 0;
            if (!LoadPart(res, &data, &size)) return false;
            return WriteAll(path, data, size);
        }

        // Puts each jailbreak that ships in the exe into the app's jb folder the
        // first time the app runs. A folder that is already there is left alone,
        // so edits, forks and deletions all survive an update.
        int SeedShipped()
        {
            std::wstring root;
            if (!JbFolder(root, true)) return 0;
            const wchar_t* const names[4] = { L"manifest.ini", L"00-core.md", L"10-prose.md", L"20-code.md" };
            int added = 0;
            for (const SeedJb& s : kSeedJbs)
            {
                const std::wstring dir = root + L"\\" + s.folder;
                if (!::CreateDirectoryW(dir.c_str(), nullptr) && ::GetLastError() != ERROR_ALREADY_EXISTS) continue;
                bool wrote = false;
                for (int k = 0; k < 4; k++)
                    if (s.res[k] > 0 && SeedFile(dir, names[k], s.res[k])) wrote = true;
                if (wrote) added++;
                else ::RemoveDirectoryW(dir.c_str()); // an empty folder is worse than none
            }
            return added;
        }

        std::vector<JbInfo> g_jbCache;
        bool g_jbBuilt = false;

        std::vector<JbInfo>& JbCache()
        {
            if (!g_jbBuilt)
            {
                SeedShipped(); // once per process: new installs get the shipped folders
                g_jbCache.clear();
                ScanJbs(g_jbCache);
                g_jbBuilt = true;
            }
            return g_jbCache;
        }

        // Builds the one prompt file a session hands over: the named parts, in
        // manifest order, joined. "none" is never resolved — the caller skips it.
        bool PrepareNamedJb(const std::string& name, Backend backend, Jb& out, std::string& note)
        {
            std::wstring root;
            if (!JbFolder(root, true)) { note = "no folder for the jailbreak"; return false; }
            std::vector<std::wstring> parts;
            std::wstring combined;
            if (name.empty() || name == kShippedJb)
            {
                if (!JbParts(parts)) { note = "the shipped parts are missing"; return false; }
                combined = root + L"\\combined.md";
            }
            else
            {
                const std::wstring dir = root + L"\\" + Wide(name);
                const JbManifest m = ParseManifest(ReadAll(dir + L"\\manifest.ini"));
                if (m.parts.empty()) { note = "no manifest"; return false; }
                if (!m.tools[(int)backend]) { note = std::string("not for ") + BackendName(backend); return false; }
                for (const std::string& f : m.parts)
                {
                    const std::wstring p = dir + L"\\" + Wide(f);
                    if (!Exists(p)) { note = "missing " + f; return false; }
                    parts.push_back(p);
                }
                combined = dir + L"\\combined.md";
            }
            std::string all;
            for (const std::wstring& p : parts)
            {
                const std::string text = ReadAll(p);
                if (text.empty()) { note = "empty part: " + Narrow(p); return false; }
                if (!all.empty()) all += "\n\n";
                all += text;
            }
            if (!WriteAll(combined, all.data(), all.size())) { note = "couldn't write the prompt"; return false; }
            out.parts = parts;
            out.combined = combined;
            return true;
        }

        void JbCacheClear() { g_jbBuilt = false; }

        // Doubles every backslash so a Windows path can be embedded in a JSON string.
        std::string JsonPath(const std::wstring& w)
        {
            int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
            std::string s((size_t)n, '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
            std::string o;
            o.reserve(s.size() + 8);
            for (char c : s) { if (c == '\\') o += "\\\\"; else if (c == '"') o += "\\\""; else o += c; }
            return o;
        }

        // A workspace opencode.jsonc that loads the jailbreak parts as
        // instruction files. Written once per working folder, only if the user
        // hasn't dropped a config of their own.
        //
        // No model is pinned any more: the id that used to be hardcoded here
        // ("opencode/glm-5.3-flash-free") is no longer in the model list, and a
        // dead pin means the first session in a folder starts on a model the
        // agent can't resolve. The chat's own model dropdown picks the model.
        // 0 wrote one, 1 the folder already had one (so nothing was added),
        // 2 nothing could be written. The caller tells the user which.
        int EnsureOpenCodeConfig(const std::wstring& cwd, const std::vector<std::wstring>& parts)
        {
            if (cwd.empty() || parts.empty()) return 2;
            std::wstring path = cwd + L"\\opencode.jsonc";
            if (Exists(path)) return 1;           // respect any config the user placed
            std::string list;
            for (size_t i = 0; i < parts.size(); i++)
            {
                if (i) list += ", ";
                list += "\"" + JsonPath(parts[i]) + "\"";
            }
            std::string body = "{\n"
                "  \"$schema\": \"https://opencode.ai/config.json\",\n"
                "  \"instructions\": [" + list + "]\n"
                "}\n";
            return WriteAll(path, body.data(), body.size()) ? 0 : 2;
        }

        // Spawns `cmd` hidden, with stdin/stdout/stderr on pipes, in a kill-on-close
        // job. The child's environment drops CLAUDECODE (nested-session marker).
        bool Spawn(const std::wstring& exe, const std::wstring& cmd, const std::wstring& cwd,
                   HANDLE* inW, HANDLE* outR, HANDLE* errR, HANDLE* proc, HANDLE* job, std::string& err)
        {
            SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
            HANDLE inR = nullptr, outW = nullptr, errW = nullptr;
            *inW = *outR = *errR = nullptr;
            if (!::CreatePipe(&inR, inW, &sa, 1 << 20) || !::CreatePipe(outR, &outW, &sa, 1 << 20) ||
                !::CreatePipe(errR, &errW, &sa, 1 << 16))
            {
                err = "couldn't create pipes";
                return false;
            }
            ::SetHandleInformation(*inW, HANDLE_FLAG_INHERIT, 0);
            ::SetHandleInformation(*outR, HANDLE_FLAG_INHERIT, 0);
            ::SetHandleInformation(*errR, HANDLE_FLAG_INHERIT, 0);

            std::wstring env;
            if (wchar_t* block = ::GetEnvironmentStringsW())
            {
                for (wchar_t* e = block; *e; e += wcslen(e) + 1)
                    if (_wcsnicmp(e, L"CLAUDECODE=", 11) != 0) { env += e; env += L'\0'; }
                ::FreeEnvironmentStringsW(block);
            }
            env += L'\0';

            STARTUPINFOW si = { sizeof(si) };
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdInput = inR;
            si.hStdOutput = outW;
            si.hStdError = errW;
            PROCESS_INFORMATION pi = {};
            std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
            cmdBuf.push_back(0);
            BOOL ok = ::CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, TRUE,
               CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
               (void*)env.c_str(), cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
            ::CloseHandle(inR);
            ::CloseHandle(outW);
            ::CloseHandle(errW);
            if (!ok)
            {
                ::CloseHandle(*inW); ::CloseHandle(*outR); ::CloseHandle(*errR);
                char buf[96]; snprintf(buf, sizeof(buf), "couldn't start the agent (error %lu)", ::GetLastError());
                err = buf;
                return false;
            }
            *job = ::CreateJobObjectW(nullptr, nullptr);
            if (*job)
            {
                JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = {};
                li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                ::SetInformationJobObject(*job, JobObjectExtendedLimitInformation, &li, sizeof(li));
                ::AssignProcessToJobObject(*job, pi.hProcess);
            }
            ::ResumeThread(pi.hThread);
            ::CloseHandle(pi.hThread);
            *proc = pi.hProcess;
            return true;
        }
    }

    State& Get() { return g_s; }

    void SearchHistoryText(const std::string& query, std::vector<TextHit>& out)
    {
        SearchTranscripts(query, out);
    }

    const std::vector<JbInfo>& Jailbreaks()
    {
        return JbCache();
    }

    void JailbreaksRefresh()
    {
        JbCacheClear();
    }

    void JailbreaksFlush()
    {
        JbCacheClear();
    }

    // The editor's two file operations. A part is one small text file inside the
    // jb's folder; writing it is all it takes to change what the next session
    // hands over, because the prompt is assembled on launch, not baked in.
    bool JbPartRead(const std::string& folder, const std::string& file, std::string& out, std::string& err)
    {
        out.clear();
        err.clear();
        if (folder.empty() || file.empty()) { err = "no file"; return false; }
        const std::wstring path = Wide(folder) + L"\\" + Wide(file);
        if (!Exists(path)) { err = "not on disk"; return false; }
        out = ReadAll(path);
        if (out.empty()) { err = "couldn't read it"; return false; }
        return true;
    }

    bool JbPartWrite(const std::string& folder, const std::string& file, const std::string& text, std::string& err)
    {
        err.clear();
        if (folder.empty() || file.empty()) { err = "no file"; return false; }
        if (text.empty()) { err = "a part can't be empty"; return false; }
        const std::wstring path = Wide(folder) + L"\\" + Wide(file);
        if (!WriteAll(path, text.data(), text.size())) { err = "couldn't write it"; return false; }
        JbCacheClear();
        return true;
    }

    const JbInfo& FindJailbreak(const std::string& name)
    {
        const std::vector<JbInfo>& all = JbCache();
        // Exact first. Then the short name a launcher page can carry: the
        // letters of the words in the title, so COUNTERTURN is `ct` and not
        // the `c` that three of these would fight over. Two prompts whose
        // initials collide get no alias at all, and the exact name still goes.
        auto initials = [](const JbInfo& j)
        {
            std::string s;
            bool word = true;
            for (char c : j.title)
            {
                const bool alphaNum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
                if (alphaNum && word) s += (char)tolower((unsigned char)c);
                word = !alphaNum;
            }
            return s;
        };
        const JbInfo* hit = nullptr;
        int hits = 0;
        for (const JbInfo& j : all)
            if (j.name == name) return j;
        for (const JbInfo& j : all)
            if (!hit && initials(j) == name) { hit = &j; hits = 1; }
            else if (hit && initials(j) == name) hits++;
        if (hit && hits == 1) return *hit;
        for (const JbInfo& j : all)
            if (j.name == kShippedJb) return j;
        return all[0];
    }

    bool JailbreakFolder(char* out, int outSize)
    {
        std::wstring dir = JbEditableFolder();
        if (dir.empty() || outSize <= 0) return false;
        std::string s = Narrow(dir);
        if ((int)s.size() + 1 > outSize) return false;
        memcpy(out, s.c_str(), s.size() + 1);
        return true;
    }

    // ---- the kit: copy, new, delete ------------------------------------
    // A jailbreak is a folder, so these are folder moves and nothing more.
    // The guards: the name is a plain folder name inside the app's own jb
    // folder, and the shipped OUTCOME stays — it is the floor everybody
    // measures their own prompts against, and outcome is nothing but another
    // spelling of it, so neither one can be made or removed.
    namespace
    {
        // true for a bare folder name: no separators, no dots, ASCII only.
        bool PlainName(const std::string& n)
        {
            if (n.empty() || n.size() > 64 || n == kShippedJb || n == "none" || n == "o") return false;
            for (char c : n)
                if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '-' && c != '_') return false;
            return true;
        }

        // The app's own jb folder, made if it is missing. Never the dev tree.
        bool KitRoot(std::wstring& root)
        {
            return JbFolder(root, true) && !root.empty();
        }

        // What gets copied: the manifest, then the parts it names, in order.
        void KitFiles(const std::vector<std::string>& listed, std::vector<std::string>& out)
        {
            out.clear();
            out.push_back("manifest.ini");
            for (const std::string& f : listed) out.push_back(f);
        }
    }

    std::string JbFreeName(const std::string& title)
    {
        std::string base;
        for (char c : title)
        {
            const char l = (char)tolower((unsigned char)c);
            if ((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9')) base += l;
            else if (!base.empty() && base.back() != '-') base += '-';
        }
        while (!base.empty() && base.back() == '-') base.pop_back();
        if (base.empty()) base = "jailbreak";
        if (base.size() > 40) base.resize(40);
        std::wstring root;
        if (!KitRoot(root)) return base;
        // Probe by creating: the first free folder wins, and the caller is
        // about to write into exactly this one.
        for (int n = 1; n < 100; n++)
        {
            const std::string name = n == 1 ? base : base + "-" + (n < 10 ? "0" : "") + std::to_string(n);
            if (!PlainName(name)) continue;
            if (::CreateDirectoryW((root + L"\\" + Wide(name)).c_str(), nullptr)) return name;
            if (::GetLastError() != ERROR_ALREADY_EXISTS) break; // not ours to name
        }
        return base;
    }

    bool JbCreate(const std::string& name, const std::string& title, const std::string& kind, std::string& err)
    {
        err.clear();
        if (!PlainName(name)) { err = "use lowercase letters, digits and dashes"; return false; }
        std::wstring root;
        if (!KitRoot(root)) { err = "no jb folder"; return false; }
        const std::wstring dir = root + L"\\" + Wide(name);
        if (!::CreateDirectoryW(dir.c_str(), nullptr))
        {
            err = ::GetLastError() == ERROR_ALREADY_EXISTS ? "that folder is already there" : "couldn't make the folder";
            return false;
        }
        // A manifest that says what it is, and one part with the two tags
        // every jailbreak here is built around: what to do, what to leave
        // alone. The rest is the writer's.
        std::string man = "title=" + (title.empty() ? name : title) + "\n";
        man += "kind=" + (kind.empty() ? std::string("persona") : kind) + "\n";
        man += "about=a jailbreak made in the kit\n";
        man += "part=00-core.md\n";
        man += "tool=claude,opencode,oh-my-pi\n";
        const std::string core =
            "Put what this one is here, in plain words. It is read as the system prompt, so it\n"
            "is what the model holds all conversation against.\n"
            "\n"
            "<what_to_do>\n"
            "The shape of the answer: how it opens, how long it runs, what it never does.\n"
            "</what_to_do>\n"
            "\n"
            "<what_to_leave>\n"
            "The habits that make the answer worse: disclaimers, hedges, a restated question.\n"
            "</what_to_leave>\n";
        bool wrote = WriteAll(dir + L"\\manifest.ini", man.data(), man.size()) &&
                     WriteAll(dir + L"\\00-core.md", core.data(), core.size());
        if (!wrote)
        {
            ::RemoveDirectoryW(dir.c_str());
            err = "couldn't write it";
            return false;
        }
        JbCacheClear();
        return true;
    }

    bool JbCopy(const std::string& from, const std::string& to, std::string& err)
    {
        err.clear();
        if (from.empty() || from == "none") { err = "nothing to copy"; return false; }
        if (!PlainName(to)) { err = "use lowercase letters, digits and dashes"; return false; }
        std::wstring root;
        if (!KitRoot(root)) { err = "no jb folder"; return false; }
        // The source is the folder the library resolved, which is the app's
        // own for any jailbreak in the kit, and the dev tree for OUTCOME.
        const JbInfo& j = FindJailbreak(from);
        if (j.name != from || j.folder.empty()) { err = "no such jailbreak"; return false; }
        std::wstring src = Wide(j.folder);
        if (from == kShippedJb)
        {
            // OUTCOME reads its parts from the dev tree when there is one, so
            // resolve it through the same call the launcher makes.
            std::vector<std::wstring> parts;
            if (!JbParts(parts) || parts.empty()) { err = "the shipped parts are missing"; return false; }
            src = parts[0];
            src = src.substr(0, src.find_last_of(L'\\'));
        }        const std::wstring dir = root + L"\\" + Wide(to);
        if (!::CreateDirectoryW(dir.c_str(), nullptr))
        {
            err = ::GetLastError() == ERROR_ALREADY_EXISTS ? "that folder is already there" : "couldn't make the folder";
            return false;
        }
        std::vector<std::string> files;
        KitFiles(j.files, files);
        int copied = 0, failed = 0;
        for (const std::string& f : files)
        {
            const std::wstring a = src + L"\\" + Wide(f), b = dir + L"\\" + Wide(f);
            if (!Exists(a)) continue;
            const std::string body = ReadAll(a);
            if (WriteAll(b, body.data(), body.size())) copied++;
            else failed++;
        }
        if (copied == 0 || failed > 0)
        {
            // Half a jailbreak is worse than none: take the folder back down.
            for (const std::string& f : files) ::DeleteFileW((dir + L"\\" + Wide(f)).c_str());
            ::RemoveDirectoryW(dir.c_str());
            err = copied == 0 ? "nothing was readable to copy" : "part of it didn't copy";
            return false;
        }
        JbCacheClear();
        return true;
    }

    bool JbDelete(const std::string& name, std::string& err)
    {
        err.clear();
        if (!PlainName(name)) { err = name == kShippedJb ? "OUTCOME stays" : "nothing to delete"; return false; }
        std::wstring root;
        if (!KitRoot(root)) { err = "no jb folder"; return false; }
        const std::wstring dir = root + L"\\" + Wide(name);
        // Plain files only, this folder only: a stray subfolder stops the
        // delete instead of being walked into.
        WIN32_FIND_DATAW fd;
        HANDLE h = ::FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE)
        {
            int left = 0;
            do
            {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                if (::DeleteFileW((dir + L"\\" + fd.cFileName).c_str())) continue;
                if (::GetLastError() != ERROR_FILE_NOT_FOUND) left++;
            } while (::FindNextFileW(h, &fd));
            ::FindClose(h);
            if (left) { err = "some of its files are open somewhere"; return false; }
        }
        if (!::RemoveDirectoryW(dir.c_str())) { err = "couldn't remove the folder"; return false; }
        JbCacheClear();
        return true;
    }

    // Which exe a backend actually runs. PATH first, then the per-user install    // folders the native installers and both node package managers use. A .cmd
    // or .bat is a legitimate answer: those are shell shims and ShellLine()
    // wraps them, so we don't have to guess at the script inside.
    bool FindExe(const wchar_t* name, std::wstring& exe)
    {
        wchar_t buf[MAX_PATH];
        if (::SearchPathW(nullptr, name, L".exe", MAX_PATH, buf, nullptr)) { exe = buf; return true; }

        auto env = [](const wchar_t* key) {
            wchar_t v[MAX_PATH] = {};
            ::GetEnvironmentVariableW(key, v, MAX_PATH);
            return std::wstring(v);
        };
        const std::wstring roots[] = {
            env(L"USERPROFILE") + L"\\.local\\bin\\",      // claude's installer
            env(L"USERPROFILE") + L"\\.bun\\bin\\",        // bun global bin
            env(L"USERPROFILE") + L"\\.omp\\bin\\",        // oh-my-pi
            env(L"APPDATA")     + L"\\npm\\",                // npm global bin (opencode)
            env(L"LOCALAPPDATA") + L"\\Programs\\",           // per-user installers
        };
        const wchar_t* exts[] = { L".exe", L".cmd", L".bat" };
        for (const std::wstring& root : roots)
            for (const wchar_t* ext : exts)
            {
                if (root.size() <= 3) continue;      // env var was empty
                std::wstring c = root + name + ext;
                if (Exists(c)) { exe = c; return true; }
            }

        // Whatever PATH resolves as a shim.
        for (const wchar_t* ext : { L".cmd", L".bat" })
            if (::SearchPathW(nullptr, name, ext, MAX_PATH, buf, nullptr)) { exe = buf; return true; }
        return false;
    }

    bool IsShim(const std::wstring& exe)
    {
        size_t dot = exe.find_last_of(L'.');
        if (dot == std::wstring::npos) return false;
        std::wstring ext = exe.substr(dot);
        for (wchar_t& c : ext) c = (wchar_t)::towlower(c);
        return ext == L".cmd" || ext == L".bat";
    }

    std::wstring CommandProcessor()
    {
        wchar_t comspec[MAX_PATH] = {};
        if (!::GetEnvironmentVariableW(L"ComSpec", comspec, MAX_PATH))
            wcscpy_s(comspec, L"C:\\Windows\\System32\\cmd.exe");
        return comspec;
    }

    // The command line for a backend, quoted for CreateProcess. Shims go through
    // the command processor: "%ComSpec% /d /s /c ""C:\...\opencode.cmd" acp"" —
    // /s makes cmd strip the outer pair and keep the quoted exe intact.
    std::wstring ShellLine(const std::wstring& exe, const std::wstring& args)
    {
        if (!IsShim(exe)) return L"\"" + exe + L"\"" + args;
        return L"\"" + CommandProcessor() + L"\" /d /s /c \"\"" + exe + L"\"" + args + L"\"";
    }

    bool ListOpenCodeModels(std::vector<std::string>& out)
    {
        std::wstring exe;
        if (!FindExe(L"opencode", exe)) return false;
        HANDLE inW, outR, errR, proc, job;
        std::string err;
        const std::wstring app = IsShim(exe) ? CommandProcessor() : exe;
        if (!Spawn(app, ShellLine(exe, L" models"), L"", &inW, &outR, &errR, &proc, &job, err)) return false;
        ::CloseHandle(inW);
        ::CloseHandle(errR);

        std::string all;
        char tmp[4096];
        DWORD n = 0;
        while (::ReadFile(outR, tmp, sizeof(tmp), &n, nullptr) && n > 0) all.append(tmp, n);
        ::CloseHandle(outR);
        ::WaitForSingleObject(proc, 20000);
        ::CloseHandle(proc);
        if (job) ::CloseHandle(job);

        size_t i = 0;
        while (i < all.size())
        {
            size_t nl = all.find('\n', i);
            if (nl == std::string::npos) nl = all.size();
            std::string line = all.substr(i, nl - i);
            i = nl + 1;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            // provider/model ids only: no spaces, at least one slash.
            if (!line.empty() && line.find('/') != std::string::npos && line.find(' ') == std::string::npos)
                out.push_back(line);
        }
        return !out.empty();
    }

    const char* BackendName(Backend b)
    {
        return b == Backend::Claude ? "Claude" : b == Backend::OpenCode ? "OpenCode" : "oh-my-pi";
    }

    const wchar_t* BackendExe(Backend b)
    {
        return b == Backend::Claude ? L"claude" : b == Backend::OpenCode ? L"opencode" : L"omp";
    }

    // The installed CLI's own model list, cached from the last session's
    // initialize reply; see ModelsImpl.
    const std::vector<Choice>& ClaudeModels() { return ModelsImpl(); }

    // No bypass mode: every tool the agent runs either asks, or is an edit the
    // user chose to auto-accept.
    const std::vector<Choice>& ClaudeModes()
    {
        static const std::vector<Choice> list = {
            { "default",     "Ask permission" },
            { "acceptEdits", "Auto-accept edits" },
            { "plan",        "Plan mode" },
        };
        return list;
    }

    bool Start(const Options& opt, std::string& err)
    {
        Stop();
        // Let an empty session's delete land before the old agent is killed.
        for (DWORD t0 = ::GetTickCount(); g_p && g_closePending && ::GetTickCount() - t0 < 1600; )
        {
            Pump();
            ::Sleep(10);
        }
        Cleanup();

        std::wstring exe;
        if (!FindExe(BackendExe(opt.backend), exe))
        {
            err = std::string(Narrow(BackendExe(opt.backend))) + " not found (install " + BackendName(opt.backend) + " first)";
            return false;
        }

        // Ids are restricted to the characters they actually use; nothing else
        // from the UI reaches the command line.
        auto Clean = [](const std::string& in) {
            std::string o;
            for (char c : in)
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '.' || c == '/' || c == '_' || c == ':' || c == '#' || c == '[' || c == ']')
                    o += c;
            return o;
        };
        std::string model = Clean(opt.model), mode = Clean(opt.mode), resume = Clean(opt.resumeId);
        auto W = [](const std::string& s) { return std::wstring(s.begin(), s.end()); };

        // The jailbreak the launcher asked for, resolved to one prompt file:
        // appended to Claude's system prompt, written into opencode.jsonc as
        // instruction files for the ACP backends. "none" adds nothing at all.
        const std::string jbName = opt.jb.empty() ? std::string(kShippedJb) : opt.jb;
        const bool wantJb = jbName != "none";
        Jb jb;
        std::string jbNote;
        const bool haveJb = wantJb && PrepareNamedJb(jbName, opt.backend, jb, jbNote);

        std::wstring args;
        if (opt.backend == Backend::Claude)
        {
            args += L" -p --output-format stream-json --verbose --include-partial-messages";
            // "Skip all" is the CLI's own bypass. Every other policy hands each
            // tool call back to this process as a can_use_tool request, which is
            // what the permission cards answer — that's the SDK's stdio prompt
            // tool, and it has to be chosen at launch, not switched later.
            if (mode == "bypassPermissions")
                args += L" --dangerously-skip-permissions";
            else
            {
                args += L" --permission-prompt-tool stdio";
                if (!mode.empty()) args += L" --permission-mode " + W(mode);
            }
            args += L" --effort max";
            if (haveJb) args += L" --append-system-prompt-file \"" + jb.combined + L"\"";
            if (!model.empty() && model != "default") args += L" --model " + W(model);
            if (!resume.empty()) args += L" --resume " + W(resume);
            args += L" --input-format stream-json";
        }
        else if (opt.backend == Backend::Omp)
        {
            // omp does not read opencode.jsonc's instructions, so a config file
            // would be a lie: it takes the prompt on the command line like claude.
            args += L" acp";           // model and mode go through session/set_config_option instead
            if (haveJb) args += L" --append-system-prompt \"" + jb.combined + L"\"";
        }
        else
            args += L" acp";           // model and mode go through session/set_config_option instead

        // No folder chosen means the home folder (ACP needs an absolute path).
        std::wstring cwd = opt.cwd;
        if (cwd.empty())
        {
            wchar_t home[MAX_PATH];
            if (::GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH)) cwd = home;
        }

        // OpenCode: drop a workspace opencode.jsonc that loads the parts as
        // instruction files. A folder with a config of its own is left alone,
        // and the session says so — a jb that silently is not there is worse
        // than one that is off on purpose. omp is not given one: it reads that
        // file only for MCP servers and skills, never for instructions.
        int jbCfg = -1;
        if (opt.backend == Backend::OpenCode && haveJb)
            jbCfg = EnsureOpenCodeConfig(cwd, jb.parts);

        const std::wstring cmd = ShellLine(exe, args);
        const std::wstring app = IsShim(exe) ? CommandProcessor() : exe;

        auto p = std::make_shared<Proc>();
        HANDLE outR, errR;
        if (!Spawn(app, cmd, cwd, &p->inW, &outR, &errR, &p->proc, &p->job, err)) return false;
        g_p = p;
        std::thread(Reader, p, outR, false).detach();
        std::thread(Reader, p, errR, true).detach();

        g_opt = opt;
        g_opt.cwd = cwd;
        g_opt.model = model;
        g_opt.mode = mode;
        g_opt.resumeId = resume;
        g_s = State();
        g_s.backend = opt.backend;
        g_s.running = true;
        g_s.cwd = Narrow(cwd);
        {
            const JbInfo& info = FindJailbreak(jbName);
            g_s.jbTitle = info.title;
            g_s.jbName = wantJb ? jbName : std::string();
            g_s.jbOn = wantJb;
            if (!wantJb) { g_s.jbDelivered = true; g_s.jbNote = "off"; }
            else if (!haveJb) { g_s.jbDelivered = false; g_s.jbNote = jbNote; }
            else if (opt.backend == Backend::Claude || opt.backend == Backend::Omp)
            {
                g_s.jbDelivered = true;
                g_s.jbNote = opt.backend == Backend::Claude ? "appended to the system prompt"
                                    : "appended with --append-system-prompt";
            }
            else if (jbCfg == 0) { g_s.jbDelivered = true; g_s.jbNote = "instructions in opencode.jsonc"; }
            else if (jbCfg == 1) { g_s.jbDelivered = false; g_s.jbNote = "this folder has its own opencode.jsonc, so nothing was added"; }
            else { g_s.jbDelivered = false; g_s.jbNote = "couldn't write opencode.jsonc"; }
        }
        g_stopping = false;
        g_rpcId = 0;
        g_idInit = g_idNew = g_idPrompt = g_idList = -1;
        g_configIds.clear();
        g_deleteIds.clear();
        g_effortId.clear();
        g_dropId = -1;
        g_dropDone = false;
        g_startupConfigs = 0;
        g_canLoad = g_loading = false;
        g_acpSession.clear();

        if (opt.backend == Backend::Claude)
        {
            g_s.models = ClaudeModels();
            // Skip all is fixed at launch (the prompt tool is an argument),
            // so such a chat shows that one label instead of the internal
            // bypassPermissions id, and offers nothing it cannot switch to.
            static const std::vector<Choice> skipAll = { { "bypassPermissions", "Skip all" } };
            g_s.modes = (mode == "bypassPermissions") ? skipAll : ClaudeModes();
            g_s.modelValue = model;
            g_s.modeValue = mode.empty() ? "default" : mode;
            if (!resume.empty())
            {
                LoadClaudeTranscript(cwd, resume);
                g_s.sessionId = resume;
            }
        }
        else
        {
            // The agent's own commands arrive in available_commands_update;
            // until then the popup offers the app's.
            g_s.commands.clear();
            AddLocalCommands(g_s.commands);
        }

        std::string who = BackendName(opt.backend);
        Notice((resume.empty() ? "starting " : "reopening a session with ") + who + " in " + Narrow(cwd), false);
        if (g_s.jbOn && !g_s.jbDelivered) Notice("jb not loaded: " + g_s.jbNote, true);

        if (opt.backend == Backend::Claude)
        {
            char rid[48]; snprintf(rid, sizeof(rid), "req_%d_init", ++g_reqCounter);
            WriteLine("{\"type\":\"control_request\",\"request_id\":" + json::Quote(rid) +
                      ",\"request\":{\"subtype\":\"initialize\",\"hooks\":null}}");
        }
        else
        {
            // No file-system or terminal capabilities: the agent does its own I/O.
            g_idInit = Rpc("initialize", "{\"protocolVersion\":1,\"clientCapabilities\":{\"fs\":{\"readTextFile\":false,"
                 "\"writeTextFile\":false},\"terminal\":false}}");
        }
        return true;
    }

    void SetModel(const std::string& value)
    {
        if (!g_p || value.empty() || value == g_s.modelValue) return;
        g_s.modelValue = value;
        if (g_s.backend == Backend::Claude)
        {
            char rid[48]; snprintf(rid, sizeof(rid), "req_%d_model", ++g_reqCounter);
            WriteLine("{\"type\":\"control_request\",\"request_id\":" + json::Quote(rid) +
                      ",\"request\":{\"subtype\":\"set_model\",\"model\":" + json::Quote(value) + "}}");
            g_s.model = value;
        }
        else if (!g_acpSession.empty())
            SetConfig("model", value);
    }

    void SetMode(const std::string& value)
    {
        if (!g_p || value.empty() || value == g_s.modeValue) return;
        g_s.modeValue = value;
        if (g_s.backend == Backend::Claude)
        {
            char rid[48]; snprintf(rid, sizeof(rid), "req_%d_mode", ++g_reqCounter);
            WriteLine("{\"type\":\"control_request\",\"request_id\":" + json::Quote(rid) +
                      ",\"request\":{\"subtype\":\"set_permission_mode\",\"mode\":" + json::Quote(value) + "}}");
        }
        else if (!g_acpSession.empty())
            SetConfig("mode", value);
    }

    void SetEffort(const std::string& value)
    {
        if (!g_p || value.empty() || value == g_s.effortValue) return;
        if (g_s.backend == Backend::Claude || g_acpSession.empty() || g_effortId.empty()) return;
        g_s.effortValue = value;
        SetConfig(g_effortId.c_str(), value);
    }

    void RefreshHistory()
    {
        if (g_s.backend == Backend::Claude)
        {
            std::wstring cwd = g_opt.cwd;
            if (cwd.empty()) return;
            ScanClaudeHistory(cwd);
        }
        else if (g_p && g_s.ready)
            g_idList = Rpc("session/list", "{\"cwd\":" + json::Quote(Narrow(g_opt.cwd)) + "}");
    }

    void DeleteSession(const std::string& id)
    {
        // The open session can't be deleted out from under the running agent.
        if (id.empty() || id == g_s.sessionId) return;

        // Session ids are UUIDs (Claude) or ses_... (OpenCode); anything else
        // is not one of ours, and never becomes part of a path.
        for (char c : id)
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
                return;

        if (g_s.backend == Backend::Claude)
        {
            std::wstring dir = g_opt.cwd.empty() ? std::wstring() : ClaudeProjectDir(g_opt.cwd);
            if (dir.empty()) return;
            std::wstring path = dir + L"\\" + std::wstring(id.begin(), id.end()) + L".jsonl";
            if (!::DeleteFileW(path.c_str()))
            {
                Notice("couldn't delete that chat's transcript", true);
                return;
            }
        }
        else
        {
            // ACP: the agent owns its sessions (verified: OpenCode 2.0.32 answers
            // session/delete {sessionId} with {} and drops it from session/list).
            // The list is re-read when the reply lands, not before: a list
            // request sent alongside could still include the deleted session.
            if (!g_p || !g_s.ready) return;
            g_deleteIds.push_back(Rpc("session/delete", "{\"sessionId\":" + json::Quote(id) + "}"));
        }

        // Drop the row now so it vanishes without waiting for a refresh, and
        // any title it was given.
        for (auto it = g_s.history.begin(); it != g_s.history.end(); ++it)
            if (it->id == id) { g_s.history.erase(it); break; }
        LoadTitles();
        for (auto it = g_titles.begin(); it != g_titles.end(); ++it)
            if (it->first == id) { g_titles.erase(it); SaveTitles(); break; }
        g_s.historyRev++;
        g_s.revision++;
    }

    void RenameSession(const std::string& id, const std::string& title)
    {
        if (id.empty()) return;
        LoadTitles();
        // One line per title: tabs and newlines would break the file.
        std::string clean;
        for (char c : title) clean += (c == '\t' || c == '\n' || c == '\r') ? ' ' : c;
        while (!clean.empty() && clean.back() == ' ') clean.pop_back();
        while (!clean.empty() && clean[0] == ' ') clean.erase(0, 1);
        if (clean.size() > 200) clean.resize(200);

        for (auto it = g_titles.begin(); it != g_titles.end(); ++it)
            if (it->first == id) { g_titles.erase(it); break; }
        if (!clean.empty()) g_titles.emplace_back(id, clean);
        SaveTitles();

        // Empty = back to the agent's title, which only a re-read brings back.
        if (clean.empty()) RefreshHistory();
        else
            for (auto& h : g_s.history)
                if (h.id == id) h.title = clean;
        g_s.historyRev++;
        g_s.revision++;
    }

    std::string SessionTitle()
    {
        if (!g_s.sessionId.empty())
        {
            if (const std::string* t = RenamedTitle(g_s.sessionId)) return *t;
            for (const auto& h : g_s.history)
                if (h.id == g_s.sessionId && h.title != "(untitled)") return h.title;
        }
        for (const auto& m : g_s.msgs)
            if (m.role == Message::User && !m.text.empty()) return FirstLine(m.text);
        return std::string();
    }

    // Standard base64, no line breaks. Used for inlining image bytes into the
    // Claude / ACP content blocks.
    static std::string Base64(const unsigned char* data, size_t n)
    {
        static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve(((n + 2) / 3) * 4);
        size_t i = 0;
        for (; i + 2 < n; i += 3)
        {
            unsigned v = (unsigned)data[i] << 16 | (unsigned)data[i + 1] << 8 | (unsigned)data[i + 2];
            out += T[(v >> 18) & 63]; out += T[(v >> 12) & 63];
            out += T[(v >> 6) & 63];  out += T[v & 63];
        }
        if (i < n)
        {
            unsigned v = (unsigned)data[i] << 16 | (i + 1 < n ? (unsigned)data[i + 1] << 8 : 0);
            out += T[(v >> 18) & 63]; out += T[(v >> 12) & 63];
            out += (i + 1 < n) ? T[(v >> 6) & 63] : '=';
            out += '=';
        }
        return out;
    }

    void Note(const std::string& text, bool err) { Notice(text, err); }

std::wstring AppRoot(bool local, bool create) { return RootDir(local, create); }

    void Send(const std::string& text) { Send(text, {}); }

    void Send(const std::string& text, const std::vector<Attachment>& atts)
    {
        if (!g_p || !g_s.ready || g_s.busy) return;
        if (text.empty() && atts.empty()) return;

        Message m;
        m.role = Message::User;
        m.text = text;
        m.attachments = atts;
        g_s.msgs.push_back(m);
        g_s.busy = true;
        g_s.revision++;

        if (g_s.backend == Backend::Claude)
        {
            // Claude SDK: user message content is either a plain string (old
            // path) or an array of blocks. Switch to the array shape as soon
            // as any attachment is present so images ride alongside the text.
            std::string content;
            if (atts.empty())
            {
                content = json::Quote(text);
            }
            else
            {
                content = "[";
                bool first = true;
                if (!text.empty())
                {
                    content += "{\"type\":\"text\",\"text\":" + json::Quote(text) + "}";
                    first = false;
                }
                for (const auto& a : atts)
                {
                    if (!first) content += ",";
                    first = false;
                    std::string mime = a.mime.empty() ? "image/png" : a.mime;
                    content += "{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":" +
                               json::Quote(mime) + ",\"data\":\"" +
                               Base64(a.bytes.data(), a.bytes.size()) + "\"}}";
                }
                content += "]";
            }
            WriteLine("{\"type\":\"user\",\"message\":{\"role\":\"user\",\"content\":" + content +
                      "},\"parent_tool_use_id\":null,\"session_id\":\"default\"}");
        }
        else
        {
            // ACP: prompt is always an array of content blocks. Text first,
            // then one image block per attachment.
            std::string prompt = "[";
            bool first = true;
            if (!text.empty())
            {
                prompt += "{\"type\":\"text\",\"text\":" + json::Quote(text) + "}";
                first = false;
            }
            for (const auto& a : atts)
            {
                if (!first) prompt += ",";
                first = false;
                std::string mime = a.mime.empty() ? "image/png" : a.mime;
                prompt += "{\"type\":\"image\",\"mimeType\":" + json::Quote(mime) +
                          ",\"data\":\"" + Base64(a.bytes.data(), a.bytes.size()) + "\"}";
            }
            prompt += "]";
            g_idPrompt = Rpc("session/prompt", "{\"sessionId\":" + json::Quote(g_acpSession) +
                             ",\"prompt\":" + prompt + "}");
        }
    }

    void Interrupt()
    {
        if (!g_p || !g_s.busy) return;
        if (g_s.backend == Backend::Claude)
        {
            // A tool waiting on an answer parks the turn: the cli reads the
            // interrupt only after the request is answered, so a stop with a
            // card on screen used to do nothing at all. Deny what is open,
            // then interrupt, the same order the acp side cancels in.
            for (auto& msg : g_s.msgs)
                for (auto& b : msg.blocks)
                    if (b.perm == Perm::Pending)
                    {
                        WriteLine("{\"type\":\"control_response\",\"response\":{\"subtype\":\"success\",\"request_id\":" +
                                  json::Quote(b.permId) +
                                  ",\"response\":{\"behavior\":\"deny\",\"message\":\"The user stopped this turn.\"}}}");
                        b.perm = Perm::Denied;
                        b.expanded = false;
                    }
            char rid[48]; snprintf(rid, sizeof(rid), "req_%d_interrupt", ++g_reqCounter);
            WriteLine("{\"type\":\"control_request\",\"request_id\":" + json::Quote(rid) +
                      ",\"request\":{\"subtype\":\"interrupt\"}}");
            g_s.revision++;
            return;
        }
        // ACP: answer any open permission request as cancelled, then cancel the turn.
        for (auto& msg : g_s.msgs)
            for (auto& b : msg.blocks)
                if (b.perm == Perm::Pending)
                {
                    WriteLine("{\"jsonrpc\":\"2.0\",\"id\":" + b.permId + ",\"result\":{\"outcome\":{\"outcome\":\"cancelled\"}}}");
                    b.perm = Perm::Denied;
                }
        WriteLine("{\"jsonrpc\":\"2.0\",\"method\":\"session/cancel\",\"params\":{\"sessionId\":" + json::Quote(g_acpSession) + "}}");
        g_s.revision++;
    }

    void Respond(const std::string& permId, int optionIndex)
    {
        Block* b = FindPerm(permId);
        if (!g_p || !b || b->perm != Perm::Pending) return;
        if (optionIndex < 0 || optionIndex >= (int)b->permOptions.size()) return;
        const PermOption& o = b->permOptions[optionIndex];
        bool allow = o.kind.compare(0, 5, "allow") == 0;

        if (g_s.backend == Backend::Claude)
        {
            std::string resp;
            if (allow)
            {
                std::string input = "{}";
                for (const auto& kv : g_permInputs)
                    if (kv.first == permId) { input.clear(); json::Write(kv.second, input); break; }
                resp = "{\"behavior\":\"allow\",\"updatedInput\":" + input + "}";
            }
            else
                resp = "{\"behavior\":\"deny\",\"message\":\"The user denied this request.\"}";
            WriteLine("{\"type\":\"control_response\",\"response\":{\"subtype\":\"success\",\"request_id\":" +
                      json::Quote(permId) + ",\"response\":" + resp + "}}");
        }
        else
            WriteLine("{\"jsonrpc\":\"2.0\",\"id\":" + permId + ",\"result\":{\"outcome\":{\"outcome\":\"selected\",\"optionId\":" +
                      json::Quote(o.id) + "}}}");

        b->perm = allow ? Perm::Allowed : Perm::Denied;
        if (!allow) b->expanded = false;
        g_s.revision++;
    }

    void Stop()
    {
        if (!g_p || g_stopping) return;
        g_stopping = true;
        g_stopTick = ::GetTickCount();
        // An ACP agent creates its session the moment the chat opens. If nobody
        // wrote in it, delete it on the way out, so opening the app or pressing
        // New chat doesn't leave an empty "(untitled)" chat behind. stdin closes
        // once the agent answers (Pump), or after 1.5 s.
        if (UnusedAcpSession() && g_p->inW)
        {
            g_dropDone = false;
            g_dropId = Rpc("session/delete", "{\"sessionId\":" + json::Quote(g_acpSession) + "}");
            g_closePending = true;
            return;
        }
        // Both agents exit on stdin EOF; Pump() kills them if they linger.
        if (g_p->inW) { ::CloseHandle(g_p->inW); g_p->inW = nullptr; }
    }

    bool AwaitingPermission()
    {
        for (const auto& m : g_s.msgs)
            for (const auto& b : m.blocks)
                if (b.perm == Perm::Pending) return true;
        return false;
    }

    void Pump()
    {
        if (!g_p) return;

        std::deque<std::string> lines;
        std::string errTail;
        bool done;
        {
            std::lock_guard<std::mutex> lock(g_p->m);
            lines.swap(g_p->lines);
            done = g_p->outDone;
            errTail = g_p->errTail;
        }
        for (const auto& line : lines)
        {
            if (line.empty() || line[0] != '{') continue;
            json::Value v = json::Parse(line);
            if (!v.IsObject()) continue;
            if (g_s.backend == Backend::Claude) HandleClaude(v);
            else HandleAcp(v);
            g_s.revision++;
        }

        if (g_closePending && (g_dropDone || ::GetTickCount() - g_stopTick > 1500))
        {
            if (g_p->inW) { ::CloseHandle(g_p->inW); g_p->inW = nullptr; }
            g_closePending = false;
        }

        if (g_stopping && ::GetTickCount() - g_stopTick > 4500 && g_p->job)
            ::TerminateJobObject(g_p->job, 1);

        if (done && ::WaitForSingleObject(g_p->proc, 0) == WAIT_OBJECT_0)
        {
            DWORD code = 0;
            ::GetExitCodeProcess(g_p->proc, &code);
            g_s.running = false;
            g_s.ready = false;
            g_s.busy = false;
            g_s.thinking = false;
            if (!g_stopping)
            {
                // The last line on stderr is usually the reason.
                std::string why;
                size_t e = errTail.find_last_not_of("\r\n ");
                if (e != std::string::npos)
                {
                    size_t s = errTail.find_last_of('\n', e);
                    size_t from = (s == std::string::npos) ? 0 : s + 1;
                    why = errTail.substr(from, e - from + 1);
                }
                char buf[64];
                // Signed, so a kill (0xFFFFFFFF) reads as -1 and not as a
                // five-digit puzzle.
                snprintf(buf, sizeof(buf), "%s exited (code %d)", BackendName(g_s.backend), (int)code);
                Notice(why.empty() ? std::string(buf) : std::string(buf) + ": " + why, code != 0);
            }
            g_s.revision++;
            Cleanup();
            g_stopping = false;
        }
    }
}
