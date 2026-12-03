//
// abliterated.cli host.
//
// An ordinary app window rather than the fullscreen overlay the menus use: a
// launcher wants a taskbar button, focus, and normal clicks. Borderless, square
// (Windows 11 rounding turned off), and dragged by the title bar through
// WM_NCHITTEST so Windows does the moving.
//
// Fades in on open and out on close (layered window alpha), and resizes itself
// around its centre when the UI asks for more room (the chat). The open chat is
// also user-resizable: WS_THICKFRAME with the frame removed in WM_NCCALCSIZE,
// edges reported from WM_NCHITTEST, and a frame rendered from WM_SIZE so the
// content follows the drag live. Settings persist in
// %APPDATA%\abliterated.cli\settings.txt.

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "velo.h"
#include "ui.h"
#include "chat/session.h"
#include "res/resource.h"

#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <commdlg.h>
#pragma comment(lib, "comdlg32.lib")
#include <unordered_map>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <vector>
#include <string>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

static ID3D11Device*             g_device = nullptr;
static ID3D11DeviceContext*      g_context = nullptr;
static IDXGISwapChain*           g_swapChain = nullptr;
static ID3D11RenderTargetView*   g_rtv = nullptr;
static ID3D11ShaderResourceView* g_blurSrv = nullptr;
static HWND                      g_hwnd = nullptr;
static bool                      g_running = true;
static bool                      g_closing = false;
static float                     g_alpha = 0.0f;       // window fade, 0..1

static const int kW = 560, kH = 404;           // launcher size in 96-dpi pixels; the UI asks for more later
static float g_uiScale = 1.0f;                    // physical pixels per 96-dpi pixel
static float g_anchorX = 0.0f, g_anchorY = 0.0f;  // centre the window grows around
static bool  g_sizing = false;                    // inside the user's size / move loop
static bool  g_selfResize = false;                // our own SetWindowPos, not the user
static bool  g_inFrame = false;
static bool  g_focused = true;                   // window holds the foreground

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// ===================================================================== d3d
static void CreateRTV()
{
    ID3D11Texture2D* back = nullptr;
    g_swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    if (back) { g_device->CreateRenderTargetView(back, nullptr, &g_rtv); back->Release(); }
}

static void CleanupRTV()
{
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}

static bool CreateDevice(HWND hWnd)
{
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL fl;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    if (D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
        D3D11_SDK_VERSION, &sd, &g_swapChain, &g_device, &fl, &g_context) != S_OK)
        return false;
    CreateRTV();
    return true;
}

static void CleanupDevice()
{
    CleanupRTV();
    if (g_blurSrv) { g_blurSrv->Release(); g_blurSrv = nullptr; }
    if (g_swapChain) { g_swapChain->Release(); g_swapChain = nullptr; }
    if (g_context) { g_context->Release(); g_context = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
}

// ===================================================================== blur
// One box-blur pass along rows (horizontal) or columns, with a running sum so the
// cost doesn't depend on the radius. Three passes each way approximate a gaussian.
static void BoxPass(const unsigned char* src, unsigned char* dst, int w, int h, int r, bool horizontal)
{
    int n = horizontal ? w : h, lines = horizontal ? h : w;
    int step = horizontal ? 4 : w * 4;
    int div = r * 2 + 1;
    for (int line = 0; line < lines; line++)
    {
        const unsigned char* s = src + (horizontal ? line * w * 4 : line * 4);
        unsigned char* d = dst + (horizontal ? line * w * 4 : line * 4);
        for (int c = 0; c < 3; c++)
        {
            int sum = 0;
            for (int k = -r; k <= r; k++)
            {
                int i = k < 0 ? 0 : (k >= n ? n - 1 : k);
                sum += s[i * step + c];
            }
            for (int i = 0; i < n; i++)
            {
                d[i * step + c] = (unsigned char)(sum / div);
                int add = i + r + 1; if (add >= n) add = n - 1;
                int sub = i - r;     if (sub < 0)  sub = 0;
                sum += s[add * step + c] - s[sub * step + c];
            }
        }
        for (int i = 0; i < n; i++) d[i * step + 3] = 255;
    }
}

// Copy the frame just rendered, blur it on the CPU, and hand it to the UI. Runs
// once, when the launch prompt opens — the window under the prompt is frozen
// anyway, so there's no need to blur live every frame.
static void MakeBlurSnapshot()
{
    ID3D11Texture2D* back = nullptr;
    g_swapChain->GetBuffer(0, IID_PPV_ARGS(&back));
    if (!back) return;

    D3D11_TEXTURE2D_DESC d;
    back->GetDesc(&d);
    D3D11_TEXTURE2D_DESC sd = d;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(g_device->CreateTexture2D(&sd, nullptr, &staging))) { back->Release(); return; }
    g_context->CopyResource(staging, back);
    back->Release();

    const int w = (int)d.Width, h = (int)d.Height;
    std::vector<unsigned char> a((size_t)w * h * 4), b((size_t)w * h * 4);
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_context->Map(staging, 0, D3D11_MAP_READ, 0, &m)))
    {
        for (int y = 0; y < h; y++)
            memcpy(&a[(size_t)y * w * 4], (const unsigned char*)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
        g_context->Unmap(staging, 0);
    }
    staging->Release();

    for (int pass = 0; pass < 3; pass++)
    {
        BoxPass(a.data(), b.data(), w, h, 9, true);
        BoxPass(b.data(), a.data(), w, h, 9, false);
    }

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init = { a.data(), (UINT)w * 4, 0 };
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(g_device->CreateTexture2D(&td, &init, &tex))) return;
    if (g_blurSrv) { g_blurSrv->Release(); g_blurSrv = nullptr; }
    g_device->CreateShaderResourceView(tex, nullptr, &g_blurSrv);
    tex->Release();
    ui::SetBlur((ImTextureID)(intptr_t)g_blurSrv, ImVec2((float)w, (float)h));
}

// ===================================================================== assets
// assets\<name> beside the exe, or two / three levels up (bin\Release builds).
static bool FindAsset(const wchar_t* name, wchar_t* out, size_t outCount)
{
    wchar_t exePath[MAX_PATH] = {};
    ::GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    wchar_t* slash = wcsrchr(exePath, L'\\');
    if (slash) *slash = 0;
    const wchar_t* up[] = { L"", L"\\..\\..", L"\\..\\..\\.." };
    for (int i = 0; i < 3; i++)
    {
        swprintf_s(out, outCount, L"%s%s\\assets\\%s", exePath, up[i], name);
        if (::GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) return true;
    }
    return false;
}

// A font file's bytes, kept once however many faces merge it. Each merged
// face would otherwise hold its own copy, and a cjk font is twenty megabytes;
// three faces of two of them would be sixty of the same bytes three times.
static const std::vector<unsigned char>& FontFile(const wchar_t* path)
{
    struct Entry { std::wstring path; std::vector<unsigned char> bytes; };
    static std::vector<Entry> cache;
    for (const Entry& e : cache) if (e.path == path) return e.bytes;
    std::vector<unsigned char> bytes;
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"rb") == 0 && f)
    {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n > 0)
        {
            bytes.resize((size_t)n);
            if (fread(bytes.data(), 1, (size_t)n, f) != (size_t)n) bytes.clear();
        }
        fclose(f);
    }
    cache.push_back({ path, std::move(bytes) });
    return cache.back().bytes;
}

// Poppins carries latin only. A Windows font is merged behind it for the rest —
// greek, cyrillic, arrows, box drawing, the punctuation a real transcript hits.
// imgui 1.92 bakes glyphs on demand and the atlas grows, so the ones nothing
// draws cost nothing. MergeMode folds into the *last* font added, which is why
// this is called right after the font it belongs to and nothing else. The bytes
// are handed over rather than read again, and the atlas is told it does not own
// them: they live as long as the cache, which outlives the window.
static void MergeFont(const wchar_t* windowsFile, float size)
{
    wchar_t path[MAX_PATH] = {};
    swprintf_s(path, L"C:\\Windows\\Fonts\\%s", windowsFile);
    if (::GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return;
    const std::vector<unsigned char>& bytes = FontFile(path);
    if (bytes.size() < 100) return;
    ImFontConfig cfg;
    cfg.MergeMode = true;
    cfg.RasterizerMultiply = 1.1f;
    cfg.FontDataOwnedByAtlas = false;
    snprintf(cfg.Name, sizeof(cfg.Name), "%s", "merged");
    ImGui::GetIO().Fonts->AddFontFromMemoryTTF((void*)bytes.data(), (int)bytes.size(), size, &cfg);
}

static ImFont* AddFont(const wchar_t* file, bool asset, float size, const char* fallback,
                       const wchar_t* mergeFile = nullptr, bool cjk = false)
{
    ImGuiIO& io = ImGui::GetIO();
    ImFontConfig cfg;
    cfg.RasterizerMultiply = 1.1f;
    wchar_t full[MAX_PATH * 2] = {};
    bool found = asset ? FindAsset(file, full, MAX_PATH * 2)
                       : (swprintf_s(full, L"C:\\Windows\\Fonts\\%s", file), ::GetFileAttributesW(full) != INVALID_FILE_ATTRIBUTES);
    ImFont* f = nullptr;
    if (found)
    {
        char utf8[MAX_PATH * 4] = {};
        ::WideCharToMultiByte(CP_UTF8, 0, full, -1, utf8, sizeof(utf8), nullptr, nullptr);
        f = io.Fonts->AddFontFromFileTTF(utf8, size, &cfg);
    }
    if (!f) f = io.Fonts->AddFontFromFileTTF(fallback, size, &cfg);
    if (f && mergeFile)
    {
        MergeFont(mergeFile, size);
        // Neither face carries cjk, so chinese, japanese and korean text -
        // in a transcript or in a file name - drew as question marks. YaHei
        // brings han and kana, Malgun brings hangul. Only the body face gets
        // them: it is what both draw with, and every merged face costs its
        // font file in memory. imgui bakes glyphs on demand, so a session
        // that never shows one pays only the load.
        if (cjk) { MergeFont(L"msyh.ttc", size); MergeFont(L"malgun.ttf", size); }
    }
    return f;
}

// ===================================================================== settings
static void SettingsPath(wchar_t* out, size_t n, bool createDir)
{
    std::wstring dir = chat::AppRoot(false, createDir);
    swprintf_s(out, n, L"%s\\settings.txt", dir.c_str());
}

static void LoadSettings()
{
    wchar_t path[MAX_PATH * 2];
    SettingsPath(path, MAX_PATH * 2, false);
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"r") != 0 || !f) return;
    ui::Settings& s = ui::GetSettings();
    char line[640];
    while (fgets(line, sizeof(line), f))
    {
        int v = 0;
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (strncmp(line, "folder=", 7) == 0) snprintf(s.folder, sizeof(s.folder), "%s", line + 7);
        else if (sscanf_s(line, "tool=%d", &v) == 1) s.tool = v;
        else if (strncmp(line, "opencodeModel=", 14) == 0) snprintf(s.opencodeModel, sizeof(s.opencodeModel), "%s", line + 14);
        else if (sscanf_s(line, "planMode=%d", &v) == 1) s.planMode = v != 0;
        else if (sscanf_s(line, "claudeModel=%d", &v) == 1) s.claudeModel = v;
        else if (strncmp(line, "claudeModelId=", 14) == 0) snprintf(s.claudeModelId, sizeof(s.claudeModelId), "%s", line + 14);
        // acceptEdits= (the old flag) is deliberately not read: every build
        // before this one passed --dangerously-skip-permissions whatever it said,
        // and "skip all" is what the struct defaults to, so an upgrade keeps the
        // behaviour the user actually had.
        else if (sscanf_s(line, "claudePerm=%d", &v) == 1) s.claudePerm = v;
        else if (strncmp(line, "recent", 6) == 0 && line[6] >= '0' && line[6] <= '4' && line[7] == '=')
        {
            const int i = line[6] - '0';
            snprintf(s.recent[i], sizeof(s.recent[0]), "%s", line + 8);
            if (s.recentN < i + 1) s.recentN = i + 1;
        }
        else if (strncmp(line, "jbDefault=", 10) == 0) snprintf(s.jbDefault, sizeof(s.jbDefault), "%s", line + 10);
        else if (strncmp(line, "jbTool0=", 8) == 0) snprintf(s.jbTool[0], sizeof(s.jbTool[0]), "%s", line + 8);
        else if (strncmp(line, "jbTool1=", 8) == 0) snprintf(s.jbTool[1], sizeof(s.jbTool[1]), "%s", line + 8);
        else if (strncmp(line, "jbTool2=", 8) == 0) snprintf(s.jbTool[2], sizeof(s.jbTool[2]), "%s", line + 8);
        else if (strncmp(line, "jbAt:", 5) == 0)
        {
            // jbAt:<folder>=<name>; a jb name never contains '='.
            const char* eq = strrchr(line + 5, '=');
            if (eq && eq > line + 5) s.jbAt.emplace_back(std::string(line + 5, (size_t)(eq - (line + 5))), std::string(eq + 1));
        }
        else if (sscanf_s(line, "skipPrompt=%d", &v) == 1) s.skipPrompt = v != 0;
 else if (strncmp(line, "bgPath=", 7) == 0) snprintf(s.bgPath, sizeof(s.bgPath), "%s", line + 7);
 else if (sscanf_s(line, "bgDim=%d", &v) == 1) s.bgDim = v;
        else if (sscanf_s(line, "chatW=%d", &v) == 1) s.chatW = v;
        else if (sscanf_s(line, "chatH=%d", &v) == 1) s.chatH = v;
        else if (sscanf_s(line, "winPos=%d", &v) == 1) s.winPos = v != 0;
        else if (sscanf_s(line, "reduceMotion=%d", &v) == 1) s.reduceMotion = v != 0;
        else if (sscanf_s(line, "winX=%d", &v) == 1) s.winX = v;
        else if (sscanf_s(line, "winY=%d", &v) == 1) s.winY = v;
        else if (strncmp(line, "effort:", 7) == 0)
        {
            // effort:<agent>|<model>=<value>; model ids never contain '='.
            const char* eq = strrchr(line + 7, '=');
            if (eq && eq > line + 7) s.efforts.emplace_back(std::string(line + 7, (size_t)(eq - (line + 7))), std::string(eq + 1));
        }
    }
    fclose(f);
    // The model is matched by value: the list is whatever the installed CLI
    // reports, so the saved index alone can't survive a CLI upgrade.
    if (s.claudeModelId[0])
    {
        const auto& cm = chat::ClaudeModels();
        for (size_t i = 0; i < cm.size(); i++)
            if (cm[i].value == s.claudeModelId) { s.claudeModel = (int)i; break; }
    }
}

// The file's whole contents, so a save can tell whether anything moved.
static std::string SettingsText()
{
    const ui::Settings& s = ui::GetSettings();
    char head[1600];
    snprintf(head, sizeof(head),
             "tool=%d\nopencodeModel=%s\nplanMode=%d\nskipPrompt=%d\nclaudeModel=%d\nclaudeModelId=%s\nclaudePerm=%d\nchatW=%d\nchatH=%d\nwinPos=%d\nwinX=%d\nwinY=%d\nreduceMotion=%d\nfolder=%s\n",
             s.tool, s.opencodeModel, s.planMode ? 1 : 0, s.skipPrompt ? 1 : 0, s.claudeModel,
             s.claudeModelId, s.claudePerm, s.chatW, s.chatH, s.winPos ? 1 : 0, s.winX, s.winY,
             s.reduceMotion ? 1 : 0, s.folder);
    std::string out = head;
 if (s.bgPath[0]) { out += "bgPath="; out += s.bgPath; out += '\n'; }
 { char b[24]; snprintf(b, sizeof(b), "bgDim=%d\n", s.bgDim); out += b; }
    if (s.jbDefault[0]) { out += "jbDefault="; out += s.jbDefault; out += '\n'; }
    for (int i = 0; i < 3; i++)
        if (s.jbTool[i][0])
        {
            out += "jbTool";
            out += (char)('0' + i);
            out += '=';
            out += s.jbTool[i];
            out += '\n';
        }
    for (const auto& e : s.jbAt)
    {
        out += "jbAt:";
        out += e.first;
        out += '=';
        out += e.second;
        out += '\n';
    }
    for (int i = 0; i < s.recentN && i < 5; i++)
    {
        out += "recent";
        out += (char)('0' + i);
        out += '=';
        out += s.recent[i];
        out += '\n';
    }
    for (const auto& e : s.efforts)
    {
        out += "effort:";
        out += e.first;
        out += '=';
        out += e.second;
        out += '\n';
    }
    return out;
}

// Called on a timer now, not only at exit: a kill or a crash used to lose the
// folder, the model and the window size. Writing to a sibling and renaming is
// atomic on one volume, so a reader never sees half a file.
static void SaveSettings()
{
    static std::string last;
    std::string text = SettingsText();
    if (text == last) return;
    last = text;

    wchar_t path[MAX_PATH * 2];
    SettingsPath(path, MAX_PATH * 2, true);
    const std::wstring tmp = std::wstring(path) + L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) return;
    const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
    fclose(f);
    if (!ok || !::MoveFileExW(tmp.c_str(), path, MOVEFILE_REPLACE_EXISTING))
        ::DeleteFileW(tmp.c_str());
}

// The spot to come back to. A snapped window would save the work area and a
// minimised one the tray, so only a normal window is worth remembering.
static void RememberWindowPos()
{
    if (!g_hwnd || ::IsZoomed(g_hwnd) || ::IsIconic(g_hwnd)) return;
    RECT r; ::GetWindowRect(g_hwnd, &r);
    ui::Settings& s = ui::GetSettings();
    if (s.winPos && s.winX == (int)r.left && s.winY == (int)r.top) return;
    s.winX = (int)r.left; s.winY = (int)r.top; s.winPos = true;
}

// ===================================================================== thumbnails
// Attachment images are uploaded at most once each, at a size a chip can
// use: 128 px on the long side, 64 KB of vram, however big the paste was.
struct Thumb { ID3D11ShaderResourceView* srv = nullptr; int w = 0, h = 0; };
static std::unordered_map<uint64_t, Thumb> g_thumbs;

static uint64_t HashBytes(const void* data, int size)
{
    const unsigned char* p = (const unsigned char*)data;
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < size; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

// Decodes one image blob into a texture whose long side is at most `cap`.
// Attachment thumbs pass 128 and the wallpaper passes 2560; the calls differ
// only in where the bytes came from and how big the copy is allowed to be.
static ID3D11ShaderResourceView* DecodeImageTexture(const void* data, int size, UINT cap,
 int* ow, int* oh)
{
 if (!data || size <= 0 || !g_device || !ow || !oh || cap == 0) return nullptr;
 *ow = 0; *oh = 0;
 IWICImagingFactory* fac = nullptr;
 if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
 IID_PPV_ARGS(&fac))) || !fac)
 return nullptr;
 IStream* stream = nullptr;
 if (FAILED(::CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream) { fac->Release(); return nullptr; }

 ID3D11ShaderResourceView* out = nullptr;
 ULONG written = 0;
 stream->Write(data, (ULONG)size, &written);
 LARGE_INTEGER zero = {};
 stream->Seek(zero, STREAM_SEEK_SET, nullptr);
 IWICBitmapDecoder* dec = nullptr;
 if (written == (ULONG)size &&
 SUCCEEDED(fac->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &dec)) && dec)
 {
 IWICBitmapFrameDecode* frame = nullptr;
 if (SUCCEEDED(dec->GetFrame(0, &frame)) && frame)
 {
 UINT sw = 0, sh = 0;
 frame->GetSize(&sw, &sh);
 IWICFormatConverter* conv = nullptr;
 if (SUCCEEDED(fac->CreateFormatConverter(&conv)) &&
 SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
 nullptr, 0.0, WICBitmapPaletteTypeCustom)))
 {
 UINT tw = sw, th = sh;
 if (tw > cap || th > cap)
 {
 if (tw >= th) { th = (th * cap + tw - 1) / tw; tw = cap; }
 else { tw = (tw * cap + th - 1) / th; th = cap; }
 if (tw == 0) tw = 1;
 if (th == 0) th = 1;
 }
 IWICBitmapSource* src = conv;
 IWICBitmapScaler* scaler = nullptr;
 if ((tw != sw || th != sh) && SUCCEEDED(fac->CreateBitmapScaler(&scaler)) &&
 SUCCEEDED(scaler->Initialize(conv, tw, th, WICBitmapInterpolationModeFant)))
 src = scaler;
 else if (scaler) { scaler->Release(); scaler = nullptr; }

 std::vector<unsigned char> px((size_t)tw * th * 4);
 if (tw > 0 && th > 0 && SUCCEEDED(src->CopyPixels(nullptr, tw * 4, (UINT)px.size(), px.data())))
 {
 D3D11_TEXTURE2D_DESC d = {};
 d.Width = tw; d.Height = th; d.MipLevels = 1; d.ArraySize = 1;
 d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1;
 d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
 D3D11_SUBRESOURCE_DATA sd = {};
 sd.pSysMem = px.data(); sd.SysMemPitch = tw * 4;
 ID3D11Texture2D* tex = nullptr;
 if (SUCCEEDED(g_device->CreateTexture2D(&d, &sd, &tex)) && tex)
 {
 D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
 sv.Format = d.Format; sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
 sv.Texture2D.MipLevels = 1;
 ID3D11ShaderResourceView* srv = nullptr;
 if (SUCCEEDED(g_device->CreateShaderResourceView(tex, &sv, &srv)) && srv)
 {
 out = srv; *ow = (int)tw; *oh = (int)th;
 }
 tex->Release();
 }
 }
 if (scaler) scaler->Release();
 }
 if (conv) conv->Release();
 frame->Release();
 }
 dec->Release();
 }
 stream->Release();
 fac->Release();
 return out;
}

static void* HostImageTexture(const void* data, int size, int* ow, int* oh)
{
 if (!data || size <= 0 || !g_device || !ow || !oh) return nullptr;
 const uint64_t key = HashBytes(data, size);
 auto it = g_thumbs.find(key);
 if (it != g_thumbs.end())
 {
 if (!it->second.srv) return nullptr;
 *ow = it->second.w; *oh = it->second.h;
 return it->second.srv;
 }
 g_thumbs[key] = Thumb(); // reserved: a failure stays a failure

 int w = 0, h = 0;
 ID3D11ShaderResourceView* srv = DecodeImageTexture(data, size, 128, &w, &h);
 if (srv)
 {
 Thumb& slot = g_thumbs[key];
 slot.srv = srv; slot.w = w; slot.h = h;
 }
 const Thumb& slot = g_thumbs[key];
 if (!slot.srv) return nullptr;
 *ow = slot.w; *oh = slot.h;
 return slot.srv;
}

// The wallpaper sits behind the whole page, so it is decoded once at up to
// 2560 px and kept until the file on disk changes. Checking the last-write
// time every frame is cheaper than re-reading a multi-megabyte photo.
static ID3D11ShaderResourceView* g_wall = nullptr;
static std::string g_wallPath;
static FILETIME g_wallTime = {};
static long long g_wallSize = -1;
static int g_wallW = 0, g_wallH = 0;

static bool ReadFileBytes(const wchar_t* path, std::vector<unsigned char>& out)
{
 HANDLE f = ::CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
 if (f == INVALID_HANDLE_VALUE) return false;
 LARGE_INTEGER size = {};
 bool ok = ::GetFileSizeEx(f, &size) != FALSE && size.QuadPart > 0 && size.QuadPart <= (64ll << 20);
 if (ok)
 {
 out.resize((size_t)size.QuadPart);
 DWORD got = 0;
 ok = ::ReadFile(f, out.data(), (DWORD)out.size(), &got, nullptr) != FALSE && got == out.size();
 }
 ::CloseHandle(f);
 if (!ok) out.clear();
 return ok;
}

static void* HostBackgroundTexture(const char* path, int* ow, int* oh)
{
 if (!path || !*path || !g_device || !ow || !oh) return nullptr;
 wchar_t wide[1024] = {};
 if (::MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 1024) <= 0) return nullptr;
 WIN32_FILE_ATTRIBUTE_DATA fa = {};
 if (!::GetFileAttributesExW(wide, GetFileExInfoStandard, &fa)) return nullptr;
 const long long size = ((long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow;
 const bool same = g_wall && g_wallPath == path && g_wallSize == size &&
 ::CompareFileTime(&fa.ftLastWriteTime, &g_wallTime) == 0;
 if (!same)
 {
 if (g_wall) { g_wall->Release(); g_wall = nullptr; }
 std::vector<unsigned char> bytes;
 if (ReadFileBytes(wide, bytes))
 {
 int w = 0, h = 0;
 g_wall = DecodeImageTexture(bytes.data(), (int)bytes.size(), 2560, &w, &h);
 if (g_wall) { g_wallPath = path; g_wallTime = fa.ftLastWriteTime; g_wallSize = size; g_wallW = w; g_wallH = h; }
 }
 }
 if (!g_wall) return nullptr;
 *ow = g_wallW; *oh = g_wallH;
 return g_wall;
}

static bool HostPickImage(char* out, int outSize)
{
 wchar_t file[1024] = {};
 OPENFILENAMEW ofn = {};
 ofn.lStructSize = sizeof(ofn);
 ofn.hwndOwner = g_hwnd;
 ofn.lpstrFilter = L"Pictures\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.webp\0All files\0*.*\0";
 ofn.lpstrFile = file;
 ofn.nMaxFile = 1024;
 ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
 if (!::GetOpenFileNameW(&ofn)) return false;
 if (::WideCharToMultiByte(CP_UTF8, 0, file, -1, out, outSize, nullptr, nullptr) <= 0) return false;
 return true;
}

// ===================================================================== host callbacks
static void HostMinimize() { ::ShowWindow(g_hwnd, SW_MINIMIZE); }
static void HostToggleMaximize()
{
    ::ShowWindow(g_hwnd, ::IsZoomed(g_hwnd) ? SW_RESTORE : SW_MAXIMIZE);
}
static bool HostIsMaximized() { return ::IsZoomed(g_hwnd) != FALSE; }
static void HostClose()    { ::PostMessageW(g_hwnd, WM_CLOSE, 0, 0); }
// UTF-8 in, wide out: the target can be a folder under a profile whose name
// isn't ASCII (the jailbreak folder lives in %LOCALAPPDATA%).
static void HostOpenUrl(const char* url)
{
    wchar_t wide[1024] = {};
    if (::MultiByteToWideChar(CP_UTF8, 0, url, -1, wide, 1024) <= 0) return;
    ::ShellExecuteW(nullptr, L"open", wide, nullptr, nullptr, SW_SHOWNORMAL);
}

// The shell's own folder picker. Writes a UTF-8 path.
static bool HostSaveFile(const char* suggested, char* out, int outSize)
{
    if (!out || outSize <= 0) return false;
    IFileSaveDialog* dlg = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&dlg))) || !dlg)
        return false;
    const COMDLG_FILTERSPEC spec = { L"Markdown", L"*.md" };
    dlg->SetFileTypes(1, &spec);
    dlg->SetDefaultExtension(L"md");
    dlg->SetTitle(L"Export this chat");
    wchar_t name[MAX_PATH] = {};
    ::MultiByteToWideChar(CP_UTF8, 0, suggested ? suggested : "chat.md", -1, name, MAX_PATH);
    dlg->SetFileName(name);

    bool ok = false;
    IShellItem* item = nullptr;
    if (SUCCEEDED(dlg->Show(g_hwnd)) && SUCCEEDED(dlg->GetResult(&item)) && item)
    {
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path)
        {
            ::WideCharToMultiByte(CP_UTF8, 0, path, -1, out, outSize, nullptr, nullptr);
            ::CoTaskMemFree(path);
            ok = true;
        }
        item->Release();
    }
    dlg->Release();
    return ok;
}

