#include <windows.h>
#include <windowsx.h>
#include <string>
#include <algorithm>
#include <array>
#include <utility>
#include <cstdarg>
#include <cstring>
#include <cmath>
#include "resource.h"
#include "fan_telemetry.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "advapi32.lib")

// X1 AI Island v1.1.7
// Native Win32 overlay. NVIDIA telemetry is queried by dynamically loading
// nvml.dll from the installed NVIDIA driver: no CUDA SDK/NVML headers needed.
// UI rendering remains ordinary Win32/GDI and does not intentionally create
// a D3D context on the NVIDIA GPU.

typedef void* nvmlDevice_t;
typedef int nvmlReturn_t;
struct nvmlMemory_t { unsigned long long total, free, used; };
struct nvmlUtilization_t { unsigned int gpu, memory; };

typedef nvmlReturn_t (__cdecl *PFN_nvmlInit_v2)();
typedef nvmlReturn_t (__cdecl *PFN_nvmlShutdown)();
typedef nvmlReturn_t (__cdecl *PFN_nvmlDeviceGetCount_v2)(unsigned int*);
typedef nvmlReturn_t (__cdecl *PFN_nvmlDeviceGetHandleByIndex_v2)(unsigned int, nvmlDevice_t*);
typedef nvmlReturn_t (__cdecl *PFN_nvmlDeviceGetName)(nvmlDevice_t, char*, unsigned int);
typedef nvmlReturn_t (__cdecl *PFN_nvmlDeviceGetUtilizationRates)(nvmlDevice_t, nvmlUtilization_t*);
typedef nvmlReturn_t (__cdecl *PFN_nvmlDeviceGetMemoryInfo)(nvmlDevice_t, nvmlMemory_t*);
typedef nvmlReturn_t (__cdecl *PFN_nvmlDeviceGetTemperature)(nvmlDevice_t, unsigned int, unsigned int*);
typedef nvmlReturn_t (__cdecl *PFN_nvmlDeviceGetPowerUsage)(nvmlDevice_t, unsigned int*);
typedef nvmlReturn_t (__cdecl *PFN_nvmlDeviceGetPerformanceState)(nvmlDevice_t, unsigned int*);

struct NvmlApi {
    HMODULE dll{};
    PFN_nvmlInit_v2 init{};
    PFN_nvmlShutdown shutdown{};
    PFN_nvmlDeviceGetCount_v2 count{};
    PFN_nvmlDeviceGetHandleByIndex_v2 handle{};
    PFN_nvmlDeviceGetName name{};
    PFN_nvmlDeviceGetUtilizationRates util{};
    PFN_nvmlDeviceGetMemoryInfo memory{};
    PFN_nvmlDeviceGetTemperature temp{};
    PFN_nvmlDeviceGetPowerUsage power{};
    PFN_nvmlDeviceGetPerformanceState performanceState{};
    nvmlDevice_t device{};
    wchar_t deviceLabel[32]=L"NVIDIA GPU";
    bool initialized = false;
    bool ready = false;

    ULONGLONG lastAttempt = 0;
    static constexpr ULONGLONG RETRY_INTERVAL_MS = 5000;

    template<class T> T sym(const char* n) { return reinterpret_cast<T>(GetProcAddress(dll, n)); }

    void unload() {
        if(initialized && shutdown) shutdown();
        initialized=false;
        ready=false;
        device=nullptr;
        if(dll) FreeLibrary(dll);
        dll=nullptr;
        init=nullptr; shutdown=nullptr; count=nullptr; handle=nullptr;
        name=nullptr; util=nullptr; memory=nullptr; temp=nullptr;
        power=nullptr; performanceState=nullptr;
        wcscpy_s(deviceLabel,L"NVIDIA GPU");
    }

    bool load() {
        if(dll) return ready;
        ULONGLONG now = GetTickCount64();
        if(lastAttempt && (now - lastAttempt < RETRY_INTERVAL_MS)) return false;
        lastAttempt = now;
        const wchar_t* candidates[] = {
            L"nvml.dll",
            L"C:\\Windows\\System32\\nvml.dll",
            L"C:\\Program Files\\NVIDIA Corporation\\NVSMI\\nvml.dll"
        };
        for (auto p : candidates) { dll = LoadLibraryW(p); if (dll) break; }
        if (!dll) return false;
        init = sym<PFN_nvmlInit_v2>("nvmlInit_v2");
        shutdown = sym<PFN_nvmlShutdown>("nvmlShutdown");
        count = sym<PFN_nvmlDeviceGetCount_v2>("nvmlDeviceGetCount_v2");
        handle = sym<PFN_nvmlDeviceGetHandleByIndex_v2>("nvmlDeviceGetHandleByIndex_v2");
        name = sym<PFN_nvmlDeviceGetName>("nvmlDeviceGetName");
        util = sym<PFN_nvmlDeviceGetUtilizationRates>("nvmlDeviceGetUtilizationRates");
        memory = sym<PFN_nvmlDeviceGetMemoryInfo>("nvmlDeviceGetMemoryInfo");
        temp = sym<PFN_nvmlDeviceGetTemperature>("nvmlDeviceGetTemperature");
        power = sym<PFN_nvmlDeviceGetPowerUsage>("nvmlDeviceGetPowerUsage");
        performanceState = sym<PFN_nvmlDeviceGetPerformanceState>("nvmlDeviceGetPerformanceState");
        if (!init || !count || !handle || !name || !util || !memory || !temp) {
            unload(); return false;
        }
        if (init() != 0) { unload(); return false; }
        initialized=true;
        unsigned int n = 0;
        if (count(&n) != 0 || n == 0) { unload(); return false; }

        // NVML enumerates NVIDIA adapters only. Select the first available
        // NVIDIA adapter without hard-coding a particular model.
        nvmlDevice_t first{};
        for (unsigned int i=0; i<n; ++i) {
            nvmlDevice_t d{};
            if (handle(i, &d) != 0) continue;
            if (!first) first = d;
            char buf[128]{};
            if (name(d, buf, sizeof(buf)) == 0) {
                if (!device) device=d;
            }
        }
        if (!device) device = first;
        if (device) {
            char buf[128]{};
            if (name(device, buf, sizeof(buf)) == 0) {
                wchar_t fullName[128]{};
                if(MultiByteToWideChar(CP_UTF8,0,buf,-1,
                    fullName,ARRAYSIZE(fullName))>0) {
                    const wchar_t* label=fullName;
                    const wchar_t* markers[]={L"RTX ",L"GTX ",L"Quadro "};
                    for(const wchar_t* marker:markers) {
                        const wchar_t* found=wcsstr(fullName,marker);
                        if(found) { label=found; break; }
                    }
                    if(wcsncmp(label,L"NVIDIA ",7)==0) label+=7;
                    if(wcsncmp(label,L"GeForce ",8)==0) label+=8;
                    wcsncpy_s(deviceLabel,label,_TRUNCATE);
                    wchar_t* suffix=wcsstr(deviceLabel,L" Laptop");
                    if(suffix) *suffix=L'\0';
                }
            }
        }
        ready = device != nullptr;
        if(!ready) unload();
        return ready;
    }
    ~NvmlApi() { unload(); }
} g_nvml;

struct Stats {
    unsigned gpu = 0, temp = 0;
    unsigned pstate = 0;
    unsigned long long used = 0, total = 0;
    double watts = -1;
    bool utilOk = false, memoryOk = false, tempOk = false, pstateOk = false;
    bool ok = false;
} g_stats;

struct FanStats {
    DWORD fan1=0, fan2=0, status=X1_FAN_STARTING;
    DWORD mode=X1_FAN_MODE_BIOS_AUTO;
    bool ok=false;
} g_fans;

struct FanTelemetryReader {
    HANDLE mapping{};
    HANDLE commandEvent{};
    X1FanTelemetry* view{};
    void update() {
        if(!view) {
            mapping=OpenFileMappingW(FILE_MAP_READ|FILE_MAP_WRITE,FALSE,X1_FAN_MAPPING_NAME);
            if(mapping) {
                view=static_cast<X1FanTelemetry*>(
                    MapViewOfFile(mapping,FILE_MAP_READ|FILE_MAP_WRITE,0,0,sizeof(X1FanTelemetry)));
                if(!view) {
                    CloseHandle(mapping);
                    mapping=nullptr;
                }
            }
        }
        g_fans={};
        if(!view || view->magic!=X1_FAN_MAGIC || view->version!=X1_FAN_VERSION) return;
        X1FanTelemetry copy{};
        bool snapshotValid=false;
        for(int tries=0;tries<3;tries++) {
            LONG before=view->sequence;
            if(before&1) continue;
            MemoryBarrier();
            copy=*view;
            MemoryBarrier();
            if(before==view->sequence) {
                snapshotValid=true;
                break;
            }
        }
        if(!snapshotValid) return;
        g_fans.status=copy.status;
        g_fans.fan1=copy.fan1Rpm;
        g_fans.fan2=copy.fan2Rpm;
        g_fans.mode=copy.activeMode;
        g_fans.ok=copy.status==X1_FAN_OK && GetTickCount64()-copy.updatedTick<5000;
    }
    bool requestMode(DWORD mode) {
        if(!view) update();
        if(!view || view->magic!=X1_FAN_MAGIC || view->version!=X1_FAN_VERSION ||
           mode>X1_FAN_MODE_OFF_60C) return false;
        InterlockedExchange(&view->requestedMode,static_cast<LONG>(mode));
        if(!commandEvent)
            commandEvent=OpenEventW(EVENT_MODIFY_STATE,FALSE,X1_FAN_COMMAND_EVENT_NAME);
        if(commandEvent) SetEvent(commandEvent);
        return true;
    }
    void close() {
        if(view) UnmapViewOfFile(view);
        if(mapping) CloseHandle(mapping);
        if(commandEvent) CloseHandle(commandEvent);
        view=nullptr; mapping=nullptr; commandEvent=nullptr;
    }
    ~FanTelemetryReader() { close(); }
} g_fanReader;

enum class LoadLevel { Green, Yellow, Red };
enum class LoadSource { GPU, VRAM, Unavailable };

struct LoadDecision {
    unsigned gpu=0;
    unsigned vram=0;
    unsigned effective=0;
    LoadLevel level=LoadLevel::Green;
    LoadSource source=LoadSource::Unavailable;
};

HWND g_hwnd{};
HANDLE g_singleInstanceMutex{};
HFONT g_font{}, g_metricsFont{}, g_smallFont{};
HBITMAP g_nvidiaLogo{};
std::array<HBITMAP,16> g_logoGlow{};
HBRUSH g_backgroundBrush{};
HDC g_logoDc{};
HGDIOBJ g_logoOldBitmap{};
HDC g_backbufferDc{};
HBITMAP g_backbufferBitmap{};
HGDIOBJ g_backbufferOldBitmap{};
int g_backbufferWidth=0, g_backbufferHeight=0;

void cleanupBackbuffer() {
    if(g_backbufferDc) {
        if(g_backbufferOldBitmap && g_backbufferOldBitmap!=HGDI_ERROR)
            SelectObject(g_backbufferDc,g_backbufferOldBitmap);
        DeleteDC(g_backbufferDc);
        g_backbufferDc=nullptr;
    }
    g_backbufferOldBitmap=nullptr;
    if(g_backbufferBitmap) {
        DeleteObject(g_backbufferBitmap);
        g_backbufferBitmap=nullptr;
    }
    g_backbufferWidth=0;
    g_backbufferHeight=0;
}

bool ensureBackbuffer(HDC screenDc,int width,int height) {
    if(!screenDc || width<=0 || height<=0) {
        cleanupBackbuffer();
        return false;
    }
    if(g_backbufferDc && g_backbufferBitmap && g_backbufferOldBitmap &&
       g_backbufferOldBitmap!=HGDI_ERROR &&
       g_backbufferWidth==width && g_backbufferHeight==height) return true;

    cleanupBackbuffer();
    g_backbufferDc=CreateCompatibleDC(screenDc);
    if(g_backbufferDc) {
        g_backbufferBitmap=CreateCompatibleBitmap(screenDc,width,height);
        if(g_backbufferBitmap) {
            HGDIOBJ oldBitmap=SelectObject(g_backbufferDc,g_backbufferBitmap);
            if(oldBitmap && oldBitmap!=HGDI_ERROR) {
                g_backbufferOldBitmap=oldBitmap;
                g_backbufferWidth=width;
                g_backbufferHeight=height;
                return true;
            }
        }
    }
    cleanupBackbuffer();
    return false;
}
constexpr int ISLAND_WIDTH=520;
std::array<std::wstring,7> g_compactParts{};
struct CompactMeasurements {
    std::array<SIZE,7> sizes{};
    int totalWidth=0;
    int activeSegments=0;
    HGDIOBJ font{};
    UINT dpi=0;
    bool valid=false;

    void update(HDC dc,UINT currentDpi) {
        HGDIOBJ currentFont=GetCurrentObject(dc,OBJ_FONT);
        if(valid && font==currentFont && dpi==currentDpi) return;
        sizes={};
        totalWidth=0;
        activeSegments=0;
        valid=true;
        for(size_t i=0;i<g_compactParts.size();++i) {
            const auto& part=g_compactParts[i];
            if(part.empty()) continue;
            if(!GetTextExtentPoint32W(dc,part.c_str(),static_cast<int>(part.size()),&sizes[i]))
                valid=false; // Retry failed measurements on the next paint.
            totalWidth+=sizes[i].cx;
            activeSegments++;
        }
        font=currentFont;
        dpi=currentDpi;
    }
} g_compactMeasurements;
static LoadDecision g_cachedLoadDecision;  // Cached from refreshDisplayCache
struct ExpandedDisplay {
    std::array<std::wstring,9> values{};
} g_expandedDisplay;
constexpr const wchar_t* EXPANDED_LABELS[]={
    L"GPU Load",L"Temp",L"Power",
    L"VRAM",L"Usage",L"Perf. State",
    L"Fan Mode",L"Fan 1 (rpm)",L"Fan 2"
};

RECT expandedCell(int width,int row,int column) {
    // Three fixed label/value pairs keep text positions stable as readings change.
    constexpr int padding=16, gap=12;
    int pairWidth=(width-2*padding-2*gap)/3;
    int left=padding+(column/2)*(pairWidth+gap);
    // Fan units live in the label; numeric-only values need less room.
    int split=left+((row==2 && column>=2) ? pairWidth*65/100 : pairWidth/2);
    return {column%2 ? split : left,45+row*27,
            column%2 ? left+pairWidth : split-4,72+row*27};
}
POINT g_dragStart{};
bool g_dragging=false;
bool g_expanded=false;
ULONGLONG g_expandStarted=0;
constexpr ULONGLONG EXPAND_DURATION_MS=800;
bool g_trackingMouse=false;
bool g_hoverConsumed=false;
bool g_contextOpen=false;
bool g_userHidden=false;
bool g_hoverHidden=false;
bool g_autoHideOnHover=true;
bool g_hotkeyRegistered=false;
bool g_fanHotkeyRegistered=false;
bool g_contextHotkeyRegistered=false;
int g_hotkeyChoice=0;
const UINT_PTR STATS_TIMER_ID=1;
const UINT_PTR HOVER_TIMER_ID=2;
const UINT_PTR RESHOW_TIMER_ID=3;
const UINT_PTR ANIMATION_TIMER_ID=4;
const int HOTKEY_ID=1;
const int FAN_HOTKEY_ID=2;
const int CONTEXT_HOTKEY_ID=3;
const UINT WM_SHOW_EXISTING_ISLAND=WM_APP+1;
const wchar_t SINGLE_INSTANCE_MUTEX[]=L"Local\\X1AIIsland.SingleInstance";
const COLORREF NVIDIA_GREEN=RGB(119,185,1);
const BYTE ISLAND_OPACITY=217; // 85% keeps expanded telemetry clear while retaining translucency.

struct HotkeyOption {
    UINT modifiers;
    UINT key;
    const wchar_t* label;
};

const HotkeyOption HOTKEYS[] = {
    {MOD_CONTROL, 'D', L"Ctrl+D"},
    {MOD_ALT, 'D', L"Alt+D"},
    {MOD_CONTROL|MOD_ALT, 'D', L"Ctrl+Alt+D"}
};

const wchar_t* SETTINGS_KEY=L"Software\\X1AIIsland";

int loadHotkeyChoice() {
    DWORD value=0, size=sizeof(value);
    if(RegGetValueW(HKEY_CURRENT_USER,SETTINGS_KEY,L"HotkeyChoice",RRF_RT_REG_DWORD,nullptr,&value,&size)==ERROR_SUCCESS
       && value < ARRAYSIZE(HOTKEYS)) return static_cast<int>(value);
    return 0;
}

void saveHotkeyChoice(int choice) {
    HKEY key{};
    if(RegCreateKeyExW(HKEY_CURRENT_USER,SETTINGS_KEY,0,nullptr,0,KEY_SET_VALUE,nullptr,&key,nullptr)==ERROR_SUCCESS) {
        DWORD value=static_cast<DWORD>(choice);
        RegSetValueExW(key,L"HotkeyChoice",0,REG_DWORD,reinterpret_cast<const BYTE*>(&value),sizeof(value));
        RegCloseKey(key);
    }
}

bool loadAutoHideOnHover() {
    DWORD value=1, size=sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER,SETTINGS_KEY,L"AutoHideOnHover",RRF_RT_REG_DWORD,nullptr,&value,&size)!=ERROR_SUCCESS || value != 0;
}

void saveAutoHideOnHover(bool enabled) {
    HKEY key{};
    if(RegCreateKeyExW(HKEY_CURRENT_USER,SETTINGS_KEY,0,nullptr,0,KEY_SET_VALUE,nullptr,&key,nullptr)==ERROR_SUCCESS) {
        DWORD value=enabled ? 1 : 0;
        RegSetValueExW(key,L"AutoHideOnHover",0,REG_DWORD,reinterpret_cast<const BYTE*>(&value),sizeof(value));
        RegCloseKey(key);
    }
}

bool registerToggleHotkey(HWND hwnd,int choice) {
    if(g_hotkeyRegistered) {
        UnregisterHotKey(hwnd,HOTKEY_ID);
        g_hotkeyRegistered=false;
    }
    const auto& option=HOTKEYS[choice];
    g_hotkeyRegistered=RegisterHotKey(hwnd,HOTKEY_ID,option.modifiers|MOD_NOREPEAT,option.key)!=FALSE;
    return g_hotkeyRegistered;
}

void selectHotkey(HWND hwnd,int choice) {
    if(choice<0 || choice>=static_cast<int>(ARRAYSIZE(HOTKEYS)) || choice==g_hotkeyChoice) return;
    int previous=g_hotkeyChoice;
    g_hotkeyChoice=choice;
    if(registerToggleHotkey(hwnd,choice)) {
        saveHotkeyChoice(choice);
    } else {
        g_hotkeyChoice=previous;
        registerToggleHotkey(hwnd,previous);
        MessageBoxW(hwnd,L"That shortcut is already in use by another application.",L"X1 AI Island",MB_OK|MB_ICONWARNING);
    }
}

void updateStats();
bool refreshDisplayCache();
LoadLevel loadLevel(const Stats& s);

bool runningOnBattery() {
    SYSTEM_POWER_STATUS status{};
    return GetSystemPowerStatus(&status) && status.ACLineStatus==0;
}

UINT statsIntervalMs() {
    return runningOnBattery() ? 2000U : 1000U;
}

UINT animationIntervalMs() {
    const bool warning=loadLevel(g_stats)!=LoadLevel::Green;
    if(runningOnBattery()) return warning ? 200U : 400U;
    return warning ? 100U : 250U;
}

void startStats(HWND hwnd) {
    if(IsWindowVisible(hwnd) && !g_userHidden && !g_hoverHidden)
        SetTimer(hwnd,STATS_TIMER_ID,statsIntervalMs(),nullptr);
}

void startAnimation(HWND hwnd) {
    if(IsWindowVisible(hwnd) && !g_userHidden && !g_hoverHidden)
        SetTimer(hwnd,ANIMATION_TIMER_ID,animationIntervalMs(),nullptr);
}

void stopMonitoring(HWND hwnd) {
    KillTimer(hwnd,STATS_TIMER_ID);
    KillTimer(hwnd,ANIMATION_TIMER_ID);
}

void refreshNow(HWND hwnd) {
    updateStats();
    if(refreshDisplayCache()) InvalidateRect(hwnd,nullptr,FALSE);
}

void rescheduleMonitoring(HWND hwnd) {
    stopMonitoring(hwnd);
    startStats(hwnd);
    startAnimation(hwnd);
}

void ensureTopmostVisible(HWND hwnd) {
    if(IsWindowVisible(hwnd) && !g_userHidden && !g_hoverHidden)
        SetWindowPos(hwnd,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
}

void showIsland(HWND hwnd) {
    g_userHidden=false;
    g_hoverHidden=false;
    KillTimer(hwnd,RESHOW_TIMER_ID);
    ShowWindow(hwnd,SW_SHOWNOACTIVATE);
    ensureTopmostVisible(hwnd);
    refreshNow(hwnd);
    rescheduleMonitoring(hwnd);
}

void toggleIsland(HWND hwnd) {
    if(g_userHidden || !IsWindowVisible(hwnd)) {
        showIsland(hwnd);
    } else {
        g_userHidden=true;
        g_hoverHidden=false;
        KillTimer(hwnd,HOVER_TIMER_ID);
        KillTimer(hwnd,RESHOW_TIMER_ID);
        stopMonitoring(hwnd);
        ShowWindow(hwnd,SW_HIDE);
    }
}

void cancelHover(HWND hwnd) {
    KillTimer(hwnd,HOVER_TIMER_ID);
    g_trackingMouse=false;
    g_hoverConsumed=false;
}

void setAutoHideOnHover(HWND hwnd,bool enabled) {
    if(g_autoHideOnHover==enabled) return;
    g_autoHideOnHover=enabled;
    saveAutoHideOnHover(enabled);
    cancelHover(hwnd);
    if(!enabled) {
        KillTimer(hwnd,RESHOW_TIMER_ID);
        if(g_hoverHidden && !g_userHidden) showIsland(hwnd);
    }
}

bool cursorInside(HWND hwnd) {
    POINT p{};
    RECT r{};
    return GetCursorPos(&p) && GetWindowRect(hwnd,&r) && PtInRect(&r,p);
}

LoadLevel levelForPercent(unsigned value) {
    if(value>=80) return LoadLevel::Red;
    if(value>=50) return LoadLevel::Yellow;
    return LoadLevel::Green;
}

LoadDecision assessLoad(const Stats& s) {
    LoadDecision result{};
    result.gpu=s.utilOk ? (std::min)(s.gpu,100U) : 0;
    bool vramAvailable=s.memoryOk && s.total;
    result.vram=vramAvailable
        ? (std::min)(static_cast<unsigned>((s.used*100ULL)/s.total),100U)
        : 0;

    // The higher available metric drives the single status border.
    // GPU wins ties.
    if(s.utilOk && (!vramAvailable || result.gpu>=result.vram)) {
        result.source=LoadSource::GPU;
        result.effective=result.gpu;
    } else if(vramAvailable) {
        result.source=LoadSource::VRAM;
        result.effective=result.vram;
    }

    result.level=levelForPercent(result.effective);
    return result;
}

LoadLevel loadLevel(const Stats& s) {
    return assessLoad(s).level;
}

const wchar_t* fanModeName(DWORD mode) {
    if(mode==X1_FAN_MODE_COOL) return L"Cool";
    if(mode==X1_FAN_MODE_AGGRESSIVE) return L"Aggressive";
    if(mode==X1_FAN_MODE_OFF_60C) return L"OFF → 60°C";
    return L"BIOS Auto";
}

std::wstring formatText(const wchar_t* format,...) {
    wchar_t buffer[256]{};
    va_list args;
    va_start(args,format);
    _vsnwprintf_s(buffer,ARRAYSIZE(buffer),_TRUNCATE,format,args);
    va_end(args);
    return buffer;
}

INT_PTR CALLBACK AboutDialogProc(HWND dialog,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_INITDIALOG: {
        HBITMAP logo=LoadBitmapW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(IDB_3S_LOGO));
        SetWindowLongPtrW(dialog,DWLP_USER,reinterpret_cast<LONG_PTR>(logo));
        SendDlgItemMessageW(dialog,IDC_ABOUT_LOGO,STM_SETIMAGE,IMAGE_BITMAP,
                            reinterpret_cast<LPARAM>(logo));
        SendDlgItemMessageW(dialog,IDC_ABOUT_VERSION,WM_SETFONT,
                            reinterpret_cast<WPARAM>(g_metricsFont),TRUE);

        HWND owner=GetWindow(dialog,GW_OWNER);
        HMONITOR monitor=MonitorFromWindow(owner ? owner : dialog,MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{sizeof(info)};
        RECT window{};
        if(GetMonitorInfoW(monitor,&info) && GetWindowRect(dialog,&window)) {
            int width=window.right-window.left;
            int height=window.bottom-window.top;
            int x=info.rcWork.left+(info.rcWork.right-info.rcWork.left-width)/2;
            int y=info.rcWork.top+(info.rcWork.bottom-info.rcWork.top-height)/2;
            SetWindowPos(dialog,HWND_TOP,x,y,0,0,SWP_NOSIZE|SWP_NOACTIVATE);
        }
        return TRUE;
    }
    case WM_CTLCOLORDLG:
        return reinterpret_cast<INT_PTR>(GetStockObject(WHITE_BRUSH));
    case WM_CTLCOLORSTATIC: {
        HDC dc=reinterpret_cast<HDC>(wp);
        HWND control=reinterpret_cast<HWND>(lp);
        SetBkMode(dc,TRANSPARENT);
        int id=GetDlgCtrlID(control);
        if(id==IDC_ABOUT_VERSION || id==IDC_ABOUT_TITLE) SetTextColor(dc,RGB(52,148,245));
        else if(id==IDC_ABOUT_SUBTITLE) SetTextColor(dc,RGB(86,104,120));
        else if(id==IDC_ABOUT_CREDIT) SetTextColor(dc,RGB(105,105,105));
        return reinterpret_cast<INT_PTR>(GetStockObject(WHITE_BRUSH));
    }
    case WM_COMMAND:
        if(LOWORD(wp)==IDOK || LOWORD(wp)==IDCANCEL) {
            EndDialog(dialog,LOWORD(wp));
            return TRUE;
        }
        break;
    case WM_DESTROY: {
        HBITMAP logo=reinterpret_cast<HBITMAP>(GetWindowLongPtrW(dialog,DWLP_USER));
        if(logo) DeleteObject(logo);
        return TRUE;
    }
    }
    return FALSE;
}

void showAbout(HWND hwnd) {
    DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(IDD_ABOUT_DIALOG),
                    hwnd,AboutDialogProc,0);
}

BYTE channel(double value) {
    return static_cast<BYTE>((std::max)(0.0,(std::min)(255.0,value)));
}

constexpr size_t PULSE_LUT_SIZE=360;
using PulseLut=std::array<std::array<COLORREF,PULSE_LUT_SIZE>,3>;

const PulseLut& pulseLut() {
    static const PulseLut lut=[] {
        PulseLut result{};
        for(size_t i=0;i<PULSE_LUT_SIZE;++i) {
            double phase=6.283185307179586*static_cast<double>(i)/PULSE_LUT_SIZE;
            double rWave=((std::sin)(phase)+1.0)*0.5;
            double gWave=((std::sin)(phase+0.55)+1.0)*0.5;
            double bWave=((std::sin)(phase+1.10)+1.0)*0.5;
            double breath=0.45+0.55*gWave;
            result[0][i]=RGB(channel(119.0*breath),channel(185.0*breath),channel(1.0+4.0*bWave));
            result[1][i]=RGB(channel(205.0+50.0*rWave),channel(145.0+100.0*gWave),channel(4.0+24.0*bWave));
            result[2][i]=RGB(channel(170.0+85.0*rWave),channel(5.0+42.0*gWave),channel(5.0+30.0*bWave));
        }
        return result;
    }();
    return lut;
}

size_t loadLevelIndex(LoadLevel level) {
    if(level==LoadLevel::Yellow) return 1;
    if(level==LoadLevel::Red) return 2;
    return 0;
}

COLORREF animatedBorderColor(LoadLevel level,ULONGLONG now) {
    ULONGLONG period=level==LoadLevel::Green ? 2400ULL :
                     (level==LoadLevel::Yellow ? 1400ULL : 1050ULL);
    size_t phaseIndex=static_cast<size_t>((now%period)*PULSE_LUT_SIZE/period);
    return pulseLut()[loadLevelIndex(level)][phaseIndex];
}

void drawNeonBorder(HDC dc,const RECT& rc,LoadLevel level,ULONGLONG now) {
    COLORREF accent=animatedBorderColor(level,now);
    // Keep the phosphor halo inside the rounded window region. Each
    // one-pixel contour is preblended against the Island's dark background.
    const double halo[]={0.72,0.38,0.19,0.08};
    HGDIOBJ oldPen=SelectObject(dc,GetStockObject(DC_PEN));
    HGDIOBJ oldBrush=SelectObject(dc,GetStockObject(NULL_BRUSH));
    COLORREF oldColor=GetDCPenColor(dc);
    for(int i=3;i>=0;--i) {
        double strength=halo[i];
        SetDCPenColor(dc,RGB(
            channel(18.0+(GetRValue(accent)-18.0)*strength),
            channel(18.0+(GetGValue(accent)-18.0)*strength),
            channel(20.0+(GetBValue(accent)-20.0)*strength)));
        int inset=i+2;
        int radius=24-2*inset;
        RoundRect(dc,inset,inset,rc.right-inset,rc.bottom-inset,radius,radius);
    }
    // A lightly whitened core reads as emitted light rather than a flat line.
    const double white=0.24;
    SetDCPenColor(dc,RGB(
        channel(GetRValue(accent)+(255.0-GetRValue(accent))*white),
        channel(GetGValue(accent)+(255.0-GetGValue(accent))*white),
        channel(GetBValue(accent)+(255.0-GetBValue(accent))*white)));
    RoundRect(dc,1,1,rc.right-1,rc.bottom-1,22,22);
    SetDCPenColor(dc,oldColor);
    SelectObject(dc,oldBrush);
    SelectObject(dc,oldPen);
}

COLORREF gpuTextColor(const Stats& s,ULONGLONG now) {
    if(!s.utilOk) return RGB(110,110,116);
    LoadLevel level=levelForPercent((std::min)(s.gpu,100U));

    return animatedBorderColor(level,now);
}

void drawGpuName(HDC dc,const wchar_t* text,const RECT& bounds,const Stats& s,ULONGLONG now) {
    const UINT format=DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS;
    COLORREF accent=gpuTextColor(s,now);
    COLORREF oldColor=GetTextColor(dc);
    if(s.utilOk) {
        // A small two-pixel halo keeps the compact label legible without
        // spreading into the adjacent logo or telemetry.
        const POINT directions[]={{-1,-1},{0,-1},{1,-1},{-1,0},{1,0},{-1,1},{0,1},{1,1}};
        for(int radius=2;radius>=1;--radius) {
            double strength=radius==2 ? 0.10 : 0.28;
            SetTextColor(dc,RGB(
                channel(18.0+(GetRValue(accent)-18.0)*strength),
                channel(18.0+(GetGValue(accent)-18.0)*strength),
                channel(20.0+(GetBValue(accent)-20.0)*strength)));
            for(const auto& direction:directions) {
                RECT halo=bounds;
                OffsetRect(&halo,direction.x*radius,direction.y*radius);
                DrawTextW(dc,text,-1,&halo,format);
            }
        }
        const double white=0.24;
        accent=RGB(
            channel(GetRValue(accent)+(255.0-GetRValue(accent))*white),
            channel(GetGValue(accent)+(255.0-GetGValue(accent))*white),
            channel(GetBValue(accent)+(255.0-GetBValue(accent))*white));
    }
    SetTextColor(dc,accent);
    RECT core=bounds;
    DrawTextW(dc,text,-1,&core,format);
    SetTextColor(dc,oldColor);
}

void updateStats() {
    if (!g_nvml.ready) {
        g_nvml.load();
    }
    Stats s{};
    if (g_nvml.ready) {
        nvmlUtilization_t u{};
        nvmlMemory_t m{};
        unsigned t=0, p=0, ps=0;
        // A laptop driver may temporarily reject utilization queries while
        // still providing memory, temperature and power. Read independently.
        s.utilOk = g_nvml.util(g_nvml.device,&u)==0;
        s.memoryOk = g_nvml.memory(g_nvml.device,&m)==0;
        s.tempOk = g_nvml.temp(g_nvml.device,0,&t)==0;
        if(s.utilOk) s.gpu=u.gpu;
        if(s.memoryOk) { s.used=m.used; s.total=m.total; }
        if(s.tempOk) s.temp=t;
        if (g_nvml.power && g_nvml.power(g_nvml.device,&p)==0) s.watts=p/1000.0;
        s.pstateOk = g_nvml.performanceState && g_nvml.performanceState(g_nvml.device,&ps)==0;
        if(s.pstateOk) s.pstate=ps;
        s.ok = s.utilOk || s.memoryOk || s.tempOk || s.watts>=0 || s.pstateOk;
        if (!s.ok) {
            // Driver may have been updated, restarted, or disconnected.
            // Safely unload so next interval can cleanly re-initialize NVML.
            g_nvml.unload();
        }
    }
    g_stats=s;
    g_fanReader.update();
}

void resetToTopCenter(HWND hwnd) {
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor);
    RECT window{};
    GetWindowRect(hwnd, &window);
    const int width = window.right - window.left;
    const int x = monitor.rcWork.left + (monitor.rcWork.right - monitor.rcWork.left - width) / 2;
    const int y = monitor.rcWork.top + 36;
    SetWindowPos(hwnd, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
}

void setWindowSize() {
    int w = ISLAND_WIDTH;
    int h = g_expanded ? 128 : 46;
    RECT r{}; GetWindowRect(g_hwnd,&r);
    SetWindowPos(g_hwnd,HWND_TOPMOST,r.left,r.top,w,h,SWP_NOACTIVATE|SWP_SHOWWINDOW);
    HRGN region=CreateRoundRectRgn(0,0,w+1,h+1,24,24);
    if(region && !SetWindowRgn(g_hwnd,region,TRUE)) DeleteObject(region);
}

std::array<std::wstring,7> compactSegments() {
    std::array<std::wstring,7> parts{};
    parts[0]=g_stats.utilOk ? formatText(L"%u%%",g_stats.gpu) : L"N/A";
    if(g_stats.memoryOk) {
        constexpr double GIB=1073741824.0;
        double usedGB=g_stats.used/GIB;
        double totalGB=g_stats.total/GIB;
        if(g_stats.total%1073741824ULL==0)
            parts[1]=formatText(L"%.1f/%lluG",usedGB,g_stats.total/1073741824ULL);
        else
            parts[1]=formatText(L"%.1f/%.1fG",usedGB,totalGB);
    } else {
        parts[1]=L"VRAM N/A";
    }
    parts[2]=g_stats.pstateOk ? formatText(L"P%u",g_stats.pstate) : L"P?";
    parts[3]=g_stats.tempOk ? formatText(L"%u\u00B0C",g_stats.temp) : L"Temp N/A";
    parts[4]=g_stats.watts>=0 ? formatText(L"%.0fW",g_stats.watts) : L"--W";
    if(g_fans.ok && g_fans.mode==X1_FAN_MODE_COOL) parts[5]=L"COOL";
    if(g_fans.ok && g_fans.mode==X1_FAN_MODE_AGGRESSIVE) parts[5]=L"AGGR";
    if(g_fans.ok && g_fans.mode==X1_FAN_MODE_OFF_60C) parts[5]=L"OFF 60";
    parts[6]=g_fans.ok ? formatText(L"F %lu",(std::max)(g_fans.fan1,g_fans.fan2)) : L"F --";
    return parts;
}

std::wstring compactMetrics() {
    auto parts=compactSegments();
    std::wstring result;
    for(const auto& part:parts) {
        if(part.empty()) continue;
        if(!result.empty()) result.push_back(L' ');
        result+=part;
    }
    return result;
}

bool refreshDisplayCache() {
    auto parts=compactSegments();
    bool compactChanged=parts!=g_compactParts;
    if(compactChanged) {
        g_compactParts=std::move(parts);
        g_compactMeasurements.valid=false;
    }
    LoadDecision decision=assessLoad(g_stats);
    bool colorChanged=decision.level!=g_cachedLoadDecision.level;
    g_cachedLoadDecision=decision;
    ExpandedDisplay next;
    auto& values=next.values;
    values[0]=g_stats.utilOk ? formatText(L"%u%%",decision.gpu) : L"N/A";
    values[1]=g_stats.tempOk ? formatText(L"%u\u00B0C",g_stats.temp) : L"N/A";
    values[2]=g_stats.watts>=0 ? formatText(L"%.1fW",g_stats.watts) : L"N/A";
    values[3]=g_stats.memoryOk
        ? formatText(L"%.1fGB",g_stats.used/1073741824.0)
        : L"N/A";
    values[4]=g_stats.memoryOk ? formatText(L"%u%%",decision.vram) : L"N/A";
    values[5]=g_stats.pstateOk ? formatText(L"P%u",g_stats.pstate) : L"N/A";
    values[6]=g_fans.ok ? fanModeName(g_fans.mode) : L"N/A";
    values[7]=g_fans.ok ? formatText(L"%lu",g_fans.fan1) : L"N/A";
    values[8]=g_fans.ok ? formatText(L"%lu",g_fans.fan2) : L"N/A";
    bool expandedChanged=next.values!=g_expandedDisplay.values;
    g_expandedDisplay=std::move(next);
    return compactChanged || colorChanged || (g_expanded && expandedChanged);
}

void requestFanMode(HWND hwnd,DWORD mode) {
    if(!g_fanReader.requestMode(mode))
        MessageBoxW(hwnd,L"X1FanService is unavailable.",L"X1 AI Island",
                    MB_OK|MB_ICONERROR);
}

void showFanModeMenu(HWND hwnd) {
    cancelHover(hwnd);
    HMENU menu=CreatePopupMenu();
    AppendMenuW(menu,MF_STRING,200,L"&BIOS Auto (default)");
    AppendMenuW(menu,MF_STRING,201,L"&Cool");
    AppendMenuW(menu,MF_STRING,202,L"&Aggressive");
    AppendMenuW(menu,MF_STRING,203,L"&OFF → 60°C");

    RECT r{}; GetWindowRect(hwnd,&r);
    POINT p{r.left+(r.right-r.left)/2,r.bottom};
    SetForegroundWindow(hwnd);
    SendMessageW(hwnd,WM_UPDATEUISTATE,MAKEWPARAM(UIS_CLEAR,UISF_HIDEACCEL),0);
    g_contextOpen=true;
    int cmd=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,hwnd,nullptr);
    g_contextOpen=false;
    DestroyMenu(menu);
    PostMessageW(hwnd,WM_NULL,0,0);
    if(cmd>=200 && cmd<=203) requestFanMode(hwnd,static_cast<DWORD>(cmd-200));
}

