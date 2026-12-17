#include "stdafx.h"

#include "Common.h"
#include "ShaderManager.h"
#include "Lang.h"
#include <fstream>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <deque>
#include <condition_variable>
#include <thread>
#include <map>
#include <sstream>
#include "ini.h"
#include "Lang.h"
#include "EmitterIni.h"
#include <tlhelp32.h>
#include <dwmapi.h>

// Settings files are written by a thread of their own: a click in the HUD that saves (Nbeam.app.cfg or the profile) no longer blocks the
// render thread while the file is written (up to ~20 ms: the BFI / 3D flashed and the glasses lost step on some clicks). Writes of the
// same file are merged (only the newest is written). Reading a settings file first waits for the writes still pending.
namespace
{
struct IniWriter
{
    std::mutex                                        m;
    std::condition_variable                           cv;
    std::map<std::wstring, mINI::INIStructure>        pending;
    int                                               busy { 0 };
    bool                                              stop { false };
    std::thread                                       t;
    IniWriter()
    {
        t = std::thread([this]() {
            for(;;)
            {
                std::map<std::wstring, mINI::INIStructure> work;
                {
                    std::unique_lock<std::mutex> l(m);
                    cv.wait(l, [&] { return stop || !pending.empty(); });
                    if(pending.empty())
                        return; // (stop)
                    work.swap(pending);
                    busy++;
                }
                for(auto& w : work)
                {
                    try
                    {
                        mINI::INIFile f(std::filesystem::path(w.first));
                        f.write(w.second);
                    }
                    catch(...)
                    { }
                }
                {
                    std::lock_guard<std::mutex> l(m);
                    busy--;
                }
                cv.notify_all();
            }
        });
    }
    ~IniWriter()
    {
        {
            std::lock_guard<std::mutex> l(m);
            stop = true;
        }
        cv.notify_all();
        if(t.joinable())
            t.join(); // (what is pending is written first)
    }
};
IniWriter& Writer()
{
    static IniWriter w;
    return w;
}
void WriteIniAsync(const std::filesystem::path& p, const mINI::INIStructure& ini)
{
    auto& w = Writer();
    {
        std::lock_guard<std::mutex> l(w.m);
        w.pending[p.wstring()] = ini;
    }
    w.cv.notify_all();
}
void FlushIniWrites()
{
    auto&                        w = Writer();
    std::unique_lock<std::mutex> l(w.m);
    w.cv.wait_for(l, std::chrono::seconds(3), [&] { return w.pending.empty() && w.busy == 0; });
}
} // namespace

#define LOAD_BOOL(ini, var) var = ini.has(#var) ? ini.get(#var) == "1" : var;
// A value of a profile that is not a number (edited by hand, damaged file) leaves its field as it was: the rest of the profile is still read.
// A float that is not finite (nan, inf) is refused too: clamp() lets a NaN through.
static bool ParseInt(const std::string& t, int& out)
{
    try { out = std::stoi(t); return true; } catch(...) { return false; }
}
static bool ParseFloat(const std::string& t, float& out)
{
    try
    {
        const float v = std::stof(t);
        if(!std::isfinite(v))
            return false;
        out = v;
        return true;
    }
    catch(...) { return false; }
}
#define LOAD_INT(ini, var) { int v_; if(ini.has(#var) && ParseInt(ini.get(#var), v_)) var = v_; }

#define SAVE_VERSION(ini) ini["version"] = "2";
#define SAVE_BOOL(ini, var) ini[#var] = var ? "1" : "0";
#define SAVE_INT(ini, var) ini[#var] = std::to_string(var);

#define ACTIVE_PROFILE_FILE "Nbeam3DVision.profile.txt"