static bool HostPickFolder(char* out, int outSize)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
        return false;
    bool ok = false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(L"Choose the working folder");
    if (SUCCEEDED(dlg->Show(g_hwnd)))
    {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)))
        {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
            {
                ::WideCharToMultiByte(CP_UTF8, 0, path, -1, out, outSize, nullptr, nullptr);
                ::CoTaskMemFree(path);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

// ===================================================================== window
static void RenderFrame();

static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
        return true;

    switch (msg)
    {
    case WM_ACTIVATE:
        g_focused = LOWORD(wParam) != WA_INACTIVE;
        return 0;
    case WM_NCCALCSIZE:
        // WS_THICKFRAME is only there for resizing: the client area is the whole window.
        if (wParam) return 0;
        break;
    case WM_NCLBUTTONDBLCLK:
        // The launcher is not resizable-mouthed and comes back from a zoom on
        // its own, so a double-click on its bar would flash full screen and
        // drop back. Swallow it; the chat still maximises.
        if (!ui::Resizable()) return 0;
        break;
    case WM_NCHITTEST:
    {
        LRESULT hit = ::DefWindowProcW(hWnd, msg, wParam, lParam);
        if (hit == HTCLIENT)
        {
            POINT p = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ::ScreenToClient(hWnd, &p);
            // Hit-testing talks in the UI's units: the window is sized in real
            // pixels, everything drawn in it is authored for 96 dpi.
            const float lx = p.x / g_uiScale, ly = p.y / g_uiScale;
            // Edges resize the open chat; the launcher has none.
            if (ui::Resizable())
            {
                RECT rc; ::GetClientRect(hWnd, &rc);
                const float b = 6.0f;
                const float rw = rc.right / g_uiScale, rh = rc.bottom / g_uiScale;
                bool l = lx < b, r = lx >= rw - b, t = ly < b, d = ly >= rh - b;
                if (t && l) return HTTOPLEFT;
                if (t && r) return HTTOPRIGHT;
                if (d && l) return HTBOTTOMLEFT;
                if (d && r) return HTBOTTOMRIGHT;
                if (l) return HTLEFT;
                if (r) return HTRIGHT;
                if (t) return HTTOP;
                if (d) return HTBOTTOM;
            }
            // The title bar drags the window; Windows does the moving.
            if (ui::HitTestCaption(lx, ly)) return HTCAPTION;
        }
        return hit;
    }
    case WM_GETMINMAXINFO:
        if (ui::Resizable())
        {
            float w, h;
            ui::MinChatSize(&w, &h);
            MINMAXINFO* mmi = (MINMAXINFO*)lParam;
            mmi->ptMinTrackSize.x = (LONG)(w * g_uiScale + 0.5f);
            mmi->ptMinTrackSize.y = (LONG)(h * g_uiScale + 0.5f);
        }
        return 0;
    case WM_ENTERSIZEMOVE: g_sizing = true;  return 0;
    case WM_EXITSIZEMOVE:  g_sizing = false; return 0;
    case WM_SIZE:
        if (g_device && wParam != SIZE_MINIMIZED)
        {
            CleanupRTV();
            g_swapChain->ResizeBuffers(0, (UINT)LOWORD(lParam), (UINT)HIWORD(lParam), DXGI_FORMAT_UNKNOWN, 0);
            CreateRTV();
        }
        // A size we didn't set is the user's (an edge drag, or snapping).
        if (!g_selfResize && wParam == SIZE_RESTORED && ui::Resizable())
            ui::SetChatSize((float)LOWORD(lParam) / g_uiScale, (float)HIWORD(lParam) / g_uiScale);
        // The size loop is modal; draw from here so the content follows the edge.
        if (g_sizing && g_device) RenderFrame();
        return 0;
    case WM_DPICHANGED:
    {
        // Dragged to a monitor with a different density. The window keeps its
        // 96-dpi size, so scale it and take the rect Windows suggests (that one
        // is already in the new monitor's pixels). Fonts re-bake by themselves:
        // imgui derives the glyph density from DisplayFramebufferScale.
        g_uiScale = (float)HIWORD(wParam) / 96.0f;
        if (g_uiScale <= 0.0f) g_uiScale = 1.0f;
        ImGui_ImplWin32_SetDpiScale(g_uiScale);
        const RECT* r = (const RECT*)lParam;
        g_selfResize = true;
        ::SetWindowPos(hWnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                       SWP_NOZORDER | SWP_NOACTIVATE);
        g_selfResize = false;
        g_anchorX = (r->left + r->right) * 0.5f;
        g_anchorY = (r->top + r->bottom) * 0.5f;
        return 0;
    }
    case WM_DROPFILES:
    {
        // Drag-drop onto the window: hand image paths to the composer.
        // Non-image extensions are filtered in ui::OnFilesDropped.
        HDROP hDrop = (HDROP)wParam;
        UINT count = ::DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
        std::vector<std::wstring> paths;
        paths.reserve(count);
        for (UINT i = 0; i < count; i++)
        {
            UINT need = ::DragQueryFileW(hDrop, i, nullptr, 0);
            std::wstring p(need, L'\0');
            ::DragQueryFileW(hDrop, i, p.data(), need + 1);
            paths.push_back(std::move(p));
        }
        ::DragFinish(hDrop);
        ui::OnFilesDropped(paths);
        return 0;
    }
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;      // no Alt menu
        break;
    case WM_CLOSE:
        g_closing = true;                                     // fade out, then quit
        return 0;
    case WM_DESTROY:
        ::PostQuitMessage(0);
        return 0;
    }
    return ::DefWindowProcW(hWnd, msg, wParam, lParam);
}

// One frame: follow the size the UI asks for, build the UI, present. Also
// A turn that ends while the window is behind something has to be able to
// say so: the taskbar button flashes, and the title carries the state for
// the hover preview. Runs once per frame, and also while minimised.
static void AttentionTick()
{
    chat::State& st = chat::Get();
    static int  wasBusy = 0, wasPerm = 0;
    static std::string titled;
    int busy = st.busy ? 1 : 0;
    int perm = chat::AwaitingPermission() ? 1 : 0;
    bool finished = wasBusy && !busy;
    bool asked = wasPerm == 0 && perm == 1;
    if (!g_focused && (finished || asked))
    {
        FLASHWINFO fi = {};
        fi.cbSize = sizeof(fi);
        fi.hwnd = g_hwnd;
        fi.dwFlags = FLASHW_ALL;
        fi.uCount = 4;
        ::FlashWindowEx(&fi);
    }
    wasBusy = busy;
    wasPerm = perm;

    std::string title = "OKJailbreak";
    // A pending permission outranks a running turn: the session will sit
    // there until someone clicks.
    if (perm)      title += "  -  needs you";
    else if (busy) title += "  -  working";
    // Which chat, for the taskbar and alt-tab: two windows are told apart by
    // their title, and the state in front of it reads first when the tail is
    // cut off. A long first line is cut here rather than left to the taskbar,
    // and never inside a utf-8 sequence.
    if (ui::InChat())
    {
        std::string name = chat::SessionTitle();
        if (name.size() > 48)
        {
            size_t cut = 48;
            while (cut > 0 && ((unsigned char)name[cut] & 0xC0) == 0x80) cut--;
            name.resize(cut);
            // Back up to the last whole word, so the cut doesn't show half of
            // one, then drop punctuation it leaves dangling.
            size_t sp = name.find_last_of(' ');
            if (sp != std::string::npos && sp > 24) name.resize(sp);
            size_t keep = name.find_last_not_of(" .,;:-");
            name.resize(keep == std::string::npos ? 0 : keep + 1);
            name += "...";
        }
        if (!name.empty()) title += "  -  " + name;
    }
    if (title != titled)
    {
        wchar_t w[96];
        ::MultiByteToWideChar(CP_UTF8, 0, title.c_str(), -1, w, 96);
        ::SetWindowTextW(g_hwnd, w);
        titled = title;
    }
}
// called from WM_SIZE while the user drags an edge.
static void RenderFrame()
{
    if (g_inFrame) return;
    g_inFrame = true;

    // Grow / shrink to what the UI wants, around a fixed centre. The centre is
    // re-read whenever the size is settled, so a drag moves it; while the size
    // is changing it stays put, so rounding can't walk the window sideways.
    {
        // Back from a maximised chat: the launcher has one fixed size, so come
        // out of the snap first and let the loop below size it.
        if (::IsZoomed(g_hwnd) && !ui::Resizable()) ::ShowWindow(g_hwnd, SW_RESTORE);
        float tw = 0.0f, th = 0.0f;
        ui::WindowSize(&tw, &th);
        RECT rc; ::GetWindowRect(g_hwnd, &rc);
        int cw = rc.right - rc.left, ch = rc.bottom - rc.top;
        int nw = (int)(tw * g_uiScale + 0.5f), nh = (int)(th * g_uiScale + 0.5f);   // the UI asks in 96-dpi units
        // While maximised Windows owns the size; WM_SIZE still resizes the
        // swap chain, and a restore hands the old rect back to this loop.
        if (g_sizing || ::IsZoomed(g_hwnd)) {} // the user is dragging an edge, or snapped
        else if (nw == cw && nh == ch)
        {
            g_anchorX = (rc.left + rc.right) * 0.5f;
            g_anchorY = (rc.top + rc.bottom) * 0.5f;
        }
        else
        {
            int nx = (int)floorf(g_anchorX - nw * 0.5f + 0.5f);
            int ny = (int)floorf(g_anchorY - nh * 0.5f + 0.5f);
            MONITORINFO mi = { sizeof(mi) };
            ::GetMonitorInfoW(::MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
            if (nx + nw > mi.rcWork.right)  nx = mi.rcWork.right - nw;
            if (ny + nh > mi.rcWork.bottom) ny = mi.rcWork.bottom - nh;
            if (nx < mi.rcWork.left) nx = mi.rcWork.left;
            if (ny < mi.rcWork.top)  ny = mi.rcWork.top;
            g_selfResize = true;
            ::SetWindowPos(g_hwnd, nullptr, nx, ny, nw, nh, SWP_NOZORDER | SWP_NOACTIVATE);
            g_selfResize = false;
        }
    }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();

    // Lay out in 96-dpi units and let the framebuffer carry the monitor's
    // density. imgui bakes the fonts at that factor on its own (1.92), and the
    // dx11 backend maps the logical viewport onto the real one.
    if (g_uiScale != 1.0f)
    {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(io.DisplaySize.x / g_uiScale, io.DisplaySize.y / g_uiScale);
        io.DisplayFramebufferScale = ImVec2(g_uiScale, g_uiScale);
    }

    ImGui::NewFrame();
    velo::NewFrame();

    ui::Draw();

    ImGui::Render();
    const float clear[4] = { 0.035f, 0.035f, 0.035f, 1.0f };
    g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_context->ClearRenderTargetView(g_rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    if (ui::WantsSnapshot()) MakeBlurSnapshot();

    g_swapChain->Present(1, 0);

    g_inFrame = false;
}

static int Run()
{
    // Per-monitor v2 before any window exists. Without it Windows bitmap-stretches
    // the whole app at anything above 100%, which is the blur this had.
    ImGui_ImplWin32_EnableDpiAwareness();

    // One launcher per session. A second copy would fight the first over
    // settings.txt and over the agent's session files, so it just brings the
    // first one forward.
    HANDLE one = ::CreateMutexW(nullptr, FALSE, L"Local\\abliterated.cli.single");
    if (one && ::GetLastError() == ERROR_ALREADY_EXISTS)
    {
        // By class, not by title: the title carries the state ("- working",
        // "- needs you"), so matching the idle one would find nothing exactly
        // when a second click is most likely.
        if (HWND prev = ::FindWindowW(L"abliterated_cli", nullptr))
        {
            ::ShowWindow(prev, SW_RESTORE);
            ::SetForegroundWindow(prev);
        }
        ::CloseHandle(one);
        return 0;
    }

    // --frames N: render N frames then quit (automated captures).
    int frameLimit = 0;
    for (int i = 1; i < __argc && __wargv; i++)
        if (wcscmp(__wargv[i], L"--frames") == 0 && i + 1 < __argc) frameLimit = _wtoi(__wargv[i + 1]);

    HICON hAppIcon = ::LoadIconW(::GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP));
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC | CS_DROPSHADOW, WndProc, 0L, 0L,
                       ::GetModuleHandleW(nullptr), hAppIcon, ::LoadCursorW(nullptr, IDC_ARROW),
                       nullptr, nullptr, L"abliterated_cli", hAppIcon };
    ::RegisterClassExW(&wc);

    // Density of the monitor this opens on. ABL_UI_SCALE overrides it — that's how
    // the 125/150/200% rendering gets checked without a second screen.
    g_uiScale = ImGui_ImplWin32_GetDpiScaleForMonitor(::MonitorFromWindow(nullptr, MONITOR_DEFAULTTOPRIMARY));
    if (g_uiScale <= 0.0f) g_uiScale = 1.0f;
    wchar_t scaleEnv[32] = {};
    if (::GetEnvironmentVariableW(L"ABL_UI_SCALE", scaleEnv, 32) > 0)
    {
        float s = (float)_wtof(scaleEnv);
        if (s >= 0.5f && s <= 4.0f) g_uiScale = s;
    }

    // Settings first: the window opens where it was left, and the folder the
    // launcher shows comes from here too.
    LoadSettings();

    RECT wa;
    ::SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int ww = (int)(kW * g_uiScale + 0.5f), wh = (int)(kH * g_uiScale + 0.5f);
    int x = wa.left + ((wa.right - wa.left) - ww) / 2;
    int y = wa.top + ((wa.bottom - wa.top) - wh) / 2;
    {
        // The last spot, pulled back onto whichever monitor it was on (that
        // screen may be gone, or the layout may have changed under it).
        const ui::Settings& s = ui::GetSettings();
        if (s.winPos)
        {
            MONITORINFO mi = { sizeof(mi) };
            POINT pt = { s.winX, s.winY };
            ::GetMonitorInfoW(::MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
            x = s.winX; y = s.winY;
            if (x + ww > mi.rcWork.right)  x = mi.rcWork.right - ww;
            if (y + wh > mi.rcWork.bottom) y = mi.rcWork.bottom - wh;
            if (x < mi.rcWork.left) x = mi.rcWork.left;
            if (y < mi.rcWork.top)  y = mi.rcWork.top;
        }
    }
    g_anchorX = (float)x + ww * 0.5f;
    g_anchorY = (float)y + wh * 0.5f;

    g_hwnd = ::CreateWindowExW(WS_EX_APPWINDOW | WS_EX_LAYERED, wc.lpszClassName, L"OKJailbreak",
                               WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU,
                               x, y, ww, wh, nullptr, nullptr, wc.hInstance, nullptr);
    ::SetLayeredWindowAttributes(g_hwnd, 0, 0, LWA_ALPHA);

    // Square corners: Windows 11 would otherwise round them.
    DWORD corner = 1;   // DWMWCP_DONOTROUND
    ::DwmSetWindowAttribute(g_hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner, sizeof(corner));

    if (!CreateDevice(g_hwnd))
    {
        CleanupDevice();
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }
    ::ShowWindow(g_hwnd, SW_SHOWDEFAULT);
    ::UpdateWindow(g_hwnd);
    ::DragAcceptFiles(g_hwnd, TRUE);   // enables WM_DROPFILES for image attachments

    ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;

    ImFont* body = AddFont(L"fonts\\Poppins-Medium.ttf", true, 15.0f, "C:\\Windows\\Fonts\\segoeui.ttf", L"segoeui.ttf", true);
    ImFont* mono = AddFont(L"CascadiaMono.ttf", false, 13.0f, "C:\\Windows\\Fonts\\consola.ttf", L"consola.ttf", true);
    ImFont* semi = AddFont(L"fonts\\Poppins-SemiBold.ttf", true, 15.0f, "C:\\Windows\\Fonts\\seguisb.ttf", L"segoeui.ttf", true);
    ui::SetFonts(body, mono, mono, semi);
    velo::LoadIcons();                  // Lucide, embedded in velo; after the text fonts

    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplWin32_SetDpiScale(g_uiScale);
    ImGui_ImplDX11_Init(g_device, g_context);

    velo::Apply(velo::Preset::Okbro);
    velo::ApplyToImGuiStyle();
    // every animation in the ui reads this one flag, and the setting is the
    // user's: snapped, or eased.
    velo::theme().Animations = !ui::GetSettings().reduceMotion;

    if (!ui::GetSettings().folder[0])
    {
        wchar_t home[MAX_PATH] = {};
        if (::GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH))
            ::WideCharToMultiByte(CP_UTF8, 0, home, -1, ui::GetSettings().folder, (int)sizeof(ui::GetSettings().folder), nullptr, nullptr);
    }
    ui::Host host;
    host.Minimize = HostMinimize;
    host.ToggleMaximize = HostToggleMaximize;
    host.IsMaximized = HostIsMaximized;
    host.Close = HostClose;
    host.OpenUrl = HostOpenUrl;
    host.PickFolder = HostPickFolder;
    host.ImageTexture = HostImageTexture;
 host.BackgroundTexture = HostBackgroundTexture;
 host.PickImage = HostPickImage;
    host.SaveFile = HostSaveFile;
    ui::SetHost(host);

    int frame = 0;
    while (g_running)
    {
        MSG msg;
        while (::PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE))
        {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) g_running = false;
        }
        if (!g_running) break;

        // Minimised: nothing to draw, so don't spin. The agent's stream still
        // has to move, or a turn that ends behind the taskbar never lands.
        if (::IsIconic(g_hwnd)) { chat::Pump(); AttentionTick(); ::Sleep(50); continue; }

        // Window fade: in on open, out on close, then actually close.
        float dt = io.DeltaTime > 0.0f ? io.DeltaTime : 1.0f / 60.0f;
        g_alpha += (g_closing ? -dt / 0.15f : dt / 0.22f);
        if (g_alpha > 1.0f) g_alpha = 1.0f;
        if (g_closing && g_alpha <= 0.0f) { ::DestroyWindow(g_hwnd); g_closing = false; continue; }
        ::SetLayeredWindowAttributes(g_hwnd, 0, (BYTE)(255.0f * (g_alpha < 0.0f ? 0.0f : g_alpha)), LWA_ALPHA);

        RenderFrame();
        AttentionTick();

        // Persist while running, not only on the way out. SaveSettings() is a
        // no-op until the text changes, so this is a memcmp most of the time.
        RememberWindowPos();
        if ((frame % 20) == 0) SaveSettings();

        frame++;
        if (frameLimit > 0 && frame >= frameLimit) break;
    }

    // End the Claude session: EOF on its stdin, then give it a moment to save
    // its session file before the job kills whatever's left.
    chat::Stop();
    for (DWORD t0 = ::GetTickCount(); chat::Get().running && ::GetTickCount() - t0 < 3500; )
    {
        chat::Pump();
        ::Sleep(20);
    }

    RememberWindowPos();
    SaveSettings();
    if (one) ::CloseHandle(one);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDevice();
    if (::IsWindow(g_hwnd)) ::DestroyWindow(g_hwnd);
    ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}

// WinMain, not main: a console-subsystem build would pop a cmd window beside it.
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    return Run();
}