void drawNvidiaLogo(HDC dc,int x,int y,ULONGLONG now) {
    if(!g_nvidiaLogo) return;
    if(!g_logoDc) {
        g_logoDc=CreateCompatibleDC(dc);
        if(!g_logoDc) return;
        g_logoOldBitmap=SelectObject(g_logoDc,g_nvidiaLogo);
        // Build the silhouette blur once; animation frames only blit the cache.
        std::array<COLORREF,32*22> pixels{};
        for(int py=0;py<22;++py)
            for(int px=0;px<32;++px)
                pixels[py*32+px]=GetPixel(g_logoDc,px,py);
        std::array<double,38*28> mask{};
        for(int py=0;py<28;++py) {
            for(int px=0;px<38;++px) {
                double sum=0.0,weights=0.0;
                for(int dy=-3;dy<=3;++dy) {
                    for(int dx=-3;dx<=3;++dx) {
                        double weight=std::exp(-(dx*dx+dy*dy)/3.92);
                        weights+=weight;
                        int sx=px-3+dx,sy=py-3+dy;
                        if(sx>=0 && sx<32 && sy>=0 && sy<22) {
                            COLORREF sample=pixels[sy*32+sx];
                            sum+=weight*(std::max)(0.0,
                                (GetGValue(sample)-GetRValue(sample))/66.0);
                        }
                    }
                }
                mask[py*38+px]=sum/weights;
            }
        }
        for(size_t frame=0;frame<g_logoGlow.size();++frame) {
            g_logoGlow[frame]=CreateCompatibleBitmap(dc,38,28);
            if(!g_logoGlow[frame]) continue;
            SelectObject(g_logoDc,g_logoGlow[frame]);
            double brightness=0.25+0.75*frame/(g_logoGlow.size()-1);
            for(int py=0;py<28;++py) {
                for(int px=0;px<38;++px) {
                    double glow=brightness*mask[py*38+px];
                    COLORREF original=RGB(18,18,20);
                    if(px>=3 && px<35 && py>=3 && py<25)
                        original=pixels[(py-3)*32+px-3];
                    // Keep the green artwork intact; only the surrounding
                    // dark pixels receive the fixed, near-white phosphor tint.
                    COLORREF color=GetGValue(original)>GetRValue(original)+12
                        ? original : RGB(channel(18.0+220.0*glow),
                                         channel(18.0+237.0*glow),
                                         channel(20.0+213.0*glow));
                    SetPixelV(g_logoDc,px,py,color);
                }
            }
        }
    }
    static const std::array<BYTE,PULSE_LUT_SIZE> glowFrameLut=[] {
        std::array<BYTE,PULSE_LUT_SIZE> result{};
        for(size_t i=0;i<PULSE_LUT_SIZE;++i) {
            double phase=6.283185307179586*static_cast<double>(i)/PULSE_LUT_SIZE;
            double breath=0.5+0.5*(std::sin)(phase);
            result[i]=static_cast<BYTE>(breath*(g_logoGlow.size()-1)+0.5);
        }
        return result;
    }();
    constexpr ULONGLONG LOGO_GLOW_PERIOD_MS=2800;
    size_t phaseIndex=static_cast<size_t>(
        (now%LOGO_GLOW_PERIOD_MS)*PULSE_LUT_SIZE/LOGO_GLOW_PERIOD_MS);
    size_t frame=glowFrameLut[phaseIndex];
    if(g_logoGlow[frame]) {
        SelectObject(g_logoDc,g_logoGlow[frame]);
        BitBlt(dc,x-3,y-3,38,28,g_logoDc,0,0,SRCCOPY);
    } else {
        SelectObject(g_logoDc,g_nvidiaLogo);
        BitBlt(dc,x,y,32,22,g_logoDc,0,0,SRCCOPY);
    }
}

void paint(HWND hwnd) {
    // Skip rendering entirely when the island is hidden (user or auto-hide).
    if(g_userHidden || g_hoverHidden) {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd,&ps);
        EndPaint(hwnd,&ps);
        return;
    }

    PAINTSTRUCT ps{};
    HDC screenDc=BeginPaint(hwnd,&ps);
    RECT rc{}; GetClientRect(hwnd,&rc);
    int width=rc.right-rc.left;
    int height=rc.bottom-rc.top;
    if(!screenDc || width<=0 || height<=0) {
        EndPaint(hwnd,&ps);
        return;
    }

    ensureBackbuffer(screenDc,width,height);

    HDC dc=g_backbufferDc ? g_backbufferDc : screenDc;
    FillRect(dc,&rc,g_backgroundBrush);

    const auto& decision = g_cachedLoadDecision;
    ULONGLONG now=GetTickCount64();

    drawNeonBorder(dc,rc,decision.level,now);

    SetBkMode(dc,TRANSPARENT);
    HGDIOBJ oldFont=GetCurrentObject(dc,OBJ_FONT);
    if(g_font) SelectObject(dc,g_font);

    drawNvidiaLogo(dc,10,12,now);
    // The GPU name reflects GPU utilization only. The border continues to
    // reflect the higher pressure of GPU utilization and VRAM fill.
    RECT nameLine={47,4,g_expanded ? width-16 : 121,42};
    drawGpuName(dc,g_nvml.deviceLabel,nameLine,g_stats,now);

    SetTextColor(dc,RGB(242,242,245));

    if(g_metricsFont) SelectObject(dc,g_metricsFont);
    const auto& parts=g_compactParts;
    g_compactMeasurements.update(dc,GetDpiForWindow(hwnd));
    const auto& sizes=g_compactMeasurements.sizes;
    const int totalWidth=g_compactMeasurements.totalWidth;
    const int activeSegments=g_compactMeasurements.activeSegments;
    const int left=126;
    const int right=rc.right-4;
    int extra=(std::max)(0,right-left-totalWidth);
    int gapCount=(std::max)(1,activeSegments-1);
    int gap=extra/gapCount;
    int remainder=extra%gapCount;
    int x=left;
    int drawn=0;
    float progress=g_expanded ? (std::min)(1.0f,
        static_cast<float>(now-g_expandStarted)/EXPAND_DURATION_MS) : 0.0f;
    // Smooth ease-out cubic for natural deceleration
    float t=progress;
    float travel=1.0f-(1.0f-t)*(1.0f-t)*(1.0f-t);
    bool moving=g_expanded && progress<1.0f;
    // Compact order differs from the detail grid; fan summary follows the faster fan.
    const int destinations[]={0,3,5,1,2,6,
        g_fans.fan1>=g_fans.fan2 ? 7 : 8};
    for(size_t i=0;i<parts.size();++i) {
        if(parts[i].empty()) continue;
        if(i==5 && g_fans.mode==X1_FAN_MODE_COOL) {
            SetTextColor(dc,NVIDIA_GREEN);
        } else if(i==5 && g_fans.mode==X1_FAN_MODE_AGGRESSIVE) {
            LoadLevel badgeLevel=decision.level==LoadLevel::Red ? LoadLevel::Red : LoadLevel::Yellow;
            SetTextColor(dc,animatedBorderColor(badgeLevel,now));
        } else if(i==5 && g_fans.mode==X1_FAN_MODE_OFF_60C) {
            // OFF_60C uses yellow text (between COOL green and AGGR yellow/red)
            SetTextColor(dc,RGB(255,255,0));
        } else {
            SetTextColor(dc,RGB(242,242,245));
        }
        int y=(46-sizes[i].cy)/2;
        if(!g_expanded || moving) {
            int drawX=x,drawY=y;
            if(moving) {
                int index=destinations[i];
                RECT target=expandedCell(width,index/3,(index%3)*2+1);
                int targetX=target.right-sizes[i].cx;
                int targetY=(target.top+target.bottom-sizes[i].cy)/2;
                // Subpixel positioning for smooth motion
                float subX=x+static_cast<float>((targetX-x)*travel);
                float subY=y+static_cast<float>((targetY-y)*travel);
                drawX=static_cast<int>(subX);
                drawY=static_cast<int>(subY);
                // Simple alpha fade: dim at midpoint, restore smoothly
                float alpha=1.0f-0.3f*(4.0f*progress*(1.0f-progress));
                COLORREF source=GetTextColor(dc);
                int red=static_cast<int>(GetRValue(source)*alpha);
                int green=static_cast<int>(GetGValue(source)*alpha);
                int blue=static_cast<int>(GetBValue(source)*alpha);
                SetTextColor(dc,RGB(red,green,blue));
            }
            TextOutW(dc,drawX,drawY,parts[i].c_str(),static_cast<int>(parts[i].size()));
        }
        drawn++;
        if(drawn<activeSegments)
            x+=sizes[i].cx+gap+(drawn<=remainder?1:0);
    }

    if(g_expanded) {
        // Fade in labels smoothly during animation
        float labelAlpha=moving ? progress : 1.0f;
        for(int row=0;row<3;++row) {
            for(int pair=0;pair<3;++pair) {
                int index=row*3+pair;
                RECT label=expandedCell(width,row,pair*2);
                RECT value=expandedCell(width,row,pair*2+1);
                if(g_smallFont) SelectObject(dc,g_smallFont);
                // Labels fade in from gray to full brightness
                int labelGray=static_cast<int>(155+(90-155)*(1.0f-labelAlpha));
                SetTextColor(dc,RGB(labelGray,labelGray,labelGray+8));
                DrawTextW(dc,EXPANDED_LABELS[index],-1,&label,
                    DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS);
                if(g_metricsFont) SelectObject(dc,g_metricsFont);
                // Values fade in with labels
                int valueGray=static_cast<int>(242+(90-242)*(1.0f-labelAlpha));
                SetTextColor(dc,RGB(valueGray,valueGray,valueGray+3));
                bool inFlight=false;
                if(moving) {
                    for(size_t segment=0;segment<parts.size();++segment)
                        if(!parts[segment].empty() && destinations[segment]==index)
                            inFlight=true;
                }
                if(!inFlight)
                    DrawTextW(dc,g_expandedDisplay.values[index].c_str(),-1,&value,
                        DT_RIGHT|DT_VCENTER|DT_SINGLELINE|DT_END_ELLIPSIS);
            }
        }
    }
    if(oldFont) SelectObject(dc,oldFont);
    if(g_backbufferDc) {
        BitBlt(screenDc,0,0,width,height,g_backbufferDc,0,0,SRCCOPY);
    }
    EndPaint(hwnd,&ps);
}

LRESULT CALLBACK WndProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
    switch(msg) {
    case WM_UPDATEUISTATE: {
        LRESULT result=DefWindowProcW(hwnd,msg,wp,lp);
        // Mouse input can reinitialize cues after a WM_CHANGEUISTATE request.
        // Keep accelerator cues visible for this window, without changing focus cues.
        DefWindowProcW(hwnd,WM_UPDATEUISTATE,MAKEWPARAM(UIS_CLEAR,UISF_HIDEACCEL),0);
        return result;
    }
    case WM_ENTERMENULOOP:
        SendMessageW(hwnd,WM_UPDATEUISTATE,MAKEWPARAM(UIS_CLEAR,UISF_HIDEACCEL),0);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SHOW_EXISTING_ISLAND:
        showIsland(hwnd);
        InvalidateRect(hwnd,nullptr,FALSE);
        return 0;
    case WM_CREATE:
        startStats(hwnd);
        startAnimation(hwnd);
        g_hotkeyChoice=loadHotkeyChoice();
        g_autoHideOnHover=loadAutoHideOnHover();
        registerToggleHotkey(hwnd,g_hotkeyChoice);
        g_fanHotkeyRegistered=RegisterHotKey(
            hwnd,FAN_HOTKEY_ID,MOD_CONTROL|MOD_SHIFT|MOD_NOREPEAT,'F')!=FALSE;
        g_contextHotkeyRegistered=RegisterHotKey(
            hwnd,CONTEXT_HOTKEY_ID,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,'I')!=FALSE;
        if(!g_contextHotkeyRegistered) {
            MessageBoxW(hwnd,L"Ctrl+Alt+I is already in use by another application.",
                        L"X1 AI Island",MB_OK|MB_ICONWARNING);
        }
        return 0;
    case WM_TIMER:
        if(wp==STATS_TIMER_ID) {
            updateStats();
            if(refreshDisplayCache()) InvalidateRect(hwnd,nullptr,FALSE);
            SetTimer(hwnd,STATS_TIMER_ID,statsIntervalMs(),nullptr);
            SetTimer(hwnd,ANIMATION_TIMER_ID,animationIntervalMs(),nullptr);
        } else if(wp==ANIMATION_TIMER_ID) {
            InvalidateRect(hwnd,nullptr,FALSE);
        } else if(wp==HOVER_TIMER_ID) {
            KillTimer(hwnd,HOVER_TIMER_ID);
            if(g_autoHideOnHover && !g_contextOpen && !g_dragging && !g_userHidden && cursorInside(hwnd)) {
                g_hoverConsumed=true;
                g_hoverHidden=true;
                g_trackingMouse=false;
                stopMonitoring(hwnd);
                ShowWindow(hwnd,SW_HIDE);
                SetTimer(hwnd,RESHOW_TIMER_ID,5000,nullptr);
            }
        } else if(wp==RESHOW_TIMER_ID) {
            KillTimer(hwnd,RESHOW_TIMER_ID);
            if(g_autoHideOnHover && g_hoverHidden && !g_userHidden) {
                showIsland(hwnd);
                if(cursorInside(hwnd)) {
                    TRACKMOUSEEVENT tme{sizeof(tme),TME_LEAVE,hwnd,0};
                    TrackMouseEvent(&tme);
                    g_trackingMouse=true;
                } else {
                    g_hoverConsumed=false;
                }
            }
        }
        return 0;
    case WM_POWERBROADCAST:
        if(wp==PBT_APMPOWERSTATUSCHANGE || wp==PBT_APMRESUMEAUTOMATIC) {
            if(IsWindowVisible(hwnd) && !g_userHidden && !g_hoverHidden) {
                refreshNow(hwnd);
                rescheduleMonitoring(hwnd);
            }
        }
        return TRUE;
    case WM_HOTKEY:
        if(wp==HOTKEY_ID) toggleIsland(hwnd);
        if(wp==FAN_HOTKEY_ID) showFanModeMenu(hwnd);
        if(wp==CONTEXT_HOTKEY_ID) PostMessageW(hwnd,WM_RBUTTONUP,0,1);
        return 0;
    case WM_LBUTTONDBLCLK:
        g_expanded=!g_expanded; g_expandStarted=GetTickCount64(); setWindowSize(); ensureTopmostVisible(hwnd); InvalidateRect(hwnd,nullptr,FALSE); return 0;
    case WM_LBUTTONDOWN:
        cancelHover(hwnd);
        g_dragging=true; SetCapture(hwnd);
        g_dragStart={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        return 0;
    case WM_MOUSEMOVE:
        if(g_dragging && (wp & MK_LBUTTON)) {
            POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)}; ClientToScreen(hwnd,&p);
            SetWindowPos(hwnd,HWND_TOPMOST,p.x-g_dragStart.x,p.y-g_dragStart.y,0,0,SWP_NOSIZE|SWP_NOACTIVATE);
        } else if(g_autoHideOnHover && !g_trackingMouse && !g_contextOpen) {
            TRACKMOUSEEVENT tme{sizeof(tme),TME_LEAVE,hwnd,0};
            TrackMouseEvent(&tme);
            g_trackingMouse=true;
            if(!g_hoverConsumed) SetTimer(hwnd,HOVER_TIMER_ID,1000,nullptr);
        }
        return 0;
    case WM_MOUSELEAVE:
        cancelHover(hwnd);
        return 0;
    case WM_LBUTTONUP:
        g_dragging=false; ReleaseCapture(); ensureTopmostVisible(hwnd); return 0;
    case WM_RBUTTONDOWN:
        cancelHover(hwnd);
        return 0;
    case WM_RBUTTONUP: {
        cancelHover(hwnd);
        HMENU m=CreatePopupMenu();
        HMENU fanModes=CreatePopupMenu();
        HMENU shortcuts=CreatePopupMenu();
        AppendMenuW(m,MF_STRING,1,L"&Expand / Collapse");
        AppendMenuW(m,MF_STRING,4,L"&Reset to top center");
        AppendMenuW(m,MF_STRING|(g_autoHideOnHover?MF_CHECKED:0),6,L"&Auto-hide on hover");
        AppendMenuW(fanModes,MF_STRING,200,L"&BIOS Auto (default)");
        AppendMenuW(fanModes,MF_STRING,201,L"&Cool");
        AppendMenuW(fanModes,MF_STRING,202,L"&Aggressive");
        AppendMenuW(fanModes,MF_STRING,203,L"&OFF → 60°C");
        std::wstring fanLabel=L"&Fan Control";
        if(g_fans.ok) {
            fanLabel+=L" - ";
            fanLabel+=fanModeName(g_fans.mode);
        }
        fanLabel+=L"\tCtrl+Shift+F";
        AppendMenuW(m,MF_POPUP|(g_fans.ok?0:MF_GRAYED),
                    reinterpret_cast<UINT_PTR>(fanModes),fanLabel.c_str());
        std::wstring hideLabel=L"&Hide Island\t";
        hideLabel+=HOTKEYS[g_hotkeyChoice].label;
        AppendMenuW(m,MF_STRING,3,hideLabel.c_str());
        AppendMenuW(m,MF_SEPARATOR,0,nullptr);
        for(int i=0;i<static_cast<int>(ARRAYSIZE(HOTKEYS));++i) {
            UINT flags=MF_STRING|(i==g_hotkeyChoice?MF_CHECKED:0);
            AppendMenuW(shortcuts,flags,100+i,HOTKEYS[i].label);
        }
        AppendMenuW(m,MF_POPUP,reinterpret_cast<UINT_PTR>(shortcuts),L"Hide / show &shortcut");
        AppendMenuW(m,MF_SEPARATOR,0,nullptr);
        AppendMenuW(m,MF_STRING,5,L"A&bout X1 AI Island");
        AppendMenuW(m,MF_STRING,2,L"E&xit");
        POINT p{};
        if(lp==1) {
            RECT r{}; GetWindowRect(hwnd,&r);
            p={r.left+(r.right-r.left)/2,r.top+(r.bottom-r.top)/2};
        } else {
            GetCursorPos(&p);
        }
        SetForegroundWindow(hwnd);
        SendMessageW(hwnd,WM_UPDATEUISTATE,MAKEWPARAM(UIS_CLEAR,UISF_HIDEACCEL),0);
        g_contextOpen=true;
        int cmd=TrackPopupMenu(m,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,hwnd,nullptr);
        g_contextOpen=false;
        DestroyMenu(m);
        if(cmd==1){g_expanded=!g_expanded;g_expandStarted=GetTickCount64();setWindowSize();ensureTopmostVisible(hwnd);}
        if(cmd==4) { resetToTopCenter(hwnd); ensureTopmostVisible(hwnd); }
        if(cmd==6) setAutoHideOnHover(hwnd,!g_autoHideOnHover);
        if(cmd>=200 && cmd<=203) {
            requestFanMode(hwnd,static_cast<DWORD>(cmd-200));
        }

        if(cmd==3)toggleIsland(hwnd);
        if(cmd>=100 && cmd<100+static_cast<int>(ARRAYSIZE(HOTKEYS))) selectHotkey(hwnd,cmd-100);
        if(cmd==5)showAbout(hwnd);
        if(cmd==2)DestroyWindow(hwnd);
        return 0;
    }
    case WM_COMMAND:
        if(LOWORD(wp)>=200 && LOWORD(wp)<=202) {
            requestFanMode(hwnd,static_cast<DWORD>(LOWORD(wp)-200));
            return 0;
        }
        if(LOWORD(wp)==5) {
            showAbout(hwnd);
            return 0;
        }
        break;
    case WM_PAINT: paint(hwnd); return 0;
    case WM_CLOSE:
        g_fanReader.requestMode(X1_FAN_MODE_BIOS_AUTO);
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        stopMonitoring(hwnd);
        KillTimer(hwnd,HOVER_TIMER_ID);
        KillTimer(hwnd,RESHOW_TIMER_ID);
        if(g_hotkeyRegistered) UnregisterHotKey(hwnd,HOTKEY_ID);
        if(g_fanHotkeyRegistered) UnregisterHotKey(hwnd,FAN_HOTKEY_ID);
        if(g_contextHotkeyRegistered) UnregisterHotKey(hwnd,CONTEXT_HOTKEY_ID);
        g_hotkeyRegistered=false;
        g_fanHotkeyRegistered=false;
        g_fanReader.requestMode(X1_FAN_MODE_BIOS_AUTO);
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}

void cleanupApp() {
    cleanupBackbuffer();
    g_fanReader.close();
    g_nvml.unload();
    if(g_font) DeleteObject(g_font);
    if(g_metricsFont) DeleteObject(g_metricsFont);
    if(g_smallFont) DeleteObject(g_smallFont);
    if(g_logoDc) {
        if(g_logoOldBitmap) SelectObject(g_logoDc,g_logoOldBitmap);
        DeleteDC(g_logoDc);
    }
    for(HBITMAP frame:g_logoGlow) if(frame) DeleteObject(frame);
    if(g_nvidiaLogo) DeleteObject(g_nvidiaLogo);
    if(g_backgroundBrush) DeleteObject(g_backgroundBrush);
    if(g_singleInstanceMutex) CloseHandle(g_singleInstanceMutex);
    g_logoDc=nullptr;
    g_logoOldBitmap=nullptr;
    g_font=nullptr;
    g_metricsFont=nullptr;
    g_smallFont=nullptr;
    g_nvidiaLogo=nullptr;
    g_logoGlow.fill(nullptr);
    g_backgroundBrush=nullptr;
    g_singleInstanceMutex=nullptr;
}

int WINAPI wWinMain(HINSTANCE h,HINSTANCE,LPWSTR,int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    g_singleInstanceMutex=CreateMutexW(nullptr,FALSE,SINGLE_INSTANCE_MUTEX);
    if(g_singleInstanceMutex && GetLastError()==ERROR_ALREADY_EXISTS) {
        CloseHandle(g_singleInstanceMutex);
        g_singleInstanceMutex=nullptr;
        HWND existing{};
        for(int attempt=0;attempt<40 && !existing;++attempt) {
            existing=FindWindowW(L"X1AIIslandClass",L"X1 AI Island");
            if(!existing) Sleep(50);
        }
        if(existing) PostMessageW(existing,WM_SHOW_EXISTING_ISLAND,0,0);
        return 0;
    }

    g_nvml.load();
    updateStats();
    refreshDisplayCache();

    g_font=CreateFontW(-16,0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    g_metricsFont=CreateFontW(-14,0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    g_smallFont=CreateFontW(-14,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    g_nvidiaLogo=LoadBitmapW(h,MAKEINTRESOURCEW(IDB_NVIDIA_LOGO));
    g_backgroundBrush=CreateSolidBrush(RGB(18,18,20));

    WNDCLASSEXW wc{sizeof(wc)};
    wc.style=CS_HREDRAW|CS_VREDRAW|CS_DBLCLKS;
    wc.lpfnWndProc=WndProc; wc.hInstance=h; wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
    wc.lpszClassName=L"X1AIIslandClass";
    if(!RegisterClassExW(&wc)) {
        cleanupApp();
        return 1;
    }

    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor);
    const int initialWidth=ISLAND_WIDTH;
    const int initialX=monitor.rcWork.left+(monitor.rcWork.right-monitor.rcWork.left-initialWidth)/2;
    const int initialY=monitor.rcWork.top+36;
    g_hwnd=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|WS_EX_LAYERED,
        wc.lpszClassName,L"X1 AI Island",WS_POPUP,
        initialX,initialY,initialWidth,46,nullptr,nullptr,h,nullptr);
    if(!g_hwnd) {
        cleanupApp();
        return 1;
    }
    SetLayeredWindowAttributes(g_hwnd,0,ISLAND_OPACITY,LWA_ALPHA);
    setWindowSize();
    ShowWindow(g_hwnd,SW_SHOWNOACTIVATE);
    UpdateWindow(g_hwnd);

    MSG msg{};
    int result=0;
    while((result=GetMessageW(&msg,nullptr,0,0))>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
    cleanupApp();
    return result<0 ? 1 : static_cast<int>(msg.wParam);
}