namespace Nbeam
{
static std::mutex& MonitorsMutex()
{
    static std::mutex m;
    return m;
}

static std::string Narrow(const std::wstring& w)
{
    if(w.empty())
        return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

static std::wstring Widen(const std::string& s)
{
    if(s.empty())
        return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

std::string Options::ProcessNameOfWindow(HWND hWnd)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(hWnd, &pid);
    if(!pid)
        return std::string();
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if(!process)
        return std::string();
    wchar_t path[MAX_PATH * 2] = {};
    DWORD   size               = MAX_PATH * 2;
    std::string result;
    if(QueryFullProcessImageNameW(process, 0, path, &size))
    {
        std::wstring p(path, size);
        const auto   slash = p.find_last_of(L"\\/");
        if(slash != std::wstring::npos)
            p = p.substr(slash + 1);
        for(auto& c : p)
            c = (wchar_t)towlower(c);
        result = Narrow(p);
    }
    CloseHandle(process);
    return result;
}

namespace
{
struct FindCtx
{
    const Options* options;
    std::string    process;
    std::wstring   title;
    HWND           best { 0 };
    int            bestScore { -1 };
};

BOOL CALLBACK FindProc(HWND hWnd, LPARAM lParam)
{
    auto* c = (FindCtx*)lParam;
    if(hWnd == c->options->outputWindow || !IsWindowVisible(hWnd) || GetWindow(hWnd, GW_OWNER) != NULL)
        return TRUE;
    wchar_t title[256] = {};
    if(!GetWindowTextW(hWnd, title, 255))
        return TRUE;
    if(Options::ProcessNameOfWindow(hWnd) != c->process)
        return TRUE;
    RECT r {};
    GetWindowRect(hWnd, &r);
    const long area  = (r.right - r.left) * (r.bottom - r.top);
    int        score = (std::wstring(title) == c->title ? 1 << 30 : 0) + (int)(std::min)(area / 64, 1L << 20);
    if(score > c->bestScore)
    {
        c->bestScore = score;
        c->best      = hWnd;
    }
    return TRUE;
}
} // namespace

// the profile given to a program added to the detections ("Profile when a program is added" of the global settings), if it still exists
std::string Options::ProfileForNewProgram() const
{
    std::error_code ec;
    if(profileOnAdd.empty() || !std::filesystem::exists(ProfilesDir() / profileOnAdd, ec))
        return std::string();
    return profileOnAdd;
}

std::string Options::NormalizeExeName(const std::string& text)
{
    std::string t = text;
    while(!t.empty() && (t.back() == ' ' || t.back() == '"' || t.back() == '\t'))
        t.pop_back();
    size_t b = 0;
    while(b < t.size() && (t[b] == ' ' || t[b] == '"' || t[b] == '\t'))
        b++;
    t = t.substr(b);
    const auto slash = t.find_last_of("\\/");
    if(slash != std::string::npos)
        t = t.substr(slash + 1);
    for(auto& c : t)
        c = (char)tolower((unsigned char)c);
    return t;
}

bool Options::ProcessRect(RECT& r) const
{
    if(!outputOnProcess || !captureWindow || !IsWindow(captureWindow) || IsIconic(captureWindow))
        return false;
    // the game only: the client area of its window (the title bar and the borders stay visible and usable, and are not captured)
    RECT  cr {};
    POINT o { 0, 0 };
    if(GetClientRect(captureWindow, &cr) && ClientToScreen(captureWindow, &o) && cr.right >= 64 && cr.bottom >= 64)
        r = RECT { o.x, o.y, o.x + cr.right, o.y + cr.bottom };
    else if(DwmGetWindowAttribute(captureWindow, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(RECT)) != S_OK && !GetWindowRect(captureWindow, &r))
        return false;
    return r.right - r.left >= 64 && r.bottom - r.top >= 64;
}

namespace
{
// The log is written by a thread of its own: callers (the render thread included) only format
// the text and queue it. Opening the file, flushing it and looking up the foreground program
// (OpenProcess) can take several milliseconds, which would delay a frame.
struct LsLogLine
{
    SYSTEMTIME st;
    HWND       fg;
    char       msg[1000];
};
struct LsLogState
{
    std::mutex               mtx;
    std::condition_variable  cv;
    std::vector<LsLogLine>   queue;
    std::thread              worker;
    bool                     stop = false;
};

LsLogState& LsLogGet();

void LsLogWriter(LsLogState* st)
{
    FILE* f       = nullptr;
    long  written = 0;
    for(;;)
    {
        std::vector<LsLogLine> batch;
        bool                   last = false;
        {
            std::unique_lock<std::mutex> lock(st->mtx);
            st->cv.wait(lock, [st] { return st->stop || !st->queue.empty(); });
            batch.swap(st->queue);
            last = st->stop;
        }
        for(const LsLogLine& l : batch)
        {
            if(written > 256 * 1024 || !g_logEnabled)
                break;
            if(!f)
            {
                const std::wstring p = Options::LogFile(L"Nbeam_ls.log").wstring();
                if(_wfopen_s(&f, p.c_str(), L"ab") != 0)
                    f = nullptr;
                if(!f)
                {
                    written = 1 << 30; // cannot write here: never try again
                    break;
                }
            }
            // the program in front, to see who has the focus
            char fgName[64] = "-";
            if(l.fg)
            {
                const std::string n = Options::ProcessNameOfWindow(l.fg);
                if(!n.empty())
                    snprintf(fgName, sizeof(fgName), "%s", n.c_str());
            }
            written += fprintf(f, "%02d:%02d:%02d.%03d [fg=%s] %s\r\n", l.st.wHour, l.st.wMinute, l.st.wSecond, l.st.wMilliseconds, fgName, l.msg);
        }
        if(f)
        {
            fclose(f); // (closed after each batch: the file can be deleted at any time, see DeleteEventLogs)
            f = nullptr;
        }
        if(last)
            return;
    }
}

void LsLogStop()
{
    LsLogState& s = LsLogGet();
    {
        std::lock_guard<std::mutex> lock(s.mtx);
        s.stop = true;
    }
    s.cv.notify_all();
    if(s.worker.joinable())
        s.worker.join(); // the last lines (a restart, a crash report) reach the file
}

LsLogState& LsLogGet()
{
    static LsLogState* s = []
    {
        auto* p   = new LsLogState();
        p->worker = std::thread(LsLogWriter, p);
        std::atexit(LsLogStop);
        return p;
    }();
    return *s;
}
} // namespace

void LsLogFlush()
{
    LsLogStop();
}

std::atomic<long long> g_desyncRequestQpc { 0 };
std::atomic<bool>      g_logEnabled { true };


namespace
{
std::mutex                                  s_recentMtx;
std::deque<std::pair<ULONGLONG, std::string>> s_recent; // (tick, line)
}


void DeleteEventLogs()
{
    {
        LsLogState&                 st = LsLogGet();
        std::lock_guard<std::mutex> l(st.mtx);
        st.queue.clear();
    }
    {
        std::lock_guard<std::mutex> l(s_recentMtx);
        s_recent.clear();
    }
    for(const wchar_t* name : { L"Nbeam_ls.log", L"Nbeam_desync.log", L"Nbeam_crash.txt", L"Nbeam_emitter_input.log" })
    {
        DeleteFileW((Options::ExeDir() / L"log" / name).c_str());
        DeleteFileW((Options::ExeDir() / name).c_str()); // (a file left by an older version, next to the exe)
    }
    RemoveDirectoryW((Options::ExeDir() / L"log").c_str()); // (only when it is empty)
}

std::vector<std::string> LsLogRecent(int ms)
{
    std::vector<std::string> out;
    const ULONGLONG          now = GetTickCount64();
    std::lock_guard<std::mutex> l(s_recentMtx);
    for(const auto& r : s_recent)
        if(now - r.first <= (ULONGLONG)ms)
            out.push_back(r.second);
    return out;
}

void LsLog(const char* fmt, ...)
{
    if(!g_logEnabled)
        return;
    LsLogLine l;
    GetLocalTime(&l.st);
    l.fg = GetForegroundWindow();
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(l.msg, sizeof(l.msg), fmt, ap);
    va_end(ap);
    {
        char head[32];
        snprintf(head, sizeof(head), "%02d:%02d:%02d.%03d ", l.st.wHour, l.st.wMinute, l.st.wSecond, l.st.wMilliseconds);
        const ULONGLONG             now = GetTickCount64();
        std::lock_guard<std::mutex> rl(s_recentMtx);
        s_recent.emplace_back(now, std::string(head) + l.msg);
        while(!s_recent.empty() && now - s_recent.front().first > 6000)
            s_recent.pop_front();
    }
    LsLogState& s = LsLogGet();
    {
        std::lock_guard<std::mutex> lock(s.mtx);
        if(s.stop || s.queue.size() > 2000)
            return;
        s.queue.push_back(l);
    }
    s.cv.notify_one();
}

bool Options::IsScalerExe(const std::string& pathOrName)
{
    return NormalizeExeName(pathOrName) == "losslessscaling.exe";
}

// The scaling layer of Lossless Scaling: a visible window that stays on top and covers at least 90% of one screen (its settings window
// is a normal window and never does). Title not needed: the layer usually has none.
bool Options::IsScalerLayer(HWND hWnd)
{
    if(!hWnd || !IsWindow(hWnd) || !IsWindowVisible(hWnd) || IsIconic(hWnd))
        return false;
    // always on top, or at least without a title bar (a maximised settings window has one)
    if(!(GetWindowLongW(hWnd, GWL_EXSTYLE) & WS_EX_TOPMOST) && (GetWindowLongW(hWnd, GWL_STYLE) & WS_CAPTION) == WS_CAPTION)
        return false;
    DWORD cloaked = 0;
    if(SUCCEEDED(DwmGetWindowAttribute(hWnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return false;
    RECT r {};
    if(!GetWindowRect(hWnd, &r))
        return false;
    HMONITOR    mon = MonitorFromWindow(hWnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi {};
    mi.cbSize = sizeof(mi);
    if(!mon || !GetMonitorInfo(mon, &mi))
        return false;
    RECT inter {};
    if(!IntersectRect(&inter, &r, &mi.rcMonitor))
        return false;
    const double mArea = (double)(mi.rcMonitor.right - mi.rcMonitor.left) * (double)(mi.rcMonitor.bottom - mi.rcMonitor.top);
    const double iArea = (double)(inter.right - inter.left) * (double)(inter.bottom - inter.top);
    return mArea > 0 && iArea >= mArea * 0.9;
}

namespace
{
struct ScalerCtx
{
    const Options*            options;
    const std::vector<DWORD>* pids; // NULL = by process name
    HWND                      best { 0 };
    long                      bestArea { -1 };
};

BOOL CALLBACK ScalerProc(HWND hWnd, LPARAM lParam)
{
    auto* c = (ScalerCtx*)lParam;
    if(hWnd == c->options->outputWindow || !Options::IsScalerLayer(hWnd))
        return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(hWnd, &pid);
    if(c->pids)
    {
        if(std::find(c->pids->begin(), c->pids->end(), pid) == c->pids->end())
            return TRUE;
    }
    else if(!Options::IsScalerExe(Options::ProcessNameOfWindow(hWnd)))
        return TRUE;
    RECT r {};
    GetWindowRect(hWnd, &r);
    const long area = (r.right - r.left) * (r.bottom - r.top);
    if(area > c->bestArea)
    {
        c->bestArea = area;
        c->best     = hWnd;
    }
    return TRUE;
}
} // namespace

HWND Options::FindCaptureWindow() const
{
    if(captureProcess.empty())
        return NULL;
    if(IsScalerExe(captureProcess))
    {
        // Lossless Scaling: its scaling layer (nothing while it is not scaling: the settings window is not captured)
        ScalerCtx sc;
        sc.options = this;
        sc.pids    = nullptr;
        EnumWindows(ScalerProc, (LPARAM)&sc);
        return sc.best;
    }
    FindCtx ctx;
    ctx.options = this;
    ctx.process = captureProcess;
    ctx.title   = Widen(captureTitle);
    EnumWindows(FindProc, (LPARAM)&ctx);
    return ctx.best;
}

void Options::BringToForeground(HWND hWnd)
{
    if(!hWnd || !IsWindow(hWnd))
        return;
    if(IsScalerExe(ProcessNameOfWindow(hWnd)))
        return; // Lossless Scaling's layer is never activated: the game keeps the focus and its input
    if(IsIconic(hWnd))
        ShowWindow(hWnd, SW_RESTORE);
    HWND  fg  = GetForegroundWindow();
    DWORD ft  = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    DWORD me  = GetCurrentThreadId();
    const bool attach = ft && ft != me;
    if(attach)
        AttachThreadInput(me, ft, TRUE);
    SetForegroundWindow(hWnd);
    BringWindowToTop(hWnd);
    if(attach)
        AttachThreadInput(me, ft, FALSE);
}

const char* Options::HotkeyActionName(int id)
{
    switch(id)
    {
    case HOTKEY_TOGGLEUI: return "Toggle UI";
    case HOTKEY_RESTART: return "Restart";
    case HOTKEY_QUIT: return "Quit";
    case HOTKEY_SWAPEYES: return "Swap eyes";
    case HOTKEY_EFFECTS: return "Show/Hide effects";
    case HOTKEY_ADDEXE: return "Add the program to the profiles";
    case HOTKEY_SUBFRAMES_DEC: return "SubFrames -";
    case HOTKEY_SUBFRAMES_INC: return "SubFrames +";
    case HOTKEY_CLEAR_DEC: return "Clear frames -";
    case HOTKEY_CLEAR_INC: return "Clear frames +";
    case HOTKEY_SYNCOFFSET_DEC: return "Sync offset -";
    case HOTKEY_SYNCOFFSET_INC: return "Sync offset +";
    case HOTKEY_DURATION_DEC: return "Open duration -";
    case HOTKEY_DURATION_INC: return "Open duration +";
    }
    return "";
}

std::string Options::HotkeyText(const Hotkey& h)
{
    if(!h.vk)
        return Tr("None");
    std::string s;
    if(h.mods & MOD_CONTROL)
        s += "Ctrl+";
    if(h.mods & MOD_ALT)
        s += "Alt+";
    if(h.mods & MOD_SHIFT)
        s += "Shift+";
    if(h.mods & MOD_WIN)
        s += "Win+";
    char name[64] {};
    UINT scan = MapVirtualKeyA(h.vk, MAPVK_VK_TO_VSC);
    LONG lp   = (LONG)(scan << 16);
    switch(h.vk) // extended keys need bit 24 for a correct name
    {
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_PRIOR: case VK_NEXT: case VK_END: case VK_HOME: case VK_INSERT: case VK_DELETE:
        lp |= 1 << 24;
    }
    if(GetKeyNameTextA(lp, name, sizeof(name)) > 0)
        s += name;
    else
        s += "VK" + std::to_string(h.vk);
    return s;
}

bool Options::RegisterHotkey(int id) const
{
    if(id < 0 || id >= HOTKEY_COUNT || !hotkeys[id].vk || !outputWindow)
        return false;
    // Not registered with RegisterHotKey on purpose: that would swallow the key (pressing "M" would no longer type "M").
    // Hotkeys are detected by keyboard polling (HotkeyPoll / AdjustPoll) and the keystroke still reaches the other program.
    UnregisterHotKey(outputWindow, id);
    hotkeyOk[id] = false;
    return false;
}

void Options::UnregisterHotkey(int id) const
{
    if(id >= 0 && id < HOTKEY_COUNT && outputWindow)
    {
        UnregisterHotKey(outputWindow, id);
        hotkeyOk[id] = false;
    }
}

std::filesystem::path Options::ExeDir()
{
    wchar_t path[MAX_PATH] {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return std::filesystem::path(path).parent_path();
}

std::filesystem::path Options::ProfilesDir()
{
    return ExeDir() / "Profils";
}

std::filesystem::path Options::LogFile(const wchar_t* name)
{
    const auto dir = ExeDir() / L"log";
    CreateDirectoryW(dir.c_str(), nullptr); // (already there: nothing happens)
    return dir / name;
}

static bool s_firstRun = false;

bool Options::FirstRun()
{
    return s_firstRun;
}

void Options::EnsureProfilesDir()
{
    std::error_code ec;
    const auto      dir = ProfilesDir();
    if(std::filesystem::create_directories(dir, ec))
        s_firstRun = true;
    // profiles of earlier versions were next to the exe: moved once (imgui.ini stays where it is)
    try
    {
        std::vector<std::filesystem::path> old;
        for(const auto& e : std::filesystem::directory_iterator(ExeDir(), ec))
        {
            if(!e.is_regular_file() || e.path().extension() != ".ini")
                continue;
            std::string lower = e.path().filename().string();
            for(auto& c : lower)
                c = (char)tolower((unsigned char)c);
            if(lower != "imgui.ini")
                old.push_back(e.path());
        }
        for(const auto& p : old)
            if(!std::filesystem::exists(dir / p.filename(), ec))
                std::filesystem::rename(p, dir / p.filename(), ec);
    }
    catch(...)
    { }
}

std::vector<std::string> Options::ListProfiles()
{
    std::vector<std::string> list;
    try
    {
        for(const auto& e : std::filesystem::directory_iterator(ProfilesDir()))
        {
            if(!e.is_regular_file() || e.path().extension() != ".ini")
                continue;
            auto name = e.path().filename().string();
            std::string lower = name;
            for(auto& c : lower)
                c = (char)tolower((unsigned char)c);
            if(lower == "imgui.ini")
                continue;
            list.push_back(name);
        }
    }
    catch(...)
    { }
    std::sort(list.begin(), list.end());
    return list;
}

#define LANGUAGE_FILE "Nbeam3DVision.language.txt"

// path of a settings file next to the exe; a file left by the previous name is renamed once
static std::filesystem::path DataFile(const char* name, const char* legacyName)
{
    const auto      dir = Options::ExeDir();
    std::error_code ec;
    if(!std::filesystem::exists(dir / name, ec) && std::filesystem::exists(dir / legacyName, ec))
        std::filesystem::rename(dir / legacyName, dir / name, ec);
    return dir / name;
}

void Options::SaveLanguage(int lang)
{
    try
    {
        std::ofstream f(DataFile(LANGUAGE_FILE, "ShaderBeam.language.txt"), std::ios::trunc);
        f << (lang == LANG_EN ? "en" : "fr") << "\n";
    }
    catch(...)
    { }
}

void Options::InitProfile()
{
    try
    {
        std::ifstream lf(DataFile(LANGUAGE_FILE, "ShaderBeam.language.txt"));
        std::string   code;
        if(lf && std::getline(lf, code))
            SetLanguage(code.rfind("en", 0) == 0 ? LANG_EN : LANG_FR);
    }
    catch(...)
    { }
    EnsureProfilesDir();
    // no profile at all (first start): Defaut.ini is created as the example profile
    try
    {
        if(ListProfiles().empty())
        {
            // example profile written at the very first start (what is not listed keeps its program default: hotkeys are global, the
            // screens are picked at run time, the AI settings only matter with the 2D to 3D source)
            static const char* kDefaultProfile = R"INI([settings]
version=2
remembersettings=1
shaderprofileno=1
captureadapterno=0
shaderadapterno=0
capturedisplayno=0
shaderdisplayno=0
capturemethod=0
splitscreen=0
hardwaresrgb=0
monitortype=1
usehdr=1
maxqueuedframes=0
tearingline=0
framebuffer=0
subframessetting=2
subframesmode=0
lowsubframes=10
lowfpsmode=0
autointerval=0.000000
outputonprocess=0
[emitter]
sourceformat=0
syncauto=1
syncoffsetus=260
swapeyes=1
comportno=-1
nvopendurationus=5785.000000
)INI";
            std::ofstream      df(ProfilesDir() / "Defaut.ini", std::ios::binary);
            df << kDefaultProfile;
            df.close();
            profileFile = "Defaut.ini";
            RememberProfile();
        }
    }
    catch(...)
    { }
    try
    {
        std::ifstream f(DataFile(ACTIVE_PROFILE_FILE, "ShaderBeam.profile.txt"));
        std::string   name;
        if(f && std::getline(f, name))
        {
            while(!name.empty() && (name.back() == '\r' || name.back() == ' '))
                name.pop_back();
            // plain file name only, and it must still exist
            if(!name.empty() && name.find_first_of("\\/:") == std::string::npos && std::filesystem::exists(ProfilesDir() / name))
                profileFile = name;
        }
    }
    catch(...)
    { }
    LoadApp();
    // The desktop settings (no detected program): their own file. Made once from what the desktop used before this version: the old
    // "Default profile", or else the profile that was active.
    try
    {
        const auto desk = ProfilesDir() / DESKTOP_SETTINGS;
        if(!std::filesystem::exists(desk))
        {
            const std::string from = !defaultProfile.empty() && std::filesystem::exists(ProfilesDir() / defaultProfile) ? defaultProfile : profileFile;
            if(!from.empty() && std::filesystem::exists(ProfilesDir() / from))
                std::filesystem::copy_file(ProfilesDir() / from, desk);
        }
    }
    catch(...)
    { }
    defaultProfile.clear();
    profileFile = DESKTOP_SETTINGS; // Nbeam always starts on the desktop settings
}

// [hotkeys] "mods,vk" ("0,0" = no shortcut), keyed by the action name
template<class Section> void Options::ReadHotkeys(Section& hk)
{
    for(int id = 0; id < HOTKEY_COUNT; id++)
    {
        if(!hk.has(HotkeyActionName(id)))
            continue;
        unsigned m = 0, v = 0;
        if(sscanf_s(hk.get(HotkeyActionName(id)).c_str(), "%u,%u", &m, &v) == 2 && v < 255)
        {
            hotkeys[id].mods = v ? (m & 0xF) : 0;
            hotkeys[id].vk   = v;
        }
    }
    // the HUD and the effects must always be reachable
    Options defaults;
    for(int id : { HOTKEY_TOGGLEUI, HOTKEY_EFFECTS })
        if(!hotkeys[id].vk)
            hotkeys[id].mods = defaults.hotkeys[id].mods, hotkeys[id].vk = defaults.hotkeys[id].vk;
}

#define APP_FILE "Nbeam.app.cfg"
#define AUTOSTART_VALUE L"Nbeam3DVision"

void Options::LoadApp()
{
    try
    {
        mINI::INIFile      file(ExeDir() / APP_FILE);
        mINI::INIStructure ini;
        FlushIniWrites();
        if(!file.read(ini))
            return;
        if(ini.has("app"))
        {
            auto& a = ini["app"];
            LOAD_BOOL(a, startWithWindows)
            LOAD_BOOL(a, startMinimized)
            LOAD_BOOL(a, keepAudio)
            LOAD_BOOL(a, runAsAdmin)
            LOAD_BOOL(a, closeMinimizes)
            LOAD_BOOL(a, saveLog)
            g_logEnabled = saveLog;
            if(!saveLog)
                DeleteEventLogs(); // (a log left by an older start)
            LOAD_INT(a, fpsCapDefault)
            fpsCapDefault = std::clamp(fpsCapDefault, 0, 3);
            LOAD_INT(a, rlFpsLimit)
            rlFpsLimit = rlFpsLimit == 0 ? 0 : std::clamp(rlFpsLimit, 30, 1000);
            LOAD_INT(a, dcFpsLimit)
            dcFpsLimit = std::clamp(dcFpsLimit, 0, 1000);
            fpsLimitDefault = dcFpsLimit ? dcFpsLimit : rlFpsLimit; // (before the unified frame limit)
            LOAD_INT(a, fpsLimitDefault)
            fpsLimitDefault = std::clamp(fpsLimitDefault, 0, 1000);
            LOAD_INT(a, ufoSpeed)
            ufoSpeed = std::clamp(ufoSpeed, 0, 7680);
            LOAD_INT(a, carSize)
            carSize = std::clamp(carSize, 25, 200);
            if(a.has("testBg"))
            {
                const std::string v = a.get("testBg");
                float             c[3] {};
                if(sscanf_s(v.c_str(), "%f,%f,%f", &c[0], &c[1], &c[2]) == 3)
                    for(int i = 0; i < 3; i++)
                        testBg[i] = std::clamp(c[i], 0.0f, 1.0f);
            }
            if(a.has("profileOnAdd"))
                profileOnAdd = a.get("profileOnAdd");
            if(a.has("defaultProfile"))
                defaultProfile = a.get("defaultProfile");
            if(a.has("setWin"))
            {
                int v[4] = { 0, 0, 0, 0 };
                if(sscanf_s(a.get("setWin").c_str(), "%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3]) == 4 && v[2] - v[0] > 100 && v[3] - v[1] > 100)
                    for(int k = 0; k < 4; k++)
                        setWinRect[k] = v[k];
            }
            setWinMax = a.has("setWinMax") && a.get("setWinMax") == "1";
            if(a.has("hzSwitchMs"))
                try { const double d = std::stod(a.get("hzSwitchMs")); if(std::isfinite(d)) hzSwitchMs = std::clamp(d, 100.0, 10000.0); } catch(...) { }
            if(a.has("hzSwitchN"))
                hzSwitchCount = std::clamp(atoi(a.get("hzSwitchN").c_str()), 0, 1000);
        }
        if(ini.has("hud"))
        {
            auto h = ini.get("hud");
            auto f = [&](const char* k, float& v, float lo, float hi) {
                if(h.has(k))
                {
                    float x;
                    if(ParseFloat(h.get(k), x))
                        v = std::clamp(x, lo, hi);
                }
            };
            f("r", hud.r, 0.0f, 1.0f);
            f("g", hud.g, 0.0f, 1.0f);
            f("b", hud.b, 0.0f, 1.0f);
            f("contrast", hud.contrast, 0.5f, 1.8f);
            f("transparency", hud.transparency, 0.0f, 0.8f);
            f("hdrBlackNits", hud.hdrBlackNits, 0.0f, 20.0f);
            f("hdrGrey", hud.hdrGrey, 0.5f, 2.0f);
            f("hdrNits", hud.hdrNits, -1000.0f, 1000.0f);
            f("sdrBrightness", hud.sdrBrightness, 20.0f, 100.0f);
            float bs = (float)hud.bannerSeconds, bc = (float)hud.bannerCorner;
            f("bannerSeconds", bs, 0.0f, 11.0f);
            f("bannerCorner", bc, 0.0f, 3.0f);
            hud.bannerSeconds = (int)bs;
            hud.bannerCorner  = (int)bc;
            float ss = hud.showStats ? 1.0f : 0.0f;
            f("showStats", ss, 0.0f, 1.0f);
            hud.showStats = ss > 0.5f;
            f("scale", hud.scale, 0.6f, 2.0f);
            f("scaleWin", hud.scaleWin, 0.6f, 2.0f);
            float as = hud.autoScale ? 1.0f : 0.0f;
            f("autoScale", as, 0.0f, 1.0f);
            hud.autoScale = as > 0.5f;
        }
        std::lock_guard<std::recursive_mutex> linksLock(linksMutex);
        profileLinks.clear();
        for(int i = 0; i < 64 && ini.has("link" + std::to_string(i)); i++)
        {
            auto&       l = ini["link" + std::to_string(i)];
            ProfileLink link;
            link.exe     = l.has("exe") ? l.get("exe") : "";
            link.profile = l.has("profile") ? l.get("profile") : "";
            if(l.has("delay"))
                link.delay = std::clamp(atoi(l.get("delay").c_str()), 0, 600);
            if(l.has("enabled"))
                link.enabled = l.get("enabled") != "0";
            link.path     = l.has("lastpath") ? l.get("lastpath") : "";
            link.screenId = l.has("screen") ? l.get("screen") : "";
            if(l.has("hz"))
                link.hz = std::clamp(atoi(l.get("hz").c_str()), 0, 1000);
            if(l.has("fpscapmode"))
                link.fpsCapMode = std::clamp(atoi(l.get("fpscapmode").c_str()), 0, 3);
            else if(l.has("fpscapon"))
                link.fpsCapMode = l.get("fpscapon") == "1" ? 1 : 0; // (the first version: a checkbox, RTSS)
            if(l.has("fpslimit"))
                link.fpsLimit = std::clamp(atoi(l.get("fpslimit").c_str()), 0, 1000);
            else
                link.fpsLimit = link.fpsCapMode == 3 ? rlFpsLimit : link.fpsCapMode == 2 ? dcFpsLimit : fpsLimitDefault; // (before the unified frame limit)
            profileLinks.push_back(link);
        }
        if(ini.has("hotkeys"))
        {
            // global hotkeys (the same whatever the profile, also while a detected program runs)
            auto hk = ini.get("hotkeys");
            ReadHotkeys(hk);
            appHotkeys = true;
        }
        knownMonitors.clear();
        for(int i = 0; i < 32 && ini.has("monitor" + std::to_string(i)); i++)
        {
            auto&        m = ini["monitor" + std::to_string(i)];
            KnownMonitor km;
            km.id   = m.has("id") ? m.get("id") : "";
            km.name = m.has("name") ? m.get("name") : "";
            if(m.has("hz"))
                km.hz = std::clamp(atoi(m.get("hz").c_str()), 0, 1000);
            if(m.has("rates"))
            {
                std::stringstream ss(m.get("rates"));
                std::string       tok;
                while(std::getline(ss, tok, ','))
                {
                    const int r = atoi(tok.c_str());
                    if(r > 1 && r <= 1000)
                        km.rates.push_back(r);
                }
            }
            if(!km.id.empty())
                knownMonitors.push_back(km);
        }
    }
    catch(...)
    { }
}


void Options::SaveApp() const
{
    std::lock_guard<std::recursive_mutex> linksLock(linksMutex); // the detections are written below
    try
    {
        mINI::INIStructure ini;
        auto&              a = ini["app"];
        SAVE_BOOL(a, startWithWindows)
        SAVE_BOOL(a, startMinimized)
        SAVE_BOOL(a, keepAudio)
        SAVE_BOOL(a, runAsAdmin)
        SAVE_BOOL(a, closeMinimizes)
        SAVE_BOOL(a, saveLog)
        SAVE_INT(a, fpsCapDefault)
        SAVE_INT(a, fpsLimitDefault)
        SAVE_INT(a, ufoSpeed)
        SAVE_INT(a, carSize)
        a["testBg"] = std::to_string(testBg[0]) + "," + std::to_string(testBg[1]) + "," + std::to_string(testBg[2]);
        a["defaultProfile"] = defaultProfile;
        a["profileOnAdd"]   = profileOnAdd;
        a["hzSwitchMs"] = std::to_string((int)hzSwitchMs);
        if(setWinRect[2] - setWinRect[0] > 100)
        {
            a["setWin"]    = std::to_string(setWinRect[0]) + "," + std::to_string(setWinRect[1]) + "," + std::to_string(setWinRect[2]) + "," + std::to_string(setWinRect[3]);
            a["setWinMax"] = setWinMax ? "1" : "0";
        }
        a["hzSwitchN"]  = std::to_string(hzSwitchCount);
        auto& h = ini["hud"];
        h["r"] = std::to_string(hud.r);
        h["g"] = std::to_string(hud.g);
        h["b"] = std::to_string(hud.b);
        h["contrast"] = std::to_string(hud.contrast);
        h["transparency"] = std::to_string(hud.transparency);
        h["hdrBlackNits"] = std::to_string(hud.hdrBlackNits);
        h["hdrGrey"]      = std::to_string(hud.hdrGrey);
        h["hdrNits"]      = std::to_string(hud.hdrNits);
        h["sdrBrightness"] = std::to_string(hud.sdrBrightness);
        h["bannerSeconds"] = std::to_string(hud.bannerSeconds);
        h["bannerCorner"]  = std::to_string(hud.bannerCorner);
        h["showStats"]     = hud.showStats ? "1" : "0";
        h["scale"]         = std::to_string(hud.scale);
        h["scaleWin"]      = std::to_string(hud.scaleWin);
        h["autoScale"]     = hud.autoScale ? "1" : "0";
        {
            // (a reference to a section is kept only while no other section is created: creating one moves the others in memory)
            auto& hk = ini["hotkeys"];
            for(int id = 0; id < HOTKEY_COUNT; id++)
                hk[HotkeyActionName(id)] = std::to_string(hotkeys[id].mods) + "," + std::to_string(hotkeys[id].vk);
        }
        for(size_t i = 0; i < profileLinks.size() && i < 64; i++)
        {
            auto& l       = ini["link" + std::to_string(i)];
            l["exe"]      = profileLinks[i].exe;
            l["profile"]  = profileLinks[i].profile;
            l["delay"]    = std::to_string(profileLinks[i].delay);
            l["enabled"]   = profileLinks[i].enabled ? "1" : "0";
            l["lastpath"]  = profileLinks[i].path;
            l["screen"]    = profileLinks[i].screenId;
            l["hz"]        = std::to_string(profileLinks[i].hz);
            l["fpscapmode"] = std::to_string(profileLinks[i].fpsCapMode);
            l["fpslimit"]   = std::to_string(profileLinks[i].fpsLimit);
        }
        {
            std::lock_guard<std::mutex> lock(MonitorsMutex());
            for(size_t i = 0; i < knownMonitors.size() && i < 32; i++)
            {
                auto&       m = ini["monitor" + std::to_string(i)];
                std::string rates;
                for(int r : knownMonitors[i].rates)
                    rates += (rates.empty() ? "" : ",") + std::to_string(r);
                m["id"]    = knownMonitors[i].id;
                m["name"]  = knownMonitors[i].name;
                m["hz"]    = std::to_string(knownMonitors[i].hz);
                m["rates"] = rates;
            }
        }
        WriteIniAsync(ExeDir() / APP_FILE, ini);
    }
    catch(...)
    { }
}

static bool MonitorDevice(HMONITOR monitor, wchar_t (&device)[CCHDEVICENAME])
{
    MONITORINFOEXW info = {};
    info.cbSize         = sizeof(info);
    if(!monitor || !GetMonitorInfoW(monitor, &info))
        return false;
    wcsncpy_s(device, info.szDevice, CCHDEVICENAME - 1);
    return true;
}

std::vector<int> Options::DisplayRefreshRates(HMONITOR monitor)
{
    std::vector<int> rates;
    wchar_t          dev[CCHDEVICENAME] = {};
    DEVMODEW         cur                = {};
    cur.dmSize                          = sizeof(cur);
    if(!MonitorDevice(monitor, dev) || !EnumDisplaySettingsW(dev, ENUM_CURRENT_SETTINGS, &cur))
        return rates;
    DEVMODEW m = {};
    m.dmSize   = sizeof(m);
    for(DWORD i = 0; EnumDisplaySettingsW(dev, i, &m); i++)
        if(m.dmPelsWidth == cur.dmPelsWidth && m.dmPelsHeight == cur.dmPelsHeight && m.dmBitsPerPel == cur.dmBitsPerPel && m.dmDisplayFrequency > 1 &&
           std::find(rates.begin(), rates.end(), (int)m.dmDisplayFrequency) == rates.end())
            rates.push_back((int)m.dmDisplayFrequency);
    std::sort(rates.begin(), rates.end());
    return rates;
}

int Options::DisplayRefreshRate(HMONITOR monitor)
{
    wchar_t  dev[CCHDEVICENAME] = {};
    DEVMODEW cur                = {};
    cur.dmSize                  = sizeof(cur);
    if(!MonitorDevice(monitor, dev) || !EnumDisplaySettingsW(dev, ENUM_CURRENT_SETTINGS, &cur))
        return 0;
    return (int)cur.dmDisplayFrequency;
}

// Changes only the refresh rate (same resolution and depth). CDS_FULLSCREEN = temporary: Windows restores the registry mode when Nbeam exits.
bool Options::SetDisplayRefreshRate(HMONITOR monitor, int hz)
{
    wchar_t  dev[CCHDEVICENAME] = {};
    DEVMODEW m                  = {};
    m.dmSize                    = sizeof(m);
    if(hz <= 1 || !MonitorDevice(monitor, dev) || !EnumDisplaySettingsW(dev, ENUM_CURRENT_SETTINGS, &m))
        return false;
    if((int)m.dmDisplayFrequency == hz)
        return true;
    m.dmDisplayFrequency = (DWORD)hz;
    m.dmFields           = DM_DISPLAYFREQUENCY | DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    return ChangeDisplaySettingsExW(dev, &m, NULL, CDS_FULLSCREEN, NULL) == DISP_CHANGE_SUCCESSFUL;
}

struct MonProbe
{
    HMONITOR     monitor;
    std::wstring gdi;
    bool         primary;
};

static BOOL CALLBACK EnumMonProc(HMONITOR m, HDC, LPRECT, LPARAM lp)
{
    MONITORINFOEXW mi = {};
    mi.cbSize         = sizeof(mi);
    if(GetMonitorInfoW(m, &mi))
        ((std::vector<MonProbe>*)lp)->push_back({ m, mi.szDevice, (mi.dwFlags & MONITORINFOF_PRIMARY) != 0 });
    return TRUE;
}

static std::string UpperAscii(std::string s)
{
    for(auto& ch : s)
        ch = (char)toupper((unsigned char)ch);
    return s;
}

// Connected screens, identified by the device path of the monitor (display configuration), with their friendly (EDID) name. The
// screens are remembered (with their refresh rates) so a profile can be tied to a screen that is not connected right now.
void Options::RefreshMonitors(bool keepHz)
{
    std::vector<MonProbe> probes;
    EnumDisplayMonitors(nullptr, nullptr, EnumMonProc, (LPARAM)&probes);

    std::map<std::wstring, std::pair<std::wstring, std::wstring>> info; // GDI device name -> (monitor device path, friendly name)
    UINT32                                                        np = 0, nm = 0;
    if(GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) == ERROR_SUCCESS && np > 0)
    {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
        if(QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) == ERROR_SUCCESS)
        {
            for(UINT32 i = 0; i < np; i++)
            {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME src = {};
                src.header.type                      = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                src.header.size                      = sizeof(src);
                src.header.adapterId                 = paths[i].sourceInfo.adapterId;
                src.header.id                        = paths[i].sourceInfo.id;
                DISPLAYCONFIG_TARGET_DEVICE_NAME tgt = {};
                tgt.header.type                      = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
                tgt.header.size                      = sizeof(tgt);
                tgt.header.adapterId                 = paths[i].targetInfo.adapterId;
                tgt.header.id                        = paths[i].targetInfo.id;
                if(DisplayConfigGetDeviceInfo(&src.header) == ERROR_SUCCESS && DisplayConfigGetDeviceInfo(&tgt.header) == ERROR_SUCCESS)
                    info[src.viewGdiDeviceName] = { tgt.monitorDevicePath, tgt.monitorFriendlyDeviceName };
            }
        }
    }

    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(MonitorsMutex());
        for(auto& k : knownMonitors)
        {
            k.connected = false;
            k.primary   = false;
            k.gdi.clear();
        }
        for(const auto& p : probes)
        {
            std::string id, name;
            auto        it = info.find(p.gdi);
            if(it != info.end())
            {
                id   = UpperAscii(Narrow(it->second.first));
                name = Narrow(it->second.second);
            }
            if(id.empty())
                id = UpperAscii(Narrow(p.gdi));
            if(name.empty())
                name = "Monitor";
            auto k = std::find_if(knownMonitors.begin(), knownMonitors.end(), [&](const KnownMonitor& m) { return m.id == id; });
            if(k == knownMonitors.end())
            {
                if(knownMonitors.size() >= 32)
                {
                    auto old = std::find_if(knownMonitors.begin(), knownMonitors.end(), [](const KnownMonitor& m) { return !m.connected; });
                    if(old == knownMonitors.end())
                        continue;
                    knownMonitors.erase(old);
                }
                KnownMonitor nk;
                nk.id = id;
                knownMonitors.push_back(nk);
                k       = knownMonitors.end() - 1;
                changed = true;
            }
            k->connected = true;
            k->primary   = p.primary;
            k->gdi       = Narrow(p.gdi);
            if(k->name != name)
            {
                k->name = name;
                changed = true;
            }
            const int cur = DisplayRefreshRate(p.monitor);
            auto      r   = DisplayRefreshRates(p.monitor);
            if(!keepHz && cur > 0 && k->hz != cur)
            {
                k->hz   = cur;
                changed = true;
            }
            if(!r.empty() && r != k->rates)
            {
                k->rates = r;
                changed  = true;
            }
        }
    }
    if(changed)
        SaveApp();
}

std::vector<Options::KnownMonitor> Options::MonitorsSnapshot() const
{
    std::lock_guard<std::mutex> lock(MonitorsMutex());
    return knownMonitors;
}

void Options::SwapKnownMonitors(const std::string& idA, const std::string& idB)
{
    std::lock_guard<std::mutex> lock(MonitorsMutex());
    auto a = std::find_if(knownMonitors.begin(), knownMonitors.end(), [&](const KnownMonitor& m) { return m.id == idA; });
    auto b = std::find_if(knownMonitors.begin(), knownMonitors.end(), [&](const KnownMonitor& m) { return m.id == idB; });
    if(a != knownMonitors.end() && b != knownMonitors.end() && a != b)
        std::iter_swap(a, b);
}

bool Options::RemoveKnownMonitor(const std::string& id)
{
    std::lock_guard<std::mutex> lock(MonitorsMutex());
    auto k = std::find_if(knownMonitors.begin(), knownMonitors.end(), [&](const KnownMonitor& m) { return m.id == id; });
    if(k == knownMonitors.end() || k->connected)
        return false;
    knownMonitors.erase(k);
    return true;
}

static std::string DisplayGdi(const std::vector<DisplayInfo>& displays, size_t i)
{
    MONITORINFOEXW mi = {};
    mi.cbSize         = sizeof(mi);
    if(i >= displays.size() || !displays[i].monitor || !GetMonitorInfoW(displays[i].monitor, &mi))
        return "";
    return Narrow(mi.szDevice);
}

int Options::DisplayNoForScreen(const std::string& id, const std::vector<DisplayInfo>& displays) const
{
    std::string gdi;
    {
        std::lock_guard<std::mutex> lock(MonitorsMutex());
        for(const auto& k : knownMonitors)
            if(k.id == id && k.connected)
                gdi = k.gdi;
    }
    if(gdi.empty())
        return -1;
    for(size_t i = 0; i < displays.size(); i++)
        if(DisplayGdi(displays, i) == gdi)
            return (int)i;
    return -1;
}

std::string Options::ScreenIdOfDisplay(unsigned displayNo, const std::vector<DisplayInfo>& displays) const
{
    const std::string gdi = DisplayGdi(displays, displayNo);
    if(gdi.empty())
        return "";
    std::lock_guard<std::mutex> lock(MonitorsMutex());
    for(const auto& k : knownMonitors)
        if(k.connected && k.gdi == gdi)
            return k.id;
    return "";
}

HMONITOR Options::OutputMonitor(const std::vector<DisplayInfo>& displays) const
{
    const size_t no = outputOnProcess ? (size_t)captureDisplayNo : (size_t)shaderDisplayNo;
    return no < displays.size() ? displays[no].monitor : (HMONITOR)0;
}

bool Options::AppRunAsAdmin()
{
    try
    {
        mINI::INIFile      file(ExeDir() / APP_FILE);
        mINI::INIStructure ini;
        FlushIniWrites();
        if(!file.read(ini) || !ini.has("app") || !ini["app"].has("runAsAdmin"))
            return false;
        const std::string v = ini["app"]["runAsAdmin"];
        return v == "1" || v == "true";
    }
    catch(...)
    {
        return false;
    }
}

bool Options::IsElevated()
{
    HANDLE token = nullptr;
    if(!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    TOKEN_ELEVATION e {};
    DWORD           size = 0;
    const bool      ok   = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &size) && e.TokenIsElevated;
    CloseHandle(token);
    return ok;
}

// Windows startup entry for the current user.
void Options::ApplyAutoStart() const
{
    HKEY key = nullptr;
    if(RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return;
    if(startWithWindows)
    {
        wchar_t path[MAX_PATH * 2] = {};
        GetModuleFileNameW(nullptr, path, MAX_PATH * 2);
        const std::wstring cmd = L"\"" + std::wstring(path) + L"\"";
        RegSetValueExW(key, AUTOSTART_VALUE, 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    }
    else
        RegDeleteValueW(key, AUTOSTART_VALUE);
    RegCloseKey(key);
}

static std::wstring NormalizePath(std::wstring p)
{
    for(auto& c : p)
    {
        c = (wchar_t)towlower(c);
        if(c == L'/')
            c = L'\\';
    }
    return p;
}

// Running processes (lower-case names), read at most every 150 ms: the detections ask several times per tick and every ask used to
// take a new snapshot of the whole process list, which made the HUD stutter.
struct ProcEntry
{
    DWORD        pid;
    std::wstring name;
};

static std::vector<ProcEntry> ProcessList()
{
    static std::mutex             mtx;
    static std::vector<ProcEntry> cache;
    static ULONGLONG              stamp = 0;
    std::lock_guard<std::mutex>   lock(mtx);
    const ULONGLONG               now = GetTickCount64();
    if(stamp != 0 && now - stamp < 150)
        return cache;
    cache.clear();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if(snap == INVALID_HANDLE_VALUE)
        return cache;
    PROCESSENTRY32W pe {};
    pe.dwSize = sizeof(pe);
    for(BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        cache.push_back({ pe.th32ProcessID, NormalizePath(pe.szExeFile) });
    CloseHandle(snap);
    stamp = now;
    return cache;
}

// Process ids running the given program: a full path matches the image path, a bare file name matches the process name.
static void MatchingPids(const std::string& pathOrName, std::vector<DWORD>& pids)
{
    if(pathOrName.empty())
        return;
    const std::wstring spec     = NormalizePath(Widen(pathOrName));
    const bool         fullPath = spec.find(L'\\') != std::wstring::npos;
    const auto         slash    = spec.find_last_of(L'\\');
    const std::wstring name     = slash == std::wstring::npos ? spec : spec.substr(slash + 1);
    for(const auto& e : ProcessList())
    {
        if(e.name != name)
            continue;
        if(!fullPath)
        {
            pids.push_back(e.pid);
            continue;
        }
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.pid);
        if(!process)
            continue;
        wchar_t path[MAX_PATH * 2] = {};
        DWORD   size               = MAX_PATH * 2;
        if(QueryFullProcessImageNameW(process, 0, path, &size) && NormalizePath(std::wstring(path, size)) == spec)
            pids.push_back(e.pid);
        CloseHandle(process);
    }
}

struct TaskbarProbe
{
    const std::vector<DWORD>* pids;
    bool                      found;
    HWND                      hwnd { nullptr };
};

static BOOL CALLBACK TaskbarWindowProc(HWND w, LPARAM lp)
{
    auto* p = (TaskbarProbe*)lp;
    if(!IsWindowVisible(w))
        return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if(std::find(p->pids->begin(), p->pids->end(), pid) == p->pids->end())
        return TRUE;
    const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    if(!(ex & WS_EX_APPWINDOW) && ((ex & WS_EX_TOOLWINDOW) || GetWindow(w, GW_OWNER)))
        return TRUE; // not a taskbar window
    DWORD cloaked = 0;
    if(SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return TRUE;
    p->found = true;
    p->hwnd  = w;
    return FALSE;
}

// A program counts as running while one of its windows is shown on the taskbar; once it is no longer there (closed, or only a
// background process / tray icon left) it is considered closed.
bool Options::IsExeOnTaskbar(const std::string& pathOrName)
{
    std::vector<DWORD> pids;
    MatchingPids(pathOrName, pids);
    // Lossless Scaling counts as running while it is scaling (its layer is there), whether or not its settings window is open.
    // The layer must stay 0.8 s before it counts and be missing 2 s before it stops counting: LS rebuilds its layer when scaling is
    // stopped and started again, and a flicker of the detection would restart the capture over and over.
    static std::mutex scalerMtx;
    static ULONGLONG  seenSince = 0, lostSince = 0;
    static bool       scalerOn  = false;
    if(IsScalerExe(pathOrName))
    {
        bool found = false;
        if(!pids.empty())
        {
            struct Probe
            {
                const std::vector<DWORD>* pids;
                bool                      found;
            } probe { &pids, false };
            EnumWindows(
                [](HWND w, LPARAM p) -> BOOL {
                    auto* pr = (Probe*)p;
                    if(!Options::IsScalerLayer(w))
                        return TRUE;
                    DWORD pid = 0;
                    GetWindowThreadProcessId(w, &pid);
                    if(std::find(pr->pids->begin(), pr->pids->end(), pid) == pr->pids->end())
                        return TRUE;
                    pr->found = true;
                    return FALSE;
                },
                (LPARAM)&probe);
            found = probe.found;
        }
        std::lock_guard<std::mutex> lock(scalerMtx);
        const ULONGLONG             now = GetTickCount64();
        if(pids.empty())
        {
            if(scalerOn)
                LsLog("LS process gone");
            scalerOn = false;
            seenSince = lostSince = 0;
            return false;
        }
        if(found)
        {
            lostSince = 0;
            if(!seenSince)
                seenSince = now;
            if(!scalerOn && now - seenSince >= 800)
            {
                scalerOn = true;
                LsLog("LS layer present (stable)");
            }
        }
        else
        {
            seenSince = 0;
            if(!lostSince)
                lostSince = now;
            if(scalerOn && now - lostSince >= 2000)
            {
                scalerOn = false;
                LsLog("LS layer gone (2 s)");
            }
        }
        return scalerOn;
    }
    if(pids.empty())
        return false;
    TaskbarProbe probe { &pids, false, nullptr };
    EnumWindows(TaskbarWindowProc, (LPARAM)&probe);
    return probe.found;
}

// The screen on which the program's window is (known screens, by identification), so the detection of that screen is chosen.
std::string Options::ScreenIdOfExeWindow(const std::string& pathOrName) const
{
    std::vector<DWORD> pids;
    MatchingPids(pathOrName, pids);
    if(pids.empty())
        return "";
    TaskbarProbe probe { &pids, false, nullptr };
    if(IsScalerExe(pathOrName))
    {
        // Lossless Scaling: the screen of its scaling layer
        EnumWindows(
            [](HWND w, LPARAM p) -> BOOL {
                auto* pr = (TaskbarProbe*)p;
                if(!Options::IsScalerLayer(w))
                    return TRUE;
                DWORD pid = 0;
                GetWindowThreadProcessId(w, &pid);
                if(std::find(pr->pids->begin(), pr->pids->end(), pid) == pr->pids->end())
                    return TRUE;
                pr->found = true;
                pr->hwnd  = w;
                return FALSE;
            },
            (LPARAM)&probe);
    }
    else
        EnumWindows(TaskbarWindowProc, (LPARAM)&probe);
    if(!probe.found || !probe.hwnd)
        return "";
    MONITORINFOEXW mi = {};
    mi.cbSize         = sizeof(mi);
    HMONITOR mon      = MonitorFromWindow(probe.hwnd, MONITOR_DEFAULTTONULL);
    if(!mon || !GetMonitorInfoW(mon, &mi))
        return "";
    const std::string gdi = Narrow(mi.szDevice);
    std::lock_guard<std::mutex> lock(MonitorsMutex());
    for(const auto& k : knownMonitors)
        if(k.connected && k.gdi == gdi)
            return k.id;
    return "";
}

// The window of the program that is shown on the taskbar (NULL when there is none)
HWND Options::TaskbarWindowOfExe(const std::string& pathOrName) const
{
    std::vector<DWORD> pids;
    MatchingPids(pathOrName, pids);
    if(pids.empty() || IsScalerExe(pathOrName))
        return NULL;
    TaskbarProbe probe { &pids, false, nullptr };
    EnumWindows(TaskbarWindowProc, (LPARAM)&probe);
    return probe.found ? probe.hwnd : NULL;
}

// Refresh rate and 3D of a profile file, read without loading it (the profile is not applied yet)
void Options::PeekProfile(const std::string& file, bool& stereo)
{
    stereo = false;
    try
    {
        mINI::INIFile      f(ProfilesDir() / file);
        mINI::INIStructure ini;
        FlushIniWrites();
        if(!f.read(ini))
            return;
        if(ini.has("emitter") && ini.get("emitter").has("sourceFormat"))
        {
            const int src = atoi(ini.get("emitter").get("sourceFormat").c_str());
            stereo        = src >= 1 && src <= 7;
            if(ini.get("emitter").has("autoSource") && atoi(ini.get("emitter").get("autoSource").c_str()) == 1)
                stereo = true;
        }
    }
    catch(...)
    { }
}

void Options::RememberProfile() const
{
    try
    {
        std::ofstream f(DataFile(ACTIVE_PROFILE_FILE, "ShaderBeam.profile.txt"), std::ios::trunc);
        f << profileFile << "\n";
    }
    catch(...)
    { }
}

// 3D: the eye switch rate of the emitter and SubFrames are tied: SubFrames = display Hz / emitter rate (480 Hz, 120 Hz emitter -> 4;
// 100 Hz, 100 Hz emitter -> 1). Auto picks the highest rate among display Hz / n between 80 and 165 Hz (480 Hz -> 160, 360 -> 120,
// 240 -> 120, 144 -> 144, 100 -> 100). The display rate is the one in use: with a refresh rate set in the profile configuration, Nbeam
// restarts once that rate is applied (3D is held off meanwhile), so the choice is made for it; out of that range
// SubFrames is left alone and the emitter is switched off.
// Sync Auto: the highest emitter rate is used at first; then the game frame rate picks the rate among the divisors of the display rate:
// the lowest rate whose eye pairs (half the emitter rate) are a whole multiple of the game fps, i.e. as few repeats as possible
// (480 Hz display: 60 fps -> 120 Hz, 40 fps -> 80 Hz; 24 fps -> 96 Hz, two pairs per game frame, as 48 Hz is under the 80 Hz minimum).
// The highest rate stays when none fits; the current one stays when it fits as well (no flapping).
int Options::PickStereoDivisor(double fps) const
{
    if(fps < 1.0 || vsyncRate <= 1.0f)
        return 0;
    struct Cand
    {
        int n;
        int mult; // eye pairs per game frame (0 = does not fit)
    };
    Cand cand[32];
    int  count = 0;
    int  first = 0;
    for(int n = MIN_SUBFRAMES; n <= MAX_SUBFRAMES && count < 32; n++)
    {
        const double hz = (double)vsyncRate / n;
        if(hz > 165.5)
            continue;
        if(hz < 79.5)
            break;
        if(!first)
            first = n;
        const double ratio = hz * 0.5 / fps;
        int          mult  = 0;
        if(ratio >= 0.94)
        {
            const double r = std::round(ratio);
            if(std::fabs(ratio - r) / r <= 0.06)
                mult = (int)r;
        }
        cand[count++] = { n, mult };
    }
    if(count == 0)
        return 0;
    int pick = 0;
    int best = 0;
    for(int i = 0; i < count; i++)
        if(cand[i].mult > 0 && (best == 0 || cand[i].mult < best)) // ascending n = descending rate: a tie goes to the highest rate
        {
            best = cand[i].mult;
            pick = cand[i].n;
        }
    if(pick == 0)
        return first;
    const int cur = emitter.autoDivisor > 0 ? emitter.autoDivisor : first;
    for(int i = 0; i < count; i++)
        if(cand[i].n == cur && cand[i].mult == best)
            pick = cur;
    return pick;
}

int Options::StereoSubFrames() const
{
    emitter.rateBlocked = false;
    if(!SubFramesFollow3D() || emitter.hold || vsyncRate <= 1.0f)
        return 0;
    int n = 0;
    if(emitter.syncAuto)
    {
        int best = 0;
        for(int k = MIN_SUBFRAMES; k <= MAX_SUBFRAMES; k++)
        {
            const double hz = vsyncRate / k;
            if(hz > 165.0 + 0.5)
                continue; // too fast for the glasses
            if(hz >= 80.0 - 0.5)
                best = k; // the first one that fits: the highest rate
            break;
        }
        emitter.rateBlocked = best == 0;
        n                   = best;
        const int a         = emitter.autoDivisor;
        if(best > 0 && a > best && a <= MAX_SUBFRAMES && (double)vsyncRate / a >= 79.5)
            n = a; // the rate picked from the game frame rate
    }
    else
    {
        if(emitter.syncRateHz < 1.0f)
            return 0;
        n = std::clamp((int)roundf(vsyncRate / emitter.syncRateHz), (int)MIN_SUBFRAMES, (int)MAX_SUBFRAMES);
    }
    if(n > 0)
        emitter.ActivateTiming((int)std::lround((double)vsyncRate / n)); // the glasses timing of this rate
    return n;
}

bool Options::StereoLinked() const
{
    return SubFramesFollow3D() && !emitter.hold && StereoSubFrames() > 0;
}

int Options::ManualSubFrames() const
{
    const int n = StereoSubFrames();
    return n > 0 ? n : ResolveSubFrames();
}

int Options::ResolveSubFrames() const
{
    if(subFramesSetting >= MIN_SUBFRAMES && subFramesSetting <= MAX_SUBFRAMES)
        return subFramesSetting;
    return std::clamp((int)roundf(vsyncRate / 60), 1, MAX_SUBFRAMES); // never set (or old "0 = auto" profile): display Hz / 60
}

void Options::Save(const ShaderManager& shaderManager) const
{
    try
    {
        mINI::INIStructure ini;

        if(!rememberSettings)
        {
            ini.remove("settings");
            ini.remove("shader");
        }

        auto& s = ini["settings"];
        SAVE_VERSION(s)

        SAVE_BOOL(s, rememberSettings);
        if(rememberSettings)
        {
            s["shaderKind"] = std::to_string(shaderProfileNo); // 0 = BFI, 1 = Sweep BFI via MPRT, 2 = DLP RVB (profiles before this version: "shaderProfileNo", see Load)
            SAVE_INT(s, captureAdapterNo)
            SAVE_INT(s, shaderAdapterNo)
            SAVE_INT(s, captureDisplayNo)
            SAVE_INT(s, shaderDisplayNo)
            s["shaderScreen"]  = !shaderScreenId.empty() ? shaderScreenId : (shaderDisplayNo >= 0 && (size_t)shaderDisplayNo < displayIds.size() ? displayIds[shaderDisplayNo] : std::string());
            s["captureScreen"] = captureDisplayNo >= 0 && (size_t)captureDisplayNo < displayIds.size() && !displayIds[captureDisplayNo].empty() ? displayIds[captureDisplayNo] : captureScreenId;
            SAVE_BOOL(s, outputOnProcess)
            SAVE_BOOL(s, outputAuto)
            SAVE_INT(s, captureMethod)
            SAVE_INT(s, splitScreen)
            SAVE_BOOL(s, splitInvert)
            SAVE_BOOL(s, hardwareSrgb)
            SAVE_INT(s, frameBuffer)
            SAVE_BOOL(s, useHdr)
            SAVE_INT(s, maxQueuedFrames)
            SAVE_BOOL(s, queueAuto)
            SAVE_INT(s, tearingLine)
            SAVE_BOOL(s, beamRacing)
            SAVE_BOOL(s, directPresent)
            SAVE_BOOL(s, drawPointer)
            SAVE_INT(s, beamLead)
            SAVE_INT(s, subFramesSetting)
            SAVE_INT(s, subFramesMode)
            s["lowSubFrames"]    = std::to_string(lowFps.threshold);
            s["lowFpsMode"]      = std::to_string(lowFps.mode);
            SAVE_BOOL(s, uniformBrightness)
            SAVE_INT(s, bfiSync)
            s["phaseInterval"]   = std::to_string(phaseInterval);
            s["autoInterval"]    = std::to_string(autoSub.intervalSec);

            auto& shader = ini["shader"];
            for(const auto& param : shaderManager.GetParameterInfos())
            {
                switch(param.type)
                {
                case ParamInt:
                    shader[param.name] = std::to_string(*param.p.ip.value); // always written (a default value was skipped and then lost)
                    break;
                case ParamFloat:
                    shader[param.name] = std::to_string(*param.p.fp.value);
                    break;
                }
            }

            SaveEmitterSettings(ini, emitter);

            auto& hk = ini["hotkeys"];
            for(int id = 0; id < HOTKEY_COUNT; id++)
                hk[HotkeyActionName(id)] = std::to_string(hotkeys[id].mods) + "," + std::to_string(hotkeys[id].vk);
        }

        WriteIniAsync(ProfilesDir() / profileFile, ini);
    }
    catch(...)
    { }
}

void Options::Load(ShaderManager& shaderManager)
{
    try
    {
        mINI::INIFile      file(ProfilesDir() / profileFile);
        mINI::INIStructure ini;

        FlushIniWrites();
        file.read(ini);
        if(ini.has("settings"))
        {
            auto s = ini.get("settings");
            LOAD_BOOL(s, rememberSettings);
            if(rememberSettings)
            {
                // shaderKind: 0 = BFI, 1 = Sweep BFI via MPRT. Older profiles saved shaderProfileNo (0 = CRT Beam Simulator, 1 = Simple BFI,
                // 2 = Variable MPRT Beam): the CRT Beam Simulator is gone, its nearest shader is the sweep
                if(s.has("shaderKind"))
                {
                    int kind = 0;
                    if(ParseInt(s.get("shaderKind"), kind))
                        shaderProfileNo = kind;
                }
                else
                {
                    int legacy = 0;
                    if(s.has("shaderProfileNo") && ParseInt(s.get("shaderProfileNo"), legacy))
                        shaderProfileNo = legacy == 1 ? 0 : 1;
                }
                LOAD_INT(s, captureAdapterNo)
                LOAD_INT(s, shaderAdapterNo)
                LOAD_INT(s, captureDisplayNo)
                LOAD_INT(s, shaderDisplayNo)
                // (adapters / displays / capture / split-screen numbers: fitted to what exists in Nbeam::Start / Init, the highest one when too big)
                captureAdapterNo = (std::max)(captureAdapterNo, 0);
                shaderAdapterNo  = (std::max)(shaderAdapterNo, 0);
                captureDisplayNo = (std::max)(captureDisplayNo, 0);
                shaderDisplayNo  = (std::max)(shaderDisplayNo, 0);
                shaderScreenId  = s.has("shaderScreen") ? s.get("shaderScreen") : std::string();
                captureScreenId = s.has("captureScreen") ? s.get("captureScreen") : std::string();
                LOAD_BOOL(s, outputOnProcess)
                outputAuto = false;
                LOAD_BOOL(s, outputAuto)
                LOAD_INT(s, captureMethod)
                LOAD_INT(s, splitScreen)
                LOAD_BOOL(s, splitInvert)
                LOAD_BOOL(s, hardwareSrgb)
                LOAD_INT(s, frameBuffer)
                frameBuffer = std::clamp(frameBuffer, -1, 5);
                if(frameBuffer < 0)
                    frameBuffer = 5; // (the former Auto: now the value is the most the adapted buffer may use)
                LOAD_BOOL(s, useHdr)
                LOAD_INT(s, maxQueuedFrames)
                maxQueuedFrames = std::clamp(maxQueuedFrames, 0, QUEUE_TEARING);
                if(maxQueuedFrames > QUEUE_MAX && maxQueuedFrames != QUEUE_TEARING)
                    maxQueuedFrames = QUEUE_MAX;
                if(maxQueuedFrames == 3)
                    maxQueuedFrames = 0; // 3 is the default now (shown as "3 (default)")
                LOAD_BOOL(s, queueAuto)
                LOAD_INT(s, tearingLine)
                tearingLine = std::clamp(tearingLine, 0, 100);
                LOAD_BOOL(s, beamRacing)
                LOAD_BOOL(s, directPresent)
                LOAD_BOOL(s, drawPointer)
                LOAD_INT(s, beamLead)
                beamLead = std::clamp(beamLead, 0, 20);
                LOAD_INT(s, subFramesSetting)
                subFramesSetting = std::clamp(subFramesSetting, 0, MAX_SUBFRAMES);
                LOAD_INT(s, subFramesMode)
                if(subFramesMode != SF_AUTO)
                    subFramesMode = SF_MANUAL; // (the removed Adaptive mode of earlier builds falls back to Manual)
                {
                    // (each field on its own: a bad number only loses that field)
                    int   iv = 0;
                    float fv = 0.0f;
                    if(s.has("lowSubFrames") && ParseInt(s.get("lowSubFrames"), iv))
                        lowFps.threshold = std::clamp(iv, 2, (int)MAX_SUBFRAMES); // (the old lowFpsThreshold, in fps, is ignored)
                    if(s.has("lowFpsMode") && ParseInt(s.get("lowFpsMode"), iv))
                        lowFps.mode = std::clamp(iv, 0, 1);
                    uniformBrightness = s.has("uniformBrightness") && s.get("uniformBrightness") == "1";
                    if(s.has("bfiSync") && ParseInt(s.get("bfiSync"), iv))
                        bfiSync = iv >= 3 ? 1 : std::clamp(iv, 0, 2); // (the removed Hybrid and Frame warp, 3 and 4, become the phase lock)
                    else // (profiles of earlier builds: phase lock, or the frame buffer that was set)
                        bfiSync = s.has("phaseLock") && s.get("phaseLock") == "1" ? 1 : frameBuffer != 0 ? 2 : 0;
                    if(s.has("phaseInterval") && ParseFloat(s.get("phaseInterval"), fv))
                        phaseInterval = std::clamp(fv, 0.1f, 2.0f);
                    // the captured program comes from the active profile link (captureProcess is not stored in profiles)
                    captureWindow = captureProcess.empty() ? NULL : FindCaptureWindow();
                    if(s.has("autoInterval") && ParseFloat(s.get("autoInterval"), fv))
                        autoSub.intervalSec = std::clamp(fv, 0.1f, 2.0f);
                }
                LoadEmitterSettings(ini, emitter);

                if(!appHotkeys && ini.has("hotkeys"))
                {
                    // old settings: the hotkeys were kept in the profiles; from now on they live in Nbeam.app.cfg
                    auto hk = ini.get("hotkeys");
                    ReadHotkeys(hk);
                }
            }

            // a saved value that does not exist (any more) is replaced by the nearest one that does: the highest when it is too big
            shaderProfileNo = std::clamp(shaderProfileNo, 0, (std::max)((int)shaderManager.GetShaders().size() - 1, 0));
            if(ini.has("shader"))
            {
                auto& shader = ini["shader"];
                for(const auto& param : shaderManager.GetParameterInfos(shaderProfileNo))
                {
                    // not in this profile: its default value (not the value left by the previous profile)
                    if(param.type == ParamInt)
                        *param.p.ip.value = param.p.ip.def;
                    else if(param.type == ParamFloat)
                        *param.p.fp.value = param.p.fp.def;
                    if(shader.has(param.name))
                    {
                        switch(param.type)
                        {
                        case ParamInt:
                        {
                            int v = 0;
                            if(!ParseInt(shader[param.name], v))
                                break; // (not a number: the default stays)
                            if(!param.dropdown.empty())
                            {
                                // a list: a number that is not in it becomes the highest one below it (the highest of the list when too big)
                                if(!param.dropdown.count(v))
                                {
                                    auto it = param.dropdown.upper_bound(v);
                                    v       = it == param.dropdown.begin() ? param.dropdown.begin()->first : std::prev(it)->first;
                                }
                            }
                            else
                                v = std::clamp(v, param.p.ip.min, param.p.ip.max);
                            *param.p.ip.value = v;
                            break;
                        }
                        case ParamFloat:
                        {
                            float fv = 0.0f;
                            if(ParseFloat(shader[param.name], fv))
                                *param.p.fp.value = std::clamp(fv, param.p.fp.min, param.p.fp.max);
                            break;
                        }
                        }
                    }
                }
            }
        }
    }
    catch(...)
    { }
}
} // namespace Nbeam