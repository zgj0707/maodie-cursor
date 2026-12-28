#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <psapi.h>
#include <mmsystem.h>

#include "canvas2d.h"
#include "cat_pose.h"
#include "cat_clips.h"
#include "cat_rig.h"
#include "cat_controller.h"
#include "yarn.h"
#include "laser.h"
#include "tray_menu.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

constexpr UINT IDI_APPICON = 101;
constexpr UINT WM_APP_TRAY  = WM_APP + 1;
constexpr UINT WM_APP_MOUSE = WM_APP + 2;
constexpr UINT WM_APP_GUARD_DEAD = WM_APP + 3;
constexpr UINT WM_APP_WAKE  = WM_APP + 4;
constexpr UINT WM_APP_SHOW_PANEL = WM_APP + 5;
constexpr UINT kMsgDpiChanged = 0x02E0; // WM_DPICHANGED

constexpr UINT IDM_COAT_BLACK  = 1001;
constexpr UINT IDM_COAT_ORANGE = 1002;
constexpr UINT IDM_COAT_CALICO = 1003;
constexpr UINT IDM_COAT_JIANZHOU = 1004;
constexpr UINT IDM_SIZE_SMALL  = 1010;
constexpr UINT IDM_SIZE_MEDIUM = 1011;
constexpr UINT IDM_SIZE_LARGE  = 1012;
constexpr UINT IDM_FPS_AUTO    = 1015;
constexpr UINT IDM_FPS_60      = 1016;
constexpr UINT IDM_FPS_30      = 1017;
constexpr UINT IDM_CUR_CATNIP        = 1030;
constexpr UINT IDM_CUR_NATIVE        = 1031;
constexpr UINT IDM_CUR_CATNIP_STATIC = 1032;
constexpr UINT IDM_CUR_LASER_DOT     = 1033;
constexpr UINT IDM_AUTO_FS           = 1035;
constexpr UINT IDM_AUTOSTART         = 1036;
constexpr UINT IDM_HIDE_CAPTURE      = 1037;
constexpr UINT IDM_FUN_ANIMS         = 1038;
constexpr UINT IDM_TEXT_FADE         = 1039;
constexpr UINT IDM_HISS_SOUND        = 1043;
constexpr UINT IDM_YARN_ALWAYS       = 1040;
constexpr UINT IDM_YARN_HIDE_FILE    = 1041;
constexpr UINT IDM_YARN_OFF          = 1042;
constexpr UINT IDM_LANG_AUTO         = 1045;
constexpr UINT IDM_LANG_ZH           = 1046;
constexpr UINT IDM_LANG_EN           = 1047;
constexpr UINT IDM_ACT_HISS          = 1050;
constexpr UINT IDM_ACT_PAW           = 1051;
constexpr UINT IDM_ACT_ROLL          = 1052;
constexpr UINT IDM_ACT_SPIN          = 1053;
constexpr UINT IDM_ACT_PURR          = 1054;
constexpr UINT IDM_ACT_STRETCH       = 1055;
constexpr UINT IDM_ACT_GROOM         = 1056;
constexpr UINT IDM_ACT_TAIL          = 1057;
constexpr UINT IDM_TOGGLE            = 1020;
constexpr UINT IDM_EXIT              = 1021;
constexpr UINT IDM_OPEN_PANEL        = 1022;
constexpr UINT IDM_RESTART_ADMIN     = 1023;

// Win10 2004+ / Win11 display affinity flag: completely invisible to screenshots & screen capture (no black box)
constexpr DWORD kWdaNone               = 0x00000000u;
constexpr DWORD kWdaExcludeFromCapture = 0x00000011u;
constexpr wchar_t kPrefsRegKey[]       = L"Software\\MaodieCursor";
constexpr wchar_t kLegacyPrefsRegKey[] = L"Software\\CatCursor";

enum class YarnMode : int {
    Always         = 0, // 始终显示毛线球
    HideOnFileDrag = 1, // 拖动文件时自动隐藏毛线球（保持光标可见）
    Disabled       = 2  // 全部关闭毛线球
};

enum class LangMode : int {
    Auto = 0, // 跟随系统语言（非中文系统自动使用英文）
    Zh   = 1, // 简体中文
    En   = 2  // English
};

bool isSystemChinese() {
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
}

constexpr UINT_PTR IDT_FULLSCREEN_CHECK = 1;

struct SpriteBox {
    double dipSize;
    double anchorX;
    double anchorY;
    double yarnDip;
};

SpriteBox spriteBoxForSize(int sizeVal) {
    if (sizeVal <= 55) return {200.0, 100.0, 127.0, 180.0};
    if (sizeVal <= 78) return {240.0, 120.0, 152.0, 220.0};
    return {300.0, 150.0, 190.0, 300.0};
}

// High-resolution monotonic clock in milliseconds
double nowMs() {
    static LARGE_INTEGER freq = []() {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER cnt;
    QueryPerformanceCounter(&cnt);
    return static_cast<double>(cnt.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}

std::wstring getExePath() {
    wchar_t buf[MAX_PATH * 4]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return std::wstring(buf, n);
}

std::wstring getExeDir() {
    std::wstring p = getExePath();
    size_t pos = p.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : p.substr(0, pos);
}

// ---- Auto-start (per-user HKCU Run key; registry value only, no files written) ----
constexpr wchar_t kRunKey[]         = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[]       = L"MaodieCursor";
constexpr wchar_t kLegacyRunValue[] = L"CatCursor";

std::wstring autoStartCommand() { return L"\"" + getExePath() + L"\""; }

// Enabled only if the Run entry exists AND points at this exe (handles moved folders).
bool isAutoStartEnabled() {
    auto matchesVal = [](const wchar_t* valueName) {
        wchar_t buf[MAX_PATH * 4]{};
        DWORD cb = sizeof(buf) - sizeof(wchar_t);
        DWORD type = 0;
        if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, valueName, RRF_RT_REG_SZ, &type, buf, &cb) != ERROR_SUCCESS)
            return false;
        return _wcsicmp(buf, autoStartCommand().c_str()) == 0;
    };
    return matchesVal(kRunValue) || matchesVal(kLegacyRunValue);
}

bool setAutoStart(bool enable) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    LSTATUS st;
    std::wstring cmd = autoStartCommand();
    if (enable) {
        st = RegSetValueExW(key, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        st = RegDeleteValueW(key, kRunValue);
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }
    // Cleanly migrate any legacy CatCursor Run entry pointing to this executable
    wchar_t oldBuf[MAX_PATH * 4]{};
    DWORD oldCb = sizeof(oldBuf) - sizeof(wchar_t);
    DWORD oldType = 0;
    if (RegQueryValueExW(key, kLegacyRunValue, nullptr, &oldType, reinterpret_cast<BYTE*>(oldBuf), &oldCb) == ERROR_SUCCESS &&
        oldType == REG_SZ && _wcsicmp(oldBuf, cmd.c_str()) == 0) {
        RegDeleteValueW(key, kLegacyRunValue);
    }
    RegCloseKey(key);
    return st == ERROR_SUCCESS;
}

std::wstring activeEventName(DWORD pid) {
    return L"Local\\MaodieCursor.Active." + std::to_wstring(pid);
}

LONG WINAPI crashRestoreCursorFilter(EXCEPTION_POINTERS*) {
    cat::LaserCursor::restore();
    return EXCEPTION_CONTINUE_SEARCH;
}

// Dynamic Per-Monitor DPI lookup without linking shcore.lib statically
double getMonitorDpiScale(HMONITOR hmon) {
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static GetDpiForMonitorFn fn = []() -> GetDpiForMonitorFn {
        HMODULE h = LoadLibraryW(L"shcore.dll");
        if (!h) return nullptr;
        return reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(h, "GetDpiForMonitor"));
    }();
    if (fn && hmon) {
        UINT dx = 96, dy = 96;
        if (SUCCEEDED(fn(hmon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0) {
            return static_cast<double>(dx) / 96.0;
        }
    }
    HDC hdc = GetDC(nullptr);
    int dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(nullptr, hdc);
    return std::max(1.0, static_cast<double>(dpi) / 96.0);
}

int getMonitorRefreshHz(HMONITOR hmon) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (hmon && GetMonitorInfoW(hmon, &mi)) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30) {
            return static_cast<int>(dm.dmDisplayFrequency);
        }
    }
    return 60;
}

// Minimal zero-dependency uncompressed PNG writer (for --render-samples visual verification)
bool savePremulBgraAsPng(const std::wstring& path, const uint32_t* bgra, int w, int h, bool checkerboardBg) {
    auto writeBE32 = [](std::vector<uint8_t>& out, uint32_t v) {
        out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(v & 0xFF));
    };
    static uint32_t crcTbl[256];
    static bool crcInit = false;
    if (!crcInit) {
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            crcTbl[n] = c;
        }
        crcInit = true;
    }
    auto crc32 = [&](const uint8_t* data, size_t len) {
        uint32_t c = 0xFFFFFFFFu;
        for (size_t i = 0; i < len; ++i) c = crcTbl[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
        return c ^ 0xFFFFFFFFu;
    };
    auto pushChunk = [&](std::vector<uint8_t>& out, const char type[4], const std::vector<uint8_t>& payload) {
        writeBE32(out, static_cast<uint32_t>(payload.size()));
        size_t typePos = out.size();
        out.insert(out.end(), type, type + 4);
        out.insert(out.end(), payload.begin(), payload.end());
        uint32_t c = crc32(out.data() + typePos, 4 + payload.size());
        writeBE32(out, c);
    };

    // Build raw filtered scanlines (filter=0, RGBA)
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(h) * (1 + static_cast<size_t>(w) * 4));
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        for (int x = 0; x < w; ++x) {
            uint32_t p = bgra[static_cast<size_t>(y) * w + x];
            uint32_t pb = p & 0xFFu;
            uint32_t pg = (p >> 8) & 0xFFu;
            uint32_t pr = (p >> 16) & 0xFFu;
            uint32_t pa = (p >> 24) & 0xFFu;
            if (checkerboardBg) {
                uint32_t bg = (((x >> 4) ^ (y >> 4)) & 1) ? 210u : 235u;
                uint32_t inv = 255u - pa;
                uint32_t r = std::min(255u, pr + (bg * inv + 127u) / 255u);
                uint32_t g = std::min(255u, pg + (bg * inv + 127u) / 255u);
                uint32_t b = std::min(255u, pb + (bg * inv + 127u) / 255u);
                raw.push_back(static_cast<uint8_t>(r));
                raw.push_back(static_cast<uint8_t>(g));
                raw.push_back(static_cast<uint8_t>(b));
                raw.push_back(255);
            } else {
                uint32_t r = (pa > 0) ? std::min(255u, (pr * 255u + pa / 2) / pa) : 0u;
                uint32_t g = (pa > 0) ? std::min(255u, (pg * 255u + pa / 2) / pa) : 0u;
                uint32_t b = (pa > 0) ? std::min(255u, (pb * 255u + pa / 2) / pa) : 0u;
                raw.push_back(static_cast<uint8_t>(r));
                raw.push_back(static_cast<uint8_t>(g));
                raw.push_back(static_cast<uint8_t>(b));
                raw.push_back(static_cast<uint8_t>(pa));
            }
        }
    }

    // Wrap raw in zlib stored blocks (no compression, 100% valid PNG)
    std::vector<uint8_t> zdata;
    zdata.push_back(0x78);
    zdata.push_back(0x01);
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t blk = std::min<size_t>(65535, raw.size() - pos);
        bool finalBlk = (pos + blk == raw.size());
        zdata.push_back(finalBlk ? 0x01 : 0x00);
        uint16_t len = static_cast<uint16_t>(blk);
        uint16_t nlen = static_cast<uint16_t>(~len);
        zdata.push_back(static_cast<uint8_t>(len & 0xFF));
        zdata.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        zdata.push_back(static_cast<uint8_t>(nlen & 0xFF));
        zdata.push_back(static_cast<uint8_t>((nlen >> 8) & 0xFF));
        zdata.insert(zdata.end(), raw.begin() + pos, raw.begin() + pos + blk);
        pos += blk;
    }
    // Adler32
    uint32_t s1 = 1, s2 = 0;
    for (uint8_t v : raw) {
        s1 = (s1 + v) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    writeBE32(zdata, (s2 << 16) | s1);

    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> ihdr;
    writeBE32(ihdr, static_cast<uint32_t>(w));
    writeBE32(ihdr, static_cast<uint32_t>(h));
    ihdr.push_back(8); ihdr.push_back(6); ihdr.push_back(0); ihdr.push_back(0); ihdr.push_back(0);
    pushChunk(png, "IHDR", ihdr);
    pushChunk(png, "IDAT", zdata);
    pushChunk(png, "IEND", {});

    FILE* fp = nullptr;
    if (_wfopen_s(&fp, path.c_str(), L"wb") != 0 || !fp) return false;
    bool ok = (std::fwrite(png.data(), 1, png.size(), fp) == png.size());
    std::fclose(fp);
    return ok;
}

// Tiny moving click-through layered sprite window (pure CPU DIB + UpdateLayeredWindow, 0 VRAM).
class LayeredSprite {
public:
    ~LayeredSprite() { destroy(); }

    bool create(HINSTANCE hInst, const wchar_t* className) {
        DWORD ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
        hwnd_ = CreateWindowExW(ex, className, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, hInst, nullptr);
        return hwnd_ != nullptr;
    }

    void ensureSize(int w, int h) {
        if (w == w_ && h == h_ && bits_ != nullptr) return;
        releaseSurface();
        w_ = w;
        h_ = h;
        HDC scr = GetDC(nullptr);
        memDC_ = CreateCompatibleDC(scr);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h; // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* ptr = nullptr;
        dib_ = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &ptr, nullptr, 0);
        ReleaseDC(nullptr, scr);
        if (memDC_ && dib_ && ptr) {
            oldBmp_ = SelectObject(memDC_, dib_);
            bits_ = static_cast<uint32_t*>(ptr);
            canvas_.resize(w, h, bits_);
        }
    }

    void releaseSurface() {
        if (memDC_ && oldBmp_) {
            SelectObject(memDC_, oldBmp_);
            oldBmp_ = nullptr;
        }
        if (dib_) { DeleteObject(dib_); dib_ = nullptr; }
        if (memDC_) { DeleteDC(memDC_); memDC_ = nullptr; }
        bits_ = nullptr;
        w_ = h_ = 0;
        canvas_.resize(0, 0, nullptr);
    }

    void destroy() {
        releaseSurface();
        if (hwnd_) { DestroyWindow(hwnd_); hwnd_ = nullptr; }
    }

    void show() {
        if (hwnd_ && !visible_) {
            ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            visible_ = true;
        }
    }

    void hide(bool freeBuffers = false) {
        if (hwnd_ && visible_) {
            ShowWindow(hwnd_, SW_HIDE);
            visible_ = false;
        }
        if (freeBuffers) releaseSurface();
    }

    bool setExcludeFromCapture(bool exclude) {
        if (!hwnd_) return false;
        DWORD target = exclude ? kWdaExcludeFromCapture : kWdaNone;
        return SetWindowDisplayAffinity(hwnd_, target) != FALSE;
    }

    bool isCoveredByOtherTopmost(HWND ignoreSibling = nullptr) const {
        if (!hwnd_ || !visible_) return false;
        for (HWND prev = GetWindow(hwnd_, GW_HWNDPREV); prev; prev = GetWindow(prev, GW_HWNDPREV)) {
            if (prev == ignoreSibling || !IsWindowVisible(prev)) continue;
            if (GetWindowLongPtrW(prev, GWL_EXSTYLE) & WS_EX_TOPMOST) {
                return true;
            }
        }
        return false;
    }

    void ensureTopmost(HWND ignoreSibling = nullptr) {
        if (isCoveredByOtherTopmost(ignoreSibling)) {
            SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }

    void placeBehind(HWND frontHwnd) {
        if (hwnd_ && frontHwnd && visible_) {
            SetWindowPos(hwnd_, frontHwnd, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
    }

    bool present(int screenX, int screenY, uint8_t alpha = 255) {
        if (!hwnd_ || !memDC_ || !bits_) return false;
        show();
        POINT ptDst{screenX, screenY};
        POINT ptSrc{0, 0};
        SIZE sz{w_, h_};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = alpha;
        bf.AlphaFormat = AC_SRC_ALPHA;
        return UpdateLayeredWindow(hwnd_, nullptr, &ptDst, &sz, memDC_, &ptSrc, 0, &bf, ULW_ALPHA) != FALSE;
    }

    HWND hwnd() const { return hwnd_; }
    int width() const { return w_; }
    int height() const { return h_; }
    uint32_t* bits() const { return bits_; }
    cat::Canvas2D& canvas() { return canvas_; }
    bool visible() const { return visible_; }

private:
    HWND hwnd_ = nullptr;
    HDC memDC_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ oldBmp_ = nullptr;
    uint32_t* bits_ = nullptr;
    int w_ = 0, h_ = 0;
    bool visible_ = false;
    cat::Canvas2D canvas_;
};

// Lock-free SPSC ring for WH_MOUSE_LL events so the mouse hook never allocates or blocks
struct MouseEventItem {
    UINT msg;
    POINT pt;
    int delta;
};

struct MouseRing {
    static constexpr size_t CAP = 64;
    MouseEventItem items[CAP]{};
    std::atomic<size_t> head{0};
    std::atomic<size_t> tail{0};

    bool push(const MouseEventItem& it) {
        size_t h = head.load(std::memory_order_relaxed);
        size_t next = (h + 1) % CAP;
        if (next == tail.load(std::memory_order_acquire)) return false;
        items[h] = it;
        head.store(next, std::memory_order_release);
        return true;
    }

    bool pop(MouseEventItem& out) {
        size_t t = tail.load(std::memory_order_relaxed);
        if (t == head.load(std::memory_order_acquire)) return false;
        out = items[t];
        tail.store((t + 1) % CAP, std::memory_order_release);
        return true;
    }
};

bool isProcessElevated() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION elev{};
    DWORD retLen = 0;
    BOOL ok = GetTokenInformation(tok, TokenElevation, &elev, sizeof(elev), &retLen);
    CloseHandle(tok);
    return ok && elev.TokenIsElevated != 0;
}

DWORD getProcessIntegrityRid() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 0;
    DWORD len = 0;
    GetTokenInformation(tok, TokenIntegrityLevel, nullptr, 0, &len);
    if (len == 0) { CloseHandle(tok); return 0; }
    std::vector<BYTE> buf(len);
    DWORD rid = 0;
    if (GetTokenInformation(tok, TokenIntegrityLevel, buf.data(), len, &len)) {
        auto* til = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf.data());
        if (til && til->Label.Sid && IsValidSid(til->Label.Sid)) {
            PUCHAR subAuthCnt = GetSidSubAuthorityCount(til->Label.Sid);
            if (subAuthCnt && *subAuthCnt > 0) {
                rid = *GetSidSubAuthority(til->Label.Sid, static_cast<DWORD>(*subAuthCnt - 1));
            }
        }
    }
    CloseHandle(tok);
    return rid;
}

bool isLowIntegrityProcess() {
    DWORD rid = getProcessIntegrityRid();
    return rid != 0 && rid < SECURITY_MANDATORY_MEDIUM_RID;
}

DWORD getShellIntegrityRid() {
    HWND shell = GetShellWindow();
    if (!shell) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(shell, &pid);
    if (pid == 0) return 0;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) {
        if (GetLastError() == ERROR_ACCESS_DENIED) return SECURITY_MANDATORY_HIGH_RID;
        return 0;
    }
    HANDLE tok = nullptr;
    DWORD rid = 0;
    if (OpenProcessToken(proc, TOKEN_QUERY, &tok)) {
        DWORD len = 0;
        GetTokenInformation(tok, TokenIntegrityLevel, nullptr, 0, &len);
        if (len > 0) {
            std::vector<BYTE> buf(len);
            if (GetTokenInformation(tok, TokenIntegrityLevel, buf.data(), len, &len)) {
                auto* til = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf.data());
                if (til && til->Label.Sid && IsValidSid(til->Label.Sid)) {
                    PUCHAR subAuthCnt = GetSidSubAuthorityCount(til->Label.Sid);
                    if (subAuthCnt && *subAuthCnt > 0) {
                        rid = *GetSidSubAuthority(til->Label.Sid, static_cast<DWORD>(*subAuthCnt - 1));
                    }
                }
            }
        }
        CloseHandle(tok);
    }
    CloseHandle(proc);
    return rid;
}

bool isIntegrityBelowDesktop() {
    if (isLowIntegrityProcess()) return true;
    DWORD myRid = getProcessIntegrityRid();
    DWORD shellRid = getShellIntegrityRid();
    return myRid != 0 && shellRid != 0 && myRid < shellRid;
}

// Detects whether a window is a true fullscreen / borderless-fullscreen app (not desktop/taskbar/normal maximized window).
bool isWindowFullscreen(HWND fg) {
    if (!fg || !IsWindowVisible(fg) || IsIconic(fg)) return false;

    wchar_t cls[128]{};
    int cn = GetClassNameW(fg, cls, static_cast<int>(std::size(cls)));
    if (cn > 0) {
        if (wcscmp(cls, L"Progman") == 0 ||
            wcscmp(cls, L"WorkerW") == 0 ||
            wcscmp(cls, L"Shell_TrayWnd") == 0 ||
            wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
            wcscmp(cls, L"NotifyIconOverflowWindow") == 0 ||
            wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0 ||
            wcscmp(cls, L"MaodieCursorMsgWnd") == 0 ||
            wcscmp(cls, L"MaodieCursorSpriteWnd") == 0 ||
            wcscmp(cls, L"MaodieCursorLiquidGlassMenu") == 0 ||
            wcscmp(cls, L"CatCursorMsgWnd") == 0 ||
            wcscmp(cls, L"CatCursorSpriteWnd") == 0 ||
            wcscmp(cls, L"CatCursorLiquidGlassMenu") == 0) {
            return false;
        }
    }

    HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return false;

    RECT wr{};
    if (!GetWindowRect(fg, &wr)) return false;

    const RECT& m = mi.rcMonitor;
    const RECT& w = mi.rcWork;
    bool coversMonitor = (wr.left <= m.left + 2 && wr.top <= m.top + 2 &&
                          wr.right >= m.right - 2 && wr.bottom >= m.bottom - 2);
    if (!coversMonitor) return false;

    // If taskbar is auto-hidden (rcWork == rcMonitor), exclude regular captioned maximized windows
    bool workEqualsMon = (w.left == m.left && w.top == m.top && w.right == m.right && w.bottom == m.bottom);
    if (workEqualsMon) {
        LONG style = GetWindowLongW(fg, GWL_STYLE);
        if ((style & WS_CAPTION) == WS_CAPTION) return false;
    }
    return true;
}

bool isFullscreenOrGameActive() {
    QUERY_USER_NOTIFICATION_STATE quns = QUNS_ACCEPTS_NOTIFICATIONS;
    if (SUCCEEDED(SHQueryUserNotificationState(&quns))) {
        if (quns == QUNS_RUNNING_D3D_FULL_SCREEN || quns == QUNS_NOT_PRESENT) {
            return true;
        }
    }
    return isWindowFullscreen(GetForegroundWindow());
}

// Fast O(1) check whether the OS cursor is currently Wait (IDC_WAIT) or AppStarting (IDC_APPSTARTING).
// Works across both native and custom SetSystemCursor modes because each slot keeps its own unique HCURSOR!
bool isSystemBusyCursor() {
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return false;
    HCURSOR hWait = LoadCursorW(nullptr, IDC_WAIT);
    HCURSOR hApp  = LoadCursorW(nullptr, IDC_APPSTARTING);
    return (ci.hCursor == hWait || ci.hCursor == hApp);
}

// Fast O(1) check whether the OS cursor is currently the text-selection I-beam (IDC_IBEAM).
// Works in both native and custom SetSystemCursor modes since OCR_IBEAM keeps its distinct shared handle!
bool isSystemTextCursor() {
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return false;
    HCURSOR hBeam = LoadCursorW(nullptr, IDC_IBEAM);
    return (hBeam != nullptr && ci.hCursor == hBeam);
}

// True when Windows is inside a modal window resize/move loop (zero cross-process messages!)
bool isWindowMoveSizeActive() {
    GUITHREADINFO gti{};
    gti.cbSize = sizeof(gti);
    return GetGUIThreadInfo(0, &gti) && ((gti.flags & GUI_INMOVESIZE) != 0);
}

// Fast 12ms-timeout hit-test to recognize grabbing a window resize border right at WM_LBUTTONDOWN
bool isWindowResizeBorderOrigin(POINT pt) {
    HWND hit = WindowFromPoint(pt);
    if (!hit) return false;
    HWND root = GetAncestor(hit, GA_ROOT);
    if (!root) root = hit;
    DWORD_PTR res = 0;
    if (SendMessageTimeoutW(root, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y),
                            SMTO_ABORTIFHUNG | SMTO_BLOCK, 12, &res) != 0) {
        if (res >= HTLEFT && res <= HTBOTTOMRIGHT) return true;
    }
    return false;
}

// True ONLY when Windows is actively performing a real OLE/Shell drag (never triggers on blank-area marquee selection).
bool isActiveFileDrag() {
    HWND h = FindWindowW(L"SysDragImage", nullptr);
    if (h != nullptr && IsWindowVisible(h)) return true;

    GUITHREADINFO gti{};
    gti.cbSize = sizeof(gti);
    if (GetGUIThreadInfo(0, &gti) && gti.hwndCapture) {
        wchar_t cls[128]{};
        if (GetClassNameW(gti.hwndCapture, cls, static_cast<int>(std::size(cls))) > 0) {
            if (wcscmp(cls, L"CLIPBRDWNDCLASS") == 0 ||
                wcscmp(cls, L"OleMainThreadWndClass") == 0) {
                return true;
            }
        }
    }
    return false;
}

// Detects whether a drag started inside Desktop / Explorer / file dialog / common file manager list areas
bool isFileDragOrigin(POINT pt) {
    HWND hit = WindowFromPoint(pt);
    if (!hit) return false;
    HWND root = GetAncestor(hit, GA_ROOT);
    wchar_t clsHit[128]{};
    wchar_t clsRoot[128]{};
    GetClassNameW(hit, clsHit, static_cast<int>(std::size(clsHit)));
    if (root) GetClassNameW(root, clsRoot, static_cast<int>(std::size(clsRoot)));

    // Desktop icon surface
    if (wcscmp(clsRoot, L"Progman") == 0 || wcscmp(clsRoot, L"WorkerW") == 0) {
        return true;
    }
    // Windows Explorer (Win10 + Win11 XAML tabs) & standard file open/save dialog file views
    bool explorerRoot = (wcscmp(clsRoot, L"CabinetWClass") == 0 ||
                         wcscmp(clsRoot, L"ExploreWClass") == 0 ||
                         wcscmp(clsRoot, L"#32770") == 0);
    if (explorerRoot) {
        if (wcscmp(clsHit, L"DirectUIHWND") == 0 ||
            wcscmp(clsHit, L"SysListView32") == 0 ||
            wcscmp(clsHit, L"SysTreeView32") == 0 ||
            wcscmp(clsHit, L"UIItemsView") == 0) {
            return true;
        }
        // Win11 Explorer XAML content host (exclude top title/tab bar so window dragging still feels normal)
        if (root && (wcscmp(clsHit, L"Microsoft.UI.Content.DesktopChildSiteBridge") == 0 ||
                     wcscmp(clsHit, L"Windows.UI.Input.InputSite.WindowClass") == 0)) {
            RECT rr{};
            if (GetWindowRect(root, &rr) && pt.y >= rr.top + 60) {
                return true;
            }
        }
    }
    // Popular third-party file managers
    if (wcscmp(clsRoot, L"TTOTAL_CMD") == 0 ||
        wcscmp(clsRoot, L"dopus.lister") == 0 ||
        wcscmp(clsRoot, L"EVERYTHING") == 0) {
        return true;
    }
    return false;
}

struct App* g_app = nullptr;

struct App {
    HINSTANCE hInst = nullptr;
    HWND msgHwnd = nullptr;
    HANDLE hookThread = nullptr;
    DWORD hookThreadId = 0;
    std::atomic<bool> hookActive{false};
    std::atomic<bool> inLowPowerTier{false};
    std::atomic<bool> wakeSignaled{false};
    HANDLE activeEvent = nullptr;
    HANDLE guardStopEvent = nullptr;
    HANDLE guardProc = nullptr;
    HANDLE guardWaitThread = nullptr;
    HANDLE waitTimer = nullptr;
    UINT taskbarCreatedMsg = 0;

    cat::RasterScratch sharedScratch;
    LayeredSprite catWin;
    LayeredSprite yarnWin;
    cat::CatRig rig;
    std::unique_ptr<cat::CatController> ctrl;
    cat::YarnBall yarn;

    MouseRing mouseRing;

    // Settings
    cat::CatCoat coat = cat::CatCoat::Maodie;
    int sizeVal = 78; // 55, 78, 116
    int fpsCap = 0;   // 0 = auto (up to monitor Hz, adaptive 30Hz calm), 60, 30
    cat::CursorStyle cursorStyle = cat::CursorStyle::LaserDot;
    YarnMode yarnMode = YarnMode::HideOnFileDrag;
    LangMode langMode = LangMode::Auto;
    bool autoPauseFullscreen = true;
    bool hideFromCapture = false;
    bool funAnimations = true;
    bool fadeOnTextSelect = true;
    bool hissSound = true;
    bool userPaused = false;
    bool autoPaused = false;
    bool suspended = false;
    bool closing = false;
    bool drawn = false;
    bool selfTest = false;
    bool clipListening = false;

    // Monitor state
    HMONITOR curMon = nullptr;
    RECT monRect{};
    RECT workRect{};
    double dpiScale = 1.0;
    double viewW = 1920.0, viewH = 1080.0;
    int monHz = 60;
    double lastBusyPollMs = 0.0;
    double busySinceMs = 0.0;
    double lastTextPollMs = 0.0;
    double textHoverSinceMs = 0.0;
    double textLeftSinceMs = 0.0;
    bool textHoverActive = false;
    double catAlpha = 255.0;
    double catAlphaTarget = 255.0;
    bool prevCtrlCopyDown = false;
    bool prevCtrlPasteDown = false;
    bool rawInputActive = false;
    bool prevAsyncBtn[3] = {false, false, false};
    double lastBtnMs[3] = {-1e9, -1e9, -1e9};
    int lastBtnSrc[3] = {0, 0, 0}; // 1=RawInput, 2=Hook, 3=AsyncKey
    double lastWheelMs = -1e9;
    int lastWheelSrc = 0;
    double lastHWheelMs = -1e9;
    int lastHWheelSrc = 0;

    // Pointer / drag state
    bool hasOrigin = false;
    POINT dragOrigin{};
    double dragDownMs = 0.0;
    bool dragOriginIsFileArea = false;
    bool dragOriginIsResizeBorder = false;
    bool dragOriginIsText = false;
    bool textSelecting = false;
    bool suppressYarnThisDrag = false;
    bool hasPrevPt = false;
    POINT prevPt{};
    bool dragging = false;
    bool fileDragging = false;
    bool filePushGrabbed = false;
    bool resizeDragging = false;
    bool resizeTugGrabbed = false;
    bool yarnActive = false;
    bool yarnHeld = false;
    bool yarnGrabbed = false;
    int yarnZState = 0; // 0=unsynced, 1=yarn behind cat, 2=yarn in front of cat
    double yarnReleasedMs = 0.0;
    double yarnGripTime = 0.0;

    // 2D elastic wand bend spring state (sways smoothly with cursor movement!)
    bool wandInited = false;
    double wandLastDipX = 0.0, wandLastDipY = 0.0;
    double wandSmVx = 0.0, wandSmVy = 0.0;
    double wandBx = 0.0, wandBy = 0.0;
    double wandBvx = 0.0, wandBvy = 0.0;
    int wandQx = 0, wandQy = 0;
    double wandLastSwapMs = 0.0;

    // Timing & FPS stats
    double lastTickMs = 0.0;
    double lastMoveMs = 0.0;
    double fpsStartMs = 0.0;
    int fpsFrames = 0;
    double fpsWorstMs = 0.0;
    double avgRenderMs = 2.0;
    double lastTopmostMs = 0.0;
    int lastTargetHz_ = 60;

    // Tray
    NOTIFYICONDATAW nid{};
    bool trayAdded = false;
    cat::LiquidGlassMenu trayMenu;

    bool useEnglish() const {
        return (langMode == LangMode::En) || (langMode == LangMode::Auto && !isSystemChinese());
    }

    const wchar_t* trayTipRunning() const { return useEnglish() ? L"Maodie Cursor (Left: Panel, Right: Exit)" : L"圆头耄耋 左键面板 右键退出"; }
    const wchar_t* trayTipPaused() const  { return useEnglish() ? L"Maodie Cursor Paused" : L"圆头耄耋 已暂停"; }
    const wchar_t* trayTipSilent() const  { return useEnglish() ? L"Maodie Cursor Silent" : L"圆头耄耋 全屏静默中"; }

    std::wstring prefsPath() const { return getExeDir() + L"\\preferences.txt"; }

    static cat::CatCoat parseCoatName(const std::string& raw) {
        std::string c = raw;
        // Strip UTF-8 BOM and surrounding whitespace/CR
        if (c.size() >= 3 && static_cast<unsigned char>(c[0]) == 0xEF &&
            static_cast<unsigned char>(c[1]) == 0xBB && static_cast<unsigned char>(c[2]) == 0xBF) {
            c.erase(0, 3);
        }
        while (!c.empty() && (c.back() == '\r' || c.back() == ' ' || c.back() == '\t')) c.pop_back();
        while (!c.empty() && (c.front() == ' ' || c.front() == '\t')) c.erase(c.begin());
        if (c == "maodie")   return cat::CatCoat::Maodie;
        if (c == "orange")   return cat::CatCoat::Orange;
        if (c == "black")    return cat::CatCoat::Black;
        if (c == "jianzhou") return cat::CatCoat::Jianzhou;
        if (c == "calico")   return cat::CatCoat::Calico;
        return cat::CatCoat::Maodie;
    }

    const char* coatNameStr() const {
        return (coat == cat::CatCoat::Maodie)   ? "maodie"
             : (coat == cat::CatCoat::Orange)   ? "orange"
             : (coat == cat::CatCoat::Black)    ? "black"
             : (coat == cat::CatCoat::Jianzhou) ? "jianzhou"
                                                : "calico";
    }

    bool loadPrefsFromFile(const std::wstring& path) {
        std::ifstream f(path);
        if (!f) return false;
        std::string c;
        int s = 0;
        if (!std::getline(f, c) || !(f >> s)) return false;
        if (s == 55 || s == 78 || s == 116) {
            coat = parseCoatName(c);
            sizeVal = s;
        }
        int fc = 0;
        if (f >> fc && (fc == 0 || fc == 30 || fc == 60)) {
            fpsCap = fc;
        }
        int cs = 0;
        if (f >> cs && (cs >= 0 && cs <= 3)) {
            cursorStyle = static_cast<cat::CursorStyle>(cs);
        }
        int af = 1;
        if (f >> af && (af == 0 || af == 1)) {
            autoPauseFullscreen = (af != 0);
        }
        int ym = 0;
        if (f >> ym && (ym >= 0 && ym <= 2)) {
            yarnMode = static_cast<YarnMode>(ym);
        }
        int hc = 0;
        if (f >> hc && (hc == 0 || hc == 1)) {
            hideFromCapture = (hc != 0);
        }
        int fa = 1;
        if (f >> fa && (fa == 0 || fa == 1)) {
            funAnimations = (fa != 0);
        }
        int tf = 1;
        if (f >> tf && (tf == 0 || tf == 1)) {
            fadeOnTextSelect = (tf != 0);
        }
        int lm = 0;
        if (f >> lm && (lm >= 0 && lm <= 2)) {
            langMode = static_cast<LangMode>(lm);
        }
        int hs = 1;
        if (f >> hs && (hs == 0 || hs == 1)) {
            hissSound = (hs != 0);
        }
        return true;
    }

    bool savePrefsToFile(const std::wstring& path) const {
        std::ofstream f(path, std::ios::trunc);
        if (!f) return false;
        f << coatNameStr() << "\n"
          << sizeVal << "\n" << fpsCap << "\n" << static_cast<int>(cursorStyle) << "\n"
          << (autoPauseFullscreen ? 1 : 0) << "\n"
          << static_cast<int>(yarnMode) << "\n"
          << (hideFromCapture ? 1 : 0) << "\n"
          << (funAnimations ? 1 : 0) << "\n"
          << (fadeOnTextSelect ? 1 : 0) << "\n"
          << static_cast<int>(langMode) << "\n"
          << (hissSound ? 1 : 0) << "\n";
        f.flush();
        return f.good();
    }

    bool loadPrefsFromRegistry(const wchar_t* regKey = kPrefsRegKey) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, regKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
            return false;
        }
        bool anyLoaded = false;
        wchar_t coatBuf[64]{};
        DWORD cb = sizeof(coatBuf) - sizeof(wchar_t);
        DWORD type = 0;
        if (RegQueryValueExW(key, L"Coat", nullptr, &type, reinterpret_cast<BYTE*>(coatBuf), &cb) == ERROR_SUCCESS && type == REG_SZ) {
            std::string narrow;
            for (wchar_t ch : coatBuf) {
                if (ch == L'\0') break;
                if (ch < 128) narrow.push_back(static_cast<char>(ch));
            }
            coat = parseCoatName(narrow);
            anyLoaded = true;
        }
        auto readDword = [&](const wchar_t* name, DWORD& out) {
            DWORD sz = sizeof(DWORD), tp = 0;
            return RegQueryValueExW(key, name, nullptr, &tp, reinterpret_cast<BYTE*>(&out), &sz) == ERROR_SUCCESS && tp == REG_DWORD;
        };
        DWORD v = 0;
        if (readDword(L"Size", v) && (v == 55 || v == 78 || v == 116)) { sizeVal = static_cast<int>(v); anyLoaded = true; }
        if (readDword(L"FpsCap", v) && (v == 0 || v == 30 || v == 60)) { fpsCap = static_cast<int>(v); anyLoaded = true; }
        if (readDword(L"CursorStyle", v) && v <= 3) { cursorStyle = static_cast<cat::CursorStyle>(v); anyLoaded = true; }
        if (readDword(L"AutoPauseFullscreen", v) && v <= 1) { autoPauseFullscreen = (v != 0); anyLoaded = true; }
        if (readDword(L"YarnMode", v) && v <= 2) { yarnMode = static_cast<YarnMode>(v); anyLoaded = true; }
        if (readDword(L"HideFromCapture", v) && v <= 1) { hideFromCapture = (v != 0); anyLoaded = true; }
        if (readDword(L"FunAnimations", v) && v <= 1) { funAnimations = (v != 0); anyLoaded = true; }
        if (readDword(L"FadeOnTextSelect", v) && v <= 1) { fadeOnTextSelect = (v != 0); anyLoaded = true; }
        if (readDword(L"Language", v) && v <= 2) { langMode = static_cast<LangMode>(v); anyLoaded = true; }
        if (readDword(L"HissSound", v) && v <= 1) { hissSound = (v != 0); anyLoaded = true; }
        RegCloseKey(key);
        return anyLoaded;
    }

    bool savePrefsToRegistry(const wchar_t* regKey = kPrefsRegKey) const {
        HKEY key = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, regKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
            return false;
        }
        const wchar_t* wCoat = (coat == cat::CatCoat::Maodie)   ? L"maodie"
                             : (coat == cat::CatCoat::Orange)   ? L"orange"
                             : (coat == cat::CatCoat::Black)    ? L"black"
                             : (coat == cat::CatCoat::Jianzhou) ? L"jianzhou"
                                                                : L"calico";
        bool ok = (RegSetValueExW(key, L"Coat", 0, REG_SZ, reinterpret_cast<const BYTE*>(wCoat),
                                  static_cast<DWORD>((wcslen(wCoat) + 1) * sizeof(wchar_t))) == ERROR_SUCCESS);
        auto writeDword = [&](const wchar_t* name, DWORD val) {
            if (RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(DWORD)) != ERROR_SUCCESS) {
                ok = false;
            }
        };
        writeDword(L"Size", static_cast<DWORD>(sizeVal));
        writeDword(L"FpsCap", static_cast<DWORD>(fpsCap));
        writeDword(L"CursorStyle", static_cast<DWORD>(cursorStyle));
        writeDword(L"AutoPauseFullscreen", autoPauseFullscreen ? 1u : 0u);
        writeDword(L"YarnMode", static_cast<DWORD>(yarnMode));
        writeDword(L"HideFromCapture", hideFromCapture ? 1u : 0u);
        writeDword(L"FunAnimations", funAnimations ? 1u : 0u);
        writeDword(L"FadeOnTextSelect", fadeOnTextSelect ? 1u : 0u);
        writeDword(L"Language", static_cast<DWORD>(langMode));
        writeDword(L"HissSound", hissSound ? 1u : 0u);
        RegCloseKey(key);
        return ok;
    }

    bool hasPortablePrefsFile() const {
        return GetFileAttributesW(prefsPath().c_str()) != INVALID_FILE_ATTRIBUTES;
    }

    // Store preferences cleanly in HKCU\Software\MaodieCursor by default so a standalone distributed
    // exe leaves zero stray files on Desktop/Downloads; honor portable preferences.txt if user placed one.
    void loadPrefs() {
        if (hasPortablePrefsFile() && loadPrefsFromFile(prefsPath())) {
            return;
        }
        if (!loadPrefsFromRegistry(kPrefsRegKey)) {
            loadPrefsFromRegistry(kLegacyPrefsRegKey);
        }
    }

    void savePrefs() const {
        if (selfTest) return;
        savePrefsToRegistry(kPrefsRegKey);
        if (hasPortablePrefsFile()) {
            savePrefsToFile(prefsPath());
        }
    }

    void applyCaptureVisibility() {
        catWin.setExcludeFromCapture(hideFromCapture);
        yarnWin.setExcludeFromCapture(hideFromCapture);
        trayMenu.setExcludeFromCapture(hideFromCapture);
    }

    void syncYarnZOrder(bool wantYarnInFront, bool force = false) {
        if (!yarnActive || !yarnWin.visible() || !catWin.visible()) return;
        int wantState = wantYarnInFront ? 2 : 1;
        if (!force && wantState == yarnZState) return;
        yarnZState = wantState;
        if (wantState == 1) {
            // Cat in front, yarn behind cat (keep both inside HWND_TOPMOST band)
            yarnWin.placeBehind(catWin.hwnd());
        } else {
            // Yarn in front, cat behind yarn
            catWin.placeBehind(yarnWin.hwnd());
        }
    }

    void restoreCursor() {
        if (activeEvent && WaitForSingleObject(activeEvent, 0) == WAIT_OBJECT_0) {
            if (cat::LaserCursor::restore()) {
                ResetEvent(activeEvent);
            }
        }
    }

    bool applyCursor(bool hidden, bool fullSync = true) {
        if (selfTest) return true;
        if (cursorStyle == cat::CursorStyle::SystemNative) {
            restoreCursor();
            return true;
        }
        if (!guardProc || WaitForSingleObject(guardProc, 0) == WAIT_OBJECT_0) return false;
        SetEvent(activeEvent);
        return cat::LaserCursor::apply(hidden, cursorStyle, wandQx, wandQy, fullSync, dpiScale);
    }

    bool isWandSettling() const {
        return cursorStyle == cat::CursorStyle::CatnipWand && !dragging &&
               (wandQx != 0 || wandQy != 0 ||
                std::fabs(wandBx) > 0.03 || std::fabs(wandBy) > 0.03 ||
                std::fabs(wandBvx) > 0.08 || std::fabs(wandBvy) > 0.08);
    }

    void updateWandBend(double dipX, double dipY, double dt, double now) {
        if (selfTest || suspended || dragging || cursorStyle != cat::CursorStyle::CatnipWand) {
            wandInited = false;
            return;
        }
        if (!wandInited) {
            wandInited = true;
            wandLastDipX = dipX;
            wandLastDipY = dipY;
            wandSmVx = wandSmVy = 0.0;
            return;
        }
        double invDt = 1.0 / std::max(dt, 0.004);
        double rawVx = std::clamp((dipX - wandLastDipX) * invDt, -4000.0, 4000.0);
        double rawVy = std::clamp((dipY - wandLastDipY) * invDt, -4000.0, 4000.0);
        wandLastDipX = dipX;
        wandLastDipY = dipY;

        // Smooth velocity slightly to prevent micro-jitter while preserving snappy response
        double vf = 1.0 - std::exp(-dt / 0.035);
        wandSmVx += (rawVx - wandSmVx) * vf;
        wandSmVy += (rawVy - wandSmVy) * vf;

        double targetBx = std::tanh(wandSmVx / 620.0);
        double targetBy = std::tanh(wandSmVy / 620.0);
        // Tiny deadzone so steady precision clicking stays completely still
        if (std::fabs(wandSmVx) < 30.0) targetBx = 0.0;
        if (std::fabs(wandSmVy) < 30.0) targetBy = 0.0;

        // Underdamped spring-damper for realistic flexible steel-wire sway + gentle elastic rebound
        constexpr double omega = 24.0;
        constexpr double zeta  = 0.46;
        int sub = std::max(1, static_cast<int>(std::ceil(dt / 0.008)));
        double sdt = dt / sub;
        for (int s = 0; s < sub; ++s) {
            double ax = omega * omega * (targetBx - wandBx) - 2.0 * zeta * omega * wandBvx;
            double ay = omega * omega * (targetBy - wandBy) - 2.0 * zeta * omega * wandBvy;
            wandBvx += ax * sdt;
            wandBvy += ay * sdt;
            wandBx = std::clamp(wandBx + wandBvx * sdt, -1.0, 1.0);
            wandBy = std::clamp(wandBy + wandBvy * sdt, -1.0, 1.0);
        }

        // Snap tiny tail oscillation cleanly to rest so idle CPU & cursor swaps drop to 0
        if (targetBx == 0.0 && std::fabs(wandBx) < 0.025 && std::fabs(wandBvx) < 0.08) {
            wandBx = 0.0; wandBvx = 0.0;
        }
        if (targetBy == 0.0 && std::fabs(wandBy) < 0.025 && std::fabs(wandBvy) < 0.08) {
            wandBy = 0.0; wandBvy = 0.0;
        }

        int nqx = std::clamp(static_cast<int>(std::lround(wandBx * cat::LaserCursor::QX_HALF)),
                             -cat::LaserCursor::QX_HALF, cat::LaserCursor::QX_HALF);
        int nqy = std::clamp(static_cast<int>(std::lround(wandBy * cat::LaserCursor::QY_HALF)),
                             -cat::LaserCursor::QY_HALF, cat::LaserCursor::QY_HALF);
        bool returningToRest = (nqx == 0 && nqy == 0 && (wandQx != 0 || wandQy != 0));
        if ((nqx != wandQx || nqy != wandQy) && (returningToRest || (now - wandLastSwapMs >= 36.0))) {
            wandQx = nqx;
            wandQy = nqy;
            wandLastSwapMs = now;
            if (drawn) applyCursor(false, false);
        }
    }

    void updateTrayTip(const wchar_t* tip) {
        if (!trayAdded) return;
        wcsncpy_s(nid.szTip, tip, _TRUNCATE);
        nid.uFlags = NIF_TIP;
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    void addTrayIcon() {
        static const GUID kTrayGuid = {
            0x7E3C6B42, 0x9A51, 0x4F2D, {0x8B, 0x6E, 0x1C, 0x4A, 0x9D, 0x82, 0xE5, 0x01}
        };
        if (nid.hIcon) {
            DestroyIcon(nid.hIcon);
            nid.hIcon = nullptr;
        }
        nid = {};
        nid.cbSize = sizeof(nid);
        nid.hWnd = msgHwnd;
        nid.uID = 1;
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP | NIF_GUID;
        nid.guidItem = kTrayGuid;
        nid.uCallbackMessage = WM_APP_TRAY;
        nid.hIcon = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON,
                                                  GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0));
        if (!nid.hIcon) nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wcsncpy_s(nid.szTip, trayTipRunning(), _TRUNCATE);
        trayAdded = (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
        if (!trayAdded) {
            nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
            trayAdded = (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
        }
    }

    void showNativeContextMenu() {
        if (trayMenu.isOpen()) trayMenu.close();
        if (hasOrigin || dragging || yarnActive) {
            hasOrigin = false;
            cancelYarnImmediately();
        }
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        const bool en = useEnglish();
        if (isIntegrityBelowDesktop()) {
            AppendMenuW(menu, MF_STRING | MF_GRAYED, 0,
                        en ? L"Integrity Below Desktop (Input Blocked)" : L"权限低于桌面(鼠标监听受限)");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        }
        AppendMenuW(menu, MF_STRING, IDM_OPEN_PANEL, en ? L"Open Control Panel" : L"打开控制面板");

        HMENU actMenu = CreatePopupMenu();
        if (actMenu) {
            AppendMenuW(actMenu, MF_STRING, IDM_ACT_HISS,    en ? L"Hiss & Slam"  : L"弓背哈气");
            AppendMenuW(actMenu, MF_STRING, IDM_ACT_PAW,     en ? L"Double Slap"  : L"双爪拍地");
            AppendMenuW(actMenu, MF_STRING, IDM_ACT_ROLL,    en ? L"Roll"         : L"滚团翻滚");
            AppendMenuW(actMenu, MF_STRING, IDM_ACT_SPIN,    en ? L"Dizzy Spin"   : L"转晕冒星");
            AppendMenuW(actMenu, MF_STRING, IDM_ACT_PURR,    en ? L"Purr Hearts"  : L"呼噜爱心");
            AppendMenuW(actMenu, MF_STRING, IDM_ACT_STRETCH, en ? L"Big Stretch"  : L"伸大懒腰");
            AppendMenuW(actMenu, MF_STRING, IDM_ACT_GROOM,   en ? L"Groom Paw"    : L"舔爪洗脸");
            AppendMenuW(actMenu, MF_STRING, IDM_ACT_TAIL,    en ? L"Chase Tail"   : L"追咬尾巴");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(actMenu), en ? L"Play Actions" : L"触发互动动作");
        }

        AppendMenuW(menu, MF_STRING, IDM_TOGGLE,
                    userPaused ? (en ? L"Resume Cat" : L"恢复猫猫")
                               : (en ? L"Pause Cat"  : L"暂停猫猫"));
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        if (!isProcessElevated() || isIntegrityBelowDesktop()) {
            AppendMenuW(menu, MF_STRING, IDM_RESTART_ADMIN,
                        en ? L"Restart as Administrator" : L"以管理员身份重启");
        }
        AppendMenuW(menu, MF_STRING, IDM_EXIT, en ? L"Exit Maodie Cursor" : L"退出圆头耄耋");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(msgHwnd);
        TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_BOTTOMALIGN, pt.x, pt.y, msgHwnd, nullptr);
        PostMessageW(msgHwnd, WM_NULL, 0, 0);
        DestroyMenu(menu);
    }

    void removeTrayIcon() {
        if (trayAdded) {
            Shell_NotifyIconW(NIM_DELETE, &nid);
            trayAdded = false;
        }
        if (nid.hIcon) {
            DestroyIcon(nid.hIcon);
            nid.hIcon = nullptr;
        }
    }

    static cat::LiquidGlassMenu::CmdIds makeTrayCmdIds() {
        return {
            IDM_COAT_BLACK, IDM_COAT_ORANGE, IDM_COAT_CALICO, IDM_COAT_JIANZHOU,
            IDM_SIZE_SMALL, IDM_SIZE_MEDIUM, IDM_SIZE_LARGE,
            IDM_CUR_CATNIP, IDM_CUR_CATNIP_STATIC, IDM_CUR_LASER_DOT, IDM_CUR_NATIVE,
            IDM_YARN_HIDE_FILE, IDM_YARN_ALWAYS, IDM_YARN_OFF,
            IDM_FPS_AUTO, IDM_FPS_60, IDM_FPS_30,
            IDM_LANG_AUTO, IDM_LANG_ZH, IDM_LANG_EN,
            IDM_AUTO_FS, IDM_FUN_ANIMS, IDM_TEXT_FADE, IDM_HIDE_CAPTURE, IDM_AUTOSTART, IDM_HISS_SOUND,
            IDM_ACT_HISS, IDM_ACT_PAW, IDM_ACT_ROLL, IDM_ACT_SPIN,
            IDM_ACT_PURR, IDM_ACT_STRETCH, IDM_ACT_GROOM, IDM_ACT_TAIL,
            IDM_TOGGLE, IDM_EXIT
        };
    }

    cat::LiquidGlassMenu::State getTrayMenuState() const {
        cat::LiquidGlassMenu::State st;
        st.coat = static_cast<int>(coat);
        st.sizeVal = sizeVal;
        st.cursorStyle = static_cast<int>(cursorStyle);
        st.yarnMode = static_cast<int>(yarnMode);
        st.fpsCap = fpsCap;
        st.langMode = static_cast<int>(langMode);
        st.isEnglish = useEnglish();
        st.autoPauseFs = autoPauseFullscreen;
        st.funAnims = funAnimations;
        st.textFade = fadeOnTextSelect;
        st.hideCapture = hideFromCapture;
        st.autoStart = isAutoStartEnabled();
        st.hissSound = hissSound;
        st.userPaused = userPaused;
        st.autoPaused = autoPaused;
        return st;
    }

    void handleCommand(UINT cmdId) {
        bool redrawNow = false;
        switch (cmdId) {
            case IDM_COAT_BLACK:  coat = cat::CatCoat::Black;  savePrefs(); redrawNow = true; break;
            case IDM_COAT_ORANGE: coat = cat::CatCoat::Orange; savePrefs(); redrawNow = true; break;
            case IDM_COAT_CALICO: coat = cat::CatCoat::Calico; savePrefs(); redrawNow = true; break;
            case IDM_COAT_JIANZHOU: coat = cat::CatCoat::Maodie; savePrefs(); redrawNow = true; break;
            case IDM_SIZE_SMALL:  sizeVal = 55;  updateSpriteSizes(); savePrefs(); redrawNow = true; break;
            case IDM_SIZE_MEDIUM: sizeVal = 78;  updateSpriteSizes(); savePrefs(); redrawNow = true; break;
            case IDM_SIZE_LARGE:  sizeVal = 116; updateSpriteSizes(); savePrefs(); redrawNow = true; break;
            case IDM_FPS_AUTO:    fpsCap = 0;    savePrefs(); break;
            case IDM_FPS_60:      fpsCap = 60;   savePrefs(); break;
            case IDM_FPS_30:      fpsCap = 30;   savePrefs(); break;
            case IDM_LANG_AUTO:
                langMode = LangMode::Auto;
                savePrefs();
                updateTrayTip(suspended ? (userPaused ? trayTipPaused() : trayTipSilent()) : trayTipRunning());
                break;
            case IDM_LANG_ZH:
                langMode = LangMode::Zh;
                savePrefs();
                updateTrayTip(suspended ? (userPaused ? trayTipPaused() : trayTipSilent()) : trayTipRunning());
                break;
            case IDM_LANG_EN:
                langMode = LangMode::En;
                savePrefs();
                updateTrayTip(suspended ? (userPaused ? trayTipPaused() : trayTipSilent()) : trayTipRunning());
                break;
            case IDM_CUR_CATNIP:
                cursorStyle = cat::CursorStyle::CatnipWand;
                wandQx = wandQy = 0;
                wandInited = false;
                savePrefs();
                if (!suspended && drawn) applyCursor(dragging, true);
                break;
            case IDM_CUR_CATNIP_STATIC:
                cursorStyle = cat::CursorStyle::CatnipWandStatic;
                wandBx = wandBy = wandBvx = wandBvy = 0.0;
                wandQx = wandQy = 0;
                wandInited = false;
                savePrefs();
                if (!suspended && drawn) applyCursor(dragging, true);
                break;
            case IDM_CUR_LASER_DOT:
                cursorStyle = cat::CursorStyle::LaserDot;
                wandBx = wandBy = wandBvx = wandBvy = 0.0;
                wandQx = wandQy = 0;
                wandInited = false;
                savePrefs();
                if (!suspended && drawn) applyCursor(dragging, true);
                break;
            case IDM_CUR_NATIVE:
                cursorStyle = cat::CursorStyle::SystemNative;
                savePrefs();
                restoreCursor();
                break;
            case IDM_YARN_ALWAYS:
                yarnMode = YarnMode::Always;
                savePrefs();
                break;
            case IDM_YARN_HIDE_FILE:
                yarnMode = YarnMode::HideOnFileDrag;
                savePrefs();
                break;
            case IDM_YARN_OFF:
                yarnMode = YarnMode::Disabled;
                cancelYarnImmediately();
                savePrefs();
                break;
            case IDM_AUTO_FS:
                autoPauseFullscreen = !autoPauseFullscreen;
                savePrefs();
                checkFullscreen();
                break;
            case IDM_FUN_ANIMS:
                funAnimations = !funAnimations;
                if (ctrl) ctrl->setFunAnimations(funAnimations);
                savePrefs();
                redrawNow = true;
                break;
            case IDM_HISS_SOUND:
                hissSound = !hissSound;
                savePrefs();
                break;
            case IDM_TEXT_FADE:
                fadeOnTextSelect = !fadeOnTextSelect;
                if (!fadeOnTextSelect) {
                    textHoverActive = false;
                    textSelecting = false;
                    catAlphaTarget = 255.0;
                }
                savePrefs();
                redrawNow = true;
                break;
            case IDM_HIDE_CAPTURE:
                hideFromCapture = !hideFromCapture;
                applyCaptureVisibility();
                savePrefs();
                break;
            case IDM_AUTOSTART:
                if (!setAutoStart(!isAutoStartEnabled()))
                    MessageBoxW(msgHwnd,
                        useEnglish() ? L"Failed to update startup setting (registry access denied)."
                                     : L"设置开机自启动失败（注册表写入被拒绝）。",
                        L"Maodie Cursor", MB_OK | MB_ICONWARNING);
                break;
            case IDM_ACT_HISS:
            case IDM_ACT_PAW:
            case IDM_ACT_ROLL:
            case IDM_ACT_SPIN:
            case IDM_ACT_PURR:
            case IDM_ACT_STRETCH:
            case IDM_ACT_GROOM:
            case IDM_ACT_TAIL: {
                if (suspended) break;
                POINT pt{};
                GetCursorPos(&pt);
                updateMonitorFor(pt);
                double dipX = (pt.x - monRect.left) / dpiScale;
                double dipY = (pt.y - monRect.top) / dpiScale;
                double now = nowMs();
                ensureController(dipX, dipY, now);
                lastMoveMs = now;
                if (cmdId == IDM_ACT_HISS)         ctrl->triggerHiss();
                else if (cmdId == IDM_ACT_PAW)     ctrl->trigger(cat::ClipId::PawBoth);
                else if (cmdId == IDM_ACT_ROLL)    ctrl->trigger(cat::ClipId::Roll);
                else if (cmdId == IDM_ACT_SPIN)    ctrl->trigger(cat::ClipId::SpinFall);
                else if (cmdId == IDM_ACT_PURR)    ctrl->trigger(cat::ClipId::Purr360);
                else if (cmdId == IDM_ACT_STRETCH) ctrl->trigger(cat::ClipId::BigStretch);
                else if (cmdId == IDM_ACT_GROOM)   ctrl->trigger(cat::ClipId::GroomPaw);
                else if (cmdId == IDM_ACT_TAIL)    ctrl->trigger(cat::ClipId::TailChase);
                inLowPowerTier.store(false, std::memory_order_relaxed);
                wakeSignaled.store(false, std::memory_order_relaxed);
                redrawNow = true;
                break;
            }
            case IDM_OPEN_PANEL:  showTrayMenu(); break;
            case IDM_RESTART_ADMIN:
                restartAsAdmin();
                break;
            case IDM_TOGGLE:      togglePause(); break;
            case IDM_EXIT:        DestroyWindow(msgHwnd); break;
        }
        if (redrawNow && !suspended) {
            double now = nowMs();
            renderFrame(now);
            armNextTimer(now);
        }
    }

    void showTrayMenu() {
        if (trayMenu.isOpen()) {
            trayMenu.close();
            return;
        }
        if (trayMenu.wasJustDismissedByTray()) {
            return;
        }
        if (hasOrigin || dragging || yarnActive) {
            hasOrigin = false;
            cancelYarnImmediately();
        }
        POINT pt{};
        GetCursorPos(&pt);
        HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        RECT menuWork{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi)) {
            menuWork = mi.rcWork;
        }
        double menuDpi = getMonitorDpiScale(mon);
        trayMenu.open(
            hInst, pt, menuWork, menuDpi, makeTrayCmdIds(),
            [this]() { return getTrayMenuState(); },
            [this](UINT cmdId, bool /*closeAfter*/) { handleCommand(cmdId); },
            hideFromCapture);
    }

    void updateSpriteSizes() {
        SpriteBox box = spriteBoxForSize(sizeVal);
        int physCat = std::max(64, static_cast<int>(std::lround(box.dipSize * dpiScale)));
        catWin.canvas().setScratch(&sharedScratch);
        yarnWin.canvas().setScratch(&sharedScratch);
        catWin.ensureSize(physCat, physCat);
        if (yarnWin.visible()) {
            int physYarn = std::max(64, static_cast<int>(std::lround(box.yarnDip * dpiScale)));
            yarnWin.ensureSize(physYarn, physYarn);
        }
        sharedScratch.shrinkTo(physCat, physCat);
    }

    bool updateMonitorFor(POINT pt, bool forceRefresh = false) {
        HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        bool ptOutsideCached = (curMon != nullptr) &&
                               (pt.x < monRect.left || pt.x >= monRect.right ||
                                pt.y < monRect.top  || pt.y >= monRect.bottom);
        if (!forceRefresh && !ptOutsideCached && mon == curMon && curMon != nullptr) return false;

        bool hadPrevMon = (curMon != nullptr);
        RECT oldRect = monRect;
        double oldDpi = dpiScale;

        RECT newRect{}, newWork{};
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            newRect = mi.rcMonitor;
            newWork = mi.rcWork;
        } else {
            newRect = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
            newWork = newRect;
        }
        double newDpi = getMonitorDpiScale(mon);
        int newHz = getMonitorRefreshHz(mon);

        bool monChanged  = (!hadPrevMon || mon != curMon);
        bool rectChanged = (newRect.left != monRect.left || newRect.top != monRect.top ||
                            newRect.right != monRect.right || newRect.bottom != monRect.bottom);
        bool workChanged = (newWork.left != workRect.left || newWork.top != workRect.top ||
                            newWork.right != workRect.right || newWork.bottom != workRect.bottom);
        bool dpiChanged  = (std::fabs(newDpi - dpiScale) > 1e-4);
        bool hzChanged   = (newHz != monHz);

        if (!monChanged && !rectChanged && !dpiChanged && !hzChanged) {
            if (workChanged) workRect = newWork;
            return false;
        }

        curMon = mon;
        monRect = newRect;
        workRect = newWork;
        dpiScale = newDpi;
        monHz = newHz;
        viewW = static_cast<double>(monRect.right - monRect.left) / dpiScale;
        viewH = static_cast<double>(monRect.bottom - monRect.top) / dpiScale;
        updateSpriteSizes();
        if (ctrl) {
            if (hadPrevMon) {
                ctrl->remapMonitor(static_cast<double>(oldRect.left), static_cast<double>(oldRect.top), oldDpi,
                                   static_cast<double>(monRect.left), static_cast<double>(monRect.top), dpiScale,
                                   viewW, viewH);
            } else {
                ctrl->setBounds(viewW, viewH);
            }
        }
        if (yarnActive) {
            if (hadPrevMon && oldDpi > 0.0 && dpiScale > 0.0) {
                double nyDipX = (yarn.x * oldDpi + static_cast<double>(oldRect.left - monRect.left)) / dpiScale;
                double nyDipY = (yarn.z * cat::YarnBall::SE * oldDpi + static_cast<double>(oldRect.top - monRect.top)) / dpiScale;
                yarn.x = nyDipX;
                yarn.z = nyDipY / cat::YarnBall::SE;
            }
            yarn.setBounds(0.0, viewW, 0.0, viewH, sizeVal / 100.0, false);
        }
        if (dpiChanged && drawn && !suspended && !selfTest) {
            applyCursor(dragging, true);
        }
        wandInited = false;
        return true;
    }

    // Re-query monitor resolution, work area & DPI (handles boot-time display/DPI init,
    // resolution/scale changes, taskbar startup, and exiting fullscreen games).
    void refreshDisplayMetrics(bool redrawIfChanged = true) {
        if (selfTest || closing) return;
        POINT pt{};
        GetCursorPos(&pt);
        bool changed = updateMonitorFor(pt, true);
        if (changed && redrawIfChanged && !suspended) {
            double now = nowMs();
            hasPrevPt = false; // force re-feeding cursor in the updated monitor coordinate space
            pollPointer(pt, now);
            renderFrame(now);
            armNextTimer(now);
        }
    }

    void ensureController(double dipX, double dipY, double now) {
        if (!ctrl) {
            ctrl = std::make_unique<cat::CatController>(dipX, dipY, sizeVal / 100.0, false);
            ctrl->setBounds(viewW, viewH);
            ctrl->setFunAnimations(funAnimations);
            lastTickMs = now - 16.0;
        }
    }

    void beginYarn(double dipX, double dipY) {
        double scale = sizeVal / 100.0;
        yarn.beginAt(dipX, dipY, viewW, viewH, scale);
        yarnActive = true;
        yarnHeld = true;
        yarnZState = 0;
        yarnGripTime = 0.0;
        yarnGrabbed = ctrl ? ctrl->grab(yarn.r * 1.45 / scale, yarn.r * cat::YarnBall::CE) : false;
        SpriteBox box = spriteBoxForSize(sizeVal);
        int physYarn = std::max(64, static_cast<int>(std::lround(box.yarnDip * dpiScale)));
        yarnWin.canvas().setScratch(&sharedScratch);
        yarnWin.ensureSize(physYarn, physYarn);
    }

    void releaseYarn(double now) {
        if (!yarnHeld) return;
        if (ctrl) ctrl->drop();
        yarnHeld = false;
        yarnReleasedMs = now;
        yarn.releaseVelocity();
    }

    void beginFilePush() {
        fileDragging = true;
        filePushGrabbed = ctrl ? ctrl->grab(0.0, 0.0) : false;
    }

    void beginResizeTug() {
        resizeDragging = true;
        resizeTugGrabbed = ctrl ? ctrl->setResizeTug(true) : false;
    }

    // Smoothly hide yarn & restore cursor when an OS file drag image appears mid-drag,
    // while keeping the cat's cute front-paw push pose (matching the original web demo!).
    void switchYarnToFilePush() {
        if (dragging) {
            dragging = false;
            if (drawn) applyCursor(false, true);
        }
        yarnHeld = false;
        yarnActive = false;
        yarnGrabbed = false;
        yarnZState = 0;
        yarnWin.hide(true);
        beginFilePush();
    }

    // Smoothly switch from yarn to the playful window-resize helper animation (keeps resize arrow visible!)
    void switchYarnToResizeTug() {
        if (dragging) {
            dragging = false;
            if (drawn) applyCursor(false, true);
        }
        yarnHeld = false;
        yarnActive = false;
        yarnGrabbed = false;
        yarnZState = 0;
        yarnWin.hide(true);
        beginResizeTug();
    }

    // Smoothly hide yarn & restore cursor when a drag enters text selection (keeps selected text & cursor readable!)
    void switchYarnToTextSelect() {
        if (dragging) {
            dragging = false;
            if (drawn) applyCursor(false, true);
        }
        if (yarnHeld && ctrl) ctrl->drop();
        yarnHeld = false;
        yarnActive = false;
        yarnGrabbed = false;
        yarnZState = 0;
        yarnWin.hide(true);
        textSelecting = true;
    }

    void cancelYarnImmediately() {
        if (dragging) {
            dragging = false;
            if (drawn) applyCursor(false, true);
        }
        if ((yarnHeld || fileDragging || resizeDragging) && ctrl) ctrl->drop();
        fileDragging = false;
        filePushGrabbed = false;
        resizeDragging = false;
        resizeTugGrabbed = false;
        yarnHeld = false;
        yarnActive = false;
        yarnGrabbed = false;
        yarnZState = 0;
        yarnWin.hide(true);
    }

    void releaseBallFromInput(POINT pt, double now) {
        hasOrigin = false;
        dragOriginIsFileArea = false;
        dragOriginIsResizeBorder = false;
        dragOriginIsText = false;
        textSelecting = false;
        suppressYarnThisDrag = false;
        if (resizeDragging) {
            resizeDragging = false;
            resizeTugGrabbed = false;
            if (ctrl) ctrl->setResizeTug(false);
        }
        if (fileDragging) {
            fileDragging = false;
            filePushGrabbed = false;
            if (ctrl) ctrl->drop();
        }
        if (!dragging) return;
        dragging = false;
        applyCursor(false, true);
        updateMonitorFor(pt);
        double dipX = (pt.x - monRect.left) / dpiScale;
        double dipY = (pt.y - monRect.top) / dpiScale;
        ensureController(dipX, dipY, now);
        ctrl->pointerMove(dipX, dipY, now);
        releaseYarn(now);
    }

    void restartAsAdmin() {
        std::wstring exe = getExePath();
        std::wstring dir = getExeDir();
        HINSTANCE res = ShellExecuteW(nullptr, L"runas", exe.c_str(), L"--restart", dir.c_str(), SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(res) > 32) {
            DestroyWindow(msgHwnd);
        }
    }

    bool installRawInput() {
        if (rawInputActive) return true;
        if (!msgHwnd) return false;
        RAWINPUTDEVICE rid{};
        rid.usUsagePage = 0x01; // HID_USAGE_PAGE_GENERIC
        rid.usUsage     = 0x02; // HID_USAGE_GENERIC_MOUSE
        rid.dwFlags     = RIDEV_INPUTSINK;
        rid.hwndTarget  = msgHwnd;
        rawInputActive = (RegisterRawInputDevices(&rid, 1, sizeof(rid)) != FALSE);
        return rawInputActive;
    }

    void uninstallRawInput() {
        if (!rawInputActive) return;
        RAWINPUTDEVICE rid{};
        rid.usUsagePage = 0x01;
        rid.usUsage     = 0x02;
        rid.dwFlags     = RIDEV_REMOVE;
        rid.hwndTarget  = nullptr;
        RegisterRawInputDevices(&rid, 1, sizeof(rid));
        rawInputActive = false;
    }

    void dispatchMouseButtonDown(int bi, POINT pt, double now, int src) {
        if (suspended || closing || bi < 0 || bi > 2) return;
        if (trayMenu.containsScreenPoint(pt)) return;
        // Deduplicate across RawInput(1), Hook(2), AsyncKey(3); never drop rapid same-source double/triple clicks
        if (src != lastBtnSrc[bi] && (now - lastBtnMs[bi]) < 60.0) return;
        lastBtnMs[bi] = now;
        lastBtnSrc[bi] = src;

        updateMonitorFor(pt);
        double dipX = (pt.x - monRect.left) / dpiScale;
        double dipY = (pt.y - monRect.top) / dpiScale;
        ensureController(dipX, dipY, now);
        lastMoveMs = now;
        if (bi == 0) {
            hasOrigin = true;
            dragOrigin = pt;
            dragDownMs = now;
            dragOriginIsResizeBorder = isWindowResizeBorderOrigin(pt);
            dragOriginIsText = (!dragOriginIsResizeBorder && fadeOnTextSelect)
                                   ? (isSystemTextCursor() || textHoverActive) : false;
            dragOriginIsFileArea = (!dragOriginIsResizeBorder && !dragOriginIsText && yarnMode == YarnMode::HideOnFileDrag)
                                       ? isFileDragOrigin(pt) : false;
            textSelecting = false;
            suppressYarnThisDrag = false;
        }
        static constexpr cat::PawSide kSides[3] = {cat::PawSide::Left, cat::PawSide::Right, cat::PawSide::Both};
        ctrl->press(kSides[bi], dipX, dipY, now);
        if (inLowPowerTier.load(std::memory_order_relaxed)) {
            inLowPowerTier.store(false, std::memory_order_relaxed);
            wakeSignaled.store(false, std::memory_order_relaxed);
            armNextTimer(now);
        }
    }

    void dispatchMouseWheel(bool horiz, int delta, POINT pt, double now, int src) {
        if (suspended || closing || delta == 0) return;
        double& lastMs = horiz ? lastHWheelMs : lastWheelMs;
        int& lastSrc   = horiz ? lastHWheelSrc : lastWheelSrc;
        if (src != lastSrc && (now - lastMs) < 40.0) return;
        lastMs = now;
        lastSrc = src;

        updateMonitorFor(pt);
        double dipX = (pt.x - monRect.left) / dpiScale;
        double dipY = (pt.y - monRect.top) / dpiScale;
        ensureController(dipX, dipY, now);
        lastMoveMs = now;
        ctrl->scroll(horiz ? static_cast<double>(delta) : 0.0, horiz ? 0.0 : static_cast<double>(-delta), now);
        if (inLowPowerTier.load(std::memory_order_relaxed)) {
            inLowPowerTier.store(false, std::memory_order_relaxed);
            wakeSignaled.store(false, std::memory_order_relaxed);
            armNextTimer(now);
        }
    }

    void handleRawInput(HRAWINPUT hRaw, double now) {
        if (suspended || closing || selfTest) return;
        alignas(RAWINPUT) uint8_t buf[256];
        UINT sz = sizeof(buf);
        if (GetRawInputData(hRaw, RID_INPUT, buf, &sz, sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1)) {
            return;
        }
        const auto* ri = reinterpret_cast<const RAWINPUT*>(buf);
        if (ri->header.dwType != RIM_TYPEMOUSE) return;
        const USHORT flags = ri->data.mouse.usButtonFlags;
        if (flags == 0) return;
        POINT pt{};
        GetCursorPos(&pt);
        if (flags & RI_MOUSE_LEFT_BUTTON_DOWN)   dispatchMouseButtonDown(0, pt, now, 1);
        if (flags & RI_MOUSE_LEFT_BUTTON_UP)     releaseBallFromInput(pt, now);
        if (flags & RI_MOUSE_RIGHT_BUTTON_DOWN)  dispatchMouseButtonDown(1, pt, now, 1);
        if (flags & RI_MOUSE_MIDDLE_BUTTON_DOWN) dispatchMouseButtonDown(2, pt, now, 1);
        if (flags & RI_MOUSE_WHEEL) {
            dispatchMouseWheel(false, static_cast<short>(ri->data.mouse.usButtonData), pt, now, 1);
        }
        if (flags & RI_MOUSE_HWHEEL) {
            dispatchMouseWheel(true, static_cast<short>(ri->data.mouse.usButtonData), pt, now, 1);
        }
    }

    void handleMouseEvents(double now) {
        MouseEventItem ev{};
        while (mouseRing.pop(ev)) {
            if (suspended || closing) continue;
            switch (ev.msg) {
                case WM_LBUTTONDOWN:
                    dispatchMouseButtonDown(0, ev.pt, now, 2);
                    break;
                case WM_LBUTTONUP:
                    releaseBallFromInput(ev.pt, now);
                    break;
                case WM_RBUTTONDOWN:
                    dispatchMouseButtonDown(1, ev.pt, now, 2);
                    break;
                case WM_MBUTTONDOWN:
                    dispatchMouseButtonDown(2, ev.pt, now, 2);
                    break;
                case WM_MOUSEWHEEL:
                    dispatchMouseWheel(false, ev.delta, ev.pt, now, 2);
                    break;
                case WM_MOUSEHWHEEL:
                    dispatchMouseWheel(true, ev.delta, ev.pt, now, 2);
                    break;
            }
        }
    }

    bool shouldSuppressYarnDrag(bool activeFileDrag) const {
        if (yarnMode == YarnMode::Disabled) return true;
        if (yarnMode == YarnMode::HideOnFileDrag) {
            return activeFileDrag;
        }
        return false;
    }

    void pollPointer(POINT pt, double now) {
        if (hasOrigin) {
            if (GetAsyncKeyState(VK_LBUTTON) >= 0) {
                releaseBallFromInput(pt, now);
            } else if (dragging) {
                if (isWindowMoveSizeActive()) {
                    // Window resize/move started: hide yarn, keep directional cursor visible & brace paws onto border!
                    suppressYarnThisDrag = true;
                    switchYarnToResizeTug();
                } else if (fadeOnTextSelect && isSystemTextCursor()) {
                    // Drag started on margin/blank area and entered text selection: hide yarn, restore cursor & fade cat!
                    suppressYarnThisDrag = true;
                    switchYarnToTextSelect();
                } else if (yarnMode == YarnMode::HideOnFileDrag && isActiveFileDrag()) {
                    // If an OS file drag starts slightly after yarn appeared, seamlessly switch to cursor-visible file push
                    suppressYarnThisDrag = true;
                    switchYarnToFilePush();
                }
            } else if (!fileDragging && !resizeDragging && !textSelecting && !suppressYarnThisDrag) {
                long long dx = pt.x - dragOrigin.x;
                long long dy = pt.y - dragOrigin.y;
                long long distSq = dx * dx + dy * dy;
                bool activeResize = dragOriginIsResizeBorder || isWindowMoveSizeActive();
                bool activeTextSel = (!activeResize && fadeOnTextSelect && dragOriginIsText);
                bool activeDrag = (!activeResize && !activeTextSel && yarnMode == YarnMode::HideOnFileDrag) ? isActiveFileDrag() : false;
                if (activeResize && distSq >= 36) {
                    // Grabbing a window border/titlebar: never show yarn, never hide resize arrows, play tug animation!
                    suppressYarnThisDrag = true;
                    updateMonitorFor(pt);
                    double dipX = (pt.x - monRect.left) / dpiScale;
                    double dipY = (pt.y - monRect.top) / dpiScale;
                    ensureController(dipX, dipY, now);
                    ctrl->pointerMove(dipX, dipY, now);
                    beginResizeTug();
                } else if (activeTextSel && distSq >= 36) {
                    // Drag-selecting text: keep cursor visible, suppress yarn ball, and fade the cat cleanly so text stays readable!
                    textSelecting = true;
                    suppressYarnThisDrag = true;
                } else if (activeDrag) {
                    // Real OS file drag confirmed: hide yarn with zero flash & enter Stretch push pose
                    suppressYarnThisDrag = true;
                    updateMonitorFor(pt);
                    double dipX = (pt.x - monRect.left) / dpiScale;
                    double dipY = (pt.y - monRect.top) / dpiScale;
                    ensureController(dipX, dipY, now);
                    ctrl->pointerMove(dipX, dipY, now);
                    beginFilePush();
                } else {
                    int dragMinPx = std::max({GetSystemMetrics(SM_CXDRAG), GetSystemMetrics(SM_CYDRAG), 8});
                    long long dragMinSq = static_cast<long long>(dragMinPx) * dragMinPx;
                    long long dragFastSq = static_cast<long long>(dragMinPx + 6) * (dragMinPx + 6);
                    if (distSq >= dragMinSq && ((now - dragDownMs >= 95.0) || distSq >= dragFastSq)) {
                        if (shouldSuppressYarnDrag(false)) {
                            // Disabled mode: any drag (sliders/windows/files) plays Stretch push pose without yarn
                            suppressYarnThisDrag = true;
                            updateMonitorFor(pt);
                            double dipX = (pt.x - monRect.left) / dpiScale;
                            double dipY = (pt.y - monRect.top) / dpiScale;
                            ensureController(dipX, dipY, now);
                            ctrl->pointerMove(dipX, dipY, now);
                            beginFilePush();
                        } else {
                            // Inside Desktop/Explorer, wait briefly past the OS drag threshold (~10px or 90ms)
                            // so real icon drags trigger SysDragImage/OLE before showing yarn, while blank-area drags show yarn!
                            int waitPx = std::max({GetSystemMetrics(SM_CXDRAG), GetSystemMetrics(SM_CYDRAG), 4}) + 6;
                            bool pastFileAreaGrace = !dragOriginIsFileArea ||
                                                     distSq >= static_cast<long long>(waitPx) * waitPx ||
                                                     (now - dragDownMs >= 90.0);
                            if (pastFileAreaGrace) {
                                dragging = true;
                                if (drawn) applyCursor(true, true);
                                updateMonitorFor(pt);
                                double dipX = (pt.x - monRect.left) / dpiScale;
                                double dipY = (pt.y - monRect.top) / dpiScale;
                                ensureController(dipX, dipY, now);
                                ctrl->pointerMove(dipX, dipY, now);
                                beginYarn(dipX, dipY);
                            }
                        }
                    }
                }
            }
        }
        if (!hasPrevPt || prevPt.x != pt.x || prevPt.y != pt.y) {
            hasPrevPt = true;
            prevPt = pt;
            lastMoveMs = now;
            updateMonitorFor(pt);
            double dipX = (pt.x - monRect.left) / dpiScale;
            double dipY = (pt.y - monRect.top) / dpiScale;
            ensureController(dipX, dipY, now);
            ctrl->setScale(sizeVal / 100.0);
            ctrl->pointerMove(dipX, dipY, now);
        }

        // Zero-hook rising-edge detection for Ctrl+C/X (backup to WM_CLIPBOARDUPDATE) and Ctrl+V paste!
        if (!selfTest && funAnimations && ctrl) {
            bool ctrlDown = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            bool copyDown = ctrlDown && (((GetAsyncKeyState('C') & 0x8000) != 0) || ((GetAsyncKeyState('X') & 0x8000) != 0));
            bool pasteDown = ctrlDown && ((GetAsyncKeyState('V') & 0x8000) != 0);
            if (copyDown && !prevCtrlCopyDown) {
                ctrl->onClipboardCopy(now);
            }
            if (pasteDown && !prevCtrlPasteDown) {
                ctrl->onClipboardPaste(now);
            }
            prevCtrlCopyDown = copyDown;
            prevCtrlPasteDown = pasteDown;
        }

        // Tertiary fallback: detect mouse clicks via GetAsyncKeyState (including tap bit 0x0001)
        // in case both Raw Input and WH_MOUSE_LL are unavailable or blocked across privilege levels.
        if (!selfTest && !suspended && !trayMenu.containsScreenPoint(pt)) {
            static constexpr int kVks[3] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON};
            for (int bi = 0; bi < 3; ++bi) {
                SHORT ks = GetAsyncKeyState(kVks[bi]);
                bool down = (ks & 0x8000) != 0;
                bool tapped = (ks & 0x0001) != 0;
                if (((down && !prevAsyncBtn[bi]) || (!down && !prevAsyncBtn[bi] && tapped)) &&
                    (now - lastBtnMs[bi]) > 80.0) {
                    dispatchMouseButtonDown(bi, pt, now, 3);
                }
                prevAsyncBtn[bi] = down;
            }
        } else {
            prevCtrlCopyDown = false;
            prevCtrlPasteDown = false;
        }
    }

    void renderFrame(double now) {
        if (suspended || closing || !ctrl) return;
        if (!catWin.bits() || catWin.width() <= 0 || catWin.height() <= 0) return;
        if (fpsStartMs == 0.0) fpsStartMs = now;
        if (now > fpsStartMs + 500.0) {
            fpsFrames++;
            fpsWorstMs = std::max(fpsWorstMs, now - lastTickMs);
            if (now > fpsStartMs + 3500.0) {
                double fps = 1000.0 * fpsFrames / (now - fpsStartMs - 500.0);
                wchar_t tip[128];
                swprintf_s(tip, useEnglish() ? L"Maodie Cursor fps %.1f worstMs %.1f"
                                             : L"圆头耄耋 fps %.1f worstMs %.1f", fps, fpsWorstMs);
                updateTrayTip(tip);
                fpsStartMs = now;
                fpsFrames = 0;
                fpsWorstMs = 0.0;
            }
        }

        double frameStartMs = nowMs();

        double dt = std::clamp((now - lastTickMs) / 1000.0, 0.001, 0.05);
        lastTickMs = now;

        ctrl->setScale(sizeVal / 100.0);
        ctrl->setFunAnimations(funAnimations);

        // 1) Low-frequency (250ms) OS busy cursor check -> seated Loading spinner (zero overhead)
        if (!selfTest && funAnimations && (now - lastBusyPollMs >= 250.0)) {
            lastBusyPollMs = now;
            if (isSystemBusyCursor()) {
                if (busySinceMs == 0.0) busySinceMs = now;
                ctrl->setSystemLoading(now - busySinceMs >= 150.0);
            } else {
                busySinceMs = 0.0;
                ctrl->setSystemLoading(false);
            }
        } else if (!funAnimations) {
            busySinceMs = 0.0;
            ctrl->setSystemLoading(false);
        }

        const auto& p = ctrl->update(dt, now);
        if (ctrl->consumeHissSoundTrigger() && !selfTest && coat == cat::CatCoat::Maodie && hissSound && !suspended) {
            static ULONGLONG s_lastHissTick = 0;
            ULONGLONG tick = GetTickCount64();
            if (tick - s_lastHissTick > 450) {
                s_lastHissTick = tick;
                PlaySoundW(MAKEINTRESOURCEW(201), GetModuleHandleW(nullptr), SND_RESOURCE | SND_ASYNC | SND_NODEFAULT);
            }
        }

        // 7) Zero-API taskbar edge perch check: if cursor rests near the bottom taskbar edge, dangle tail!
        if (!selfTest && funAnimations && (monRect.bottom - workRect.bottom) >= 16) {
            double workBottomDip = static_cast<double>(workRect.bottom - monRect.top) / dpiScale;
            bool nearBottomTaskbar = (std::fabs(p.hotY - workBottomDip) <= 55.0) && (p.hotY <= workBottomDip + 22.0);
            ctrl->setEdgePerch(nearBottomTaskbar);
        } else if (!selfTest) {
            ctrl->setEdgePerch(false);
        }
        updateWandBend(p.hotX, p.hotY, dt, now);

        // Compute subpixel-exact physical top-left of the size-adaptive DIP cat window
        SpriteBox box = spriteBoxForSize(sizeVal);
        double idealX = std::round(p.x) - box.anchorX;
        double idealY = std::round(p.y) - box.anchorY;
        int physX = monRect.left + static_cast<int>(std::lround(idealX * dpiScale));
        int physY = monRect.top + static_cast<int>(std::lround(idealY * dpiScale));
        double winDipX = (physX - monRect.left) / dpiScale;
        double winDipY = (physY - monRect.top) / dpiScale;

        auto& ctx = catWin.canvas();
        ctx.resetState();
        ctx.clear();
        ctx.save();
        ctx.scale(dpiScale, dpiScale);
        ctx.translate(-winDipX, -winDipY);
        cat::CatRig::DrawOpts opts;
        opts.x = p.x;
        opts.y = p.y;
        opts.scale = p.scale;
        opts.coat = coat;
        opts.hasView = true;
        opts.view[0] = 0.0; opts.view[1] = 0.0; opts.view[2] = viewW; opts.view[3] = viewH;
        opts.clipNoteAlpha = p.clipNoteAlpha;
        opts.clipNoteToss = p.clipNoteToss;
        rig.draw(ctx, p.pose, opts);
        ctx.restore();

        // Low-frequency (80ms) OS I-beam text cursor check -> smooth hardware-alpha fade so cat never obscures text!
        if (!selfTest && fadeOnTextSelect && (now - lastTextPollMs >= 80.0)) {
            lastTextPollMs = now;
            if (isSystemTextCursor()) {
                textLeftSinceMs = 0.0;
                if (textHoverSinceMs == 0.0) textHoverSinceMs = now;
                if (now - textHoverSinceMs >= 160.0) textHoverActive = true;
            } else {
                textHoverSinceMs = 0.0;
                if (textHoverActive) {
                    if (textLeftSinceMs == 0.0) textLeftSinceMs = now;
                    if (now - textLeftSinceMs >= 240.0) textHoverActive = false;
                }
            }
        } else if (!fadeOnTextSelect) {
            textHoverSinceMs = textLeftSinceMs = 0.0;
            textHoverActive = false;
            textSelecting = false;
        }
        catAlphaTarget = !fadeOnTextSelect ? 255.0
                       : textSelecting     ? 58.0   // ~23% opacity during active text drag-selection
                       : textHoverActive   ? 125.0  // ~49% gentle translucent while hovering/typing in text
                                           : 255.0;
        double alphaTau = textSelecting ? 0.045 : 0.085;
        catAlpha += (catAlphaTarget - catAlpha) * (1.0 - std::exp(-dt / alphaTau));
        if (std::fabs(catAlpha - catAlphaTarget) < 0.6) catAlpha = catAlphaTarget;
        uint8_t presentAlpha = static_cast<uint8_t>(std::lround(std::clamp(catAlpha, 40.0, 255.0)));

        catWin.present(physX, physY, presentAlpha);

        if (fileDragging && !filePushGrabbed) {
            filePushGrabbed = ctrl->grab(0.0, 0.0);
        }
        if (resizeDragging && !resizeTugGrabbed) {
            resizeTugGrabbed = ctrl->setResizeTug(true);
        }

        // Yarn ball window (only allocated & shown while dragging or fading out)
        if (yarnActive) {
            if (yarnHeld) {
                if (!yarnGrabbed) yarnGrabbed = ctrl->grab(yarn.r * 1.45 / p.scale, yarn.r * cat::YarnBall::CE);
                yarnGripTime += dt;
                double g = p.grip.valid ? p.grip.g : 0.0;
                double angle = p.pose.root.yaw;
                double hx = p.hotX, hy = p.hotY + yarn.r * cat::YarnBall::CE;
                double gx = p.grip.valid ? p.grip.x : 0.0;
                double gy = p.grip.valid ? p.grip.y : 0.0;
                double tx = hx + g * (gx + std::sin(angle) * yarn.r * 0.85 - hx);
                double ty = hy + g * (gy + std::cos(angle) * yarn.r * 0.85 * cat::YarnBall::SE - hy);
                double blend = std::max(1.0 - std::exp(-dt / 0.035), std::min(1.0, yarnGripTime / 0.3));
                yarn.carry(yarn.x + (tx - yarn.x) * blend,
                           yarn.z + (ty / cat::YarnBall::SE - yarn.z) * blend, dt);
            } else if (now - yarnReleasedMs >= 900.0) {
                yarnActive = false;
                yarnZState = 0;
                yarnWin.hide(true); // free DIB & scratch buffers to save RAM when not dragging!
            }
            if (yarnActive) {
                yarn.step(dt, yarnHeld);
                double yarnGroundY = yarn.z * cat::YarnBall::SE;
                double halfY = box.yarnDip * 0.5;
                double yIdealX = std::round(yarn.x) - halfY;
                double yIdealY = std::round(yarnGroundY) - halfY;
                int yPhysX = monRect.left + static_cast<int>(std::lround(yIdealX * dpiScale));
                int yPhysY = monRect.top + static_cast<int>(std::lround(yIdealY * dpiScale));
                double yDipX = (yPhysX - monRect.left) / dpiScale;
                double yDipY = (yPhysY - monRect.top) / dpiScale;

                auto& yctx = yarnWin.canvas();
                yctx.resetState();
                yctx.clear();
                yctx.save();
                yctx.scale(dpiScale, dpiScale);
                yctx.translate(-yDipX, -yDipY);
                yarn.draw(yctx);
                yctx.restore();

                bool wasVisible = yarnWin.visible();
                double op = yarnHeld ? 1.0 : std::clamp((900.0 - (now - yarnReleasedMs)) / 500.0, 0.0, 1.0);
                // Sync yarn ball opacity with catAlpha so the ball is never opaque while the cat fades over text!
                uint8_t yarnAlpha = static_cast<uint8_t>(std::lround(std::clamp(op * catAlpha, 0.0, 255.0)));
                yarnWin.present(yPhysX, yPhysY, yarnAlpha);

                // 3D depth-sorted Z-order between cat and yarn ball (with +/-2.5 DIP hysteresis):
                // Cat stays in front when pushing upward/sideways; yarn moves in front only when truly below/ahead of cat.
                double splitY = p.y + yarn.r * 0.35;
                bool wantYarnInFront = (yarnZState == 2) ? (yarnGroundY > splitY - 2.5)
                                                         : (yarnGroundY > splitY + 2.5);
                syncYarnZOrder(wantYarnInFront, !wasVisible);
            }
        }

        // Periodically reaffirm topmost Z-order only if another topmost window actually covers us
        if (now - lastTopmostMs > 2500.0 && !trayMenu.isOpen()) {
            lastTopmostMs = now;
            if (yarnActive && yarnWin.visible()) {
                LayeredSprite& frontWin = (yarnZState == 2) ? yarnWin : catWin;
                LayeredSprite& backWin  = (yarnZState == 2) ? catWin  : yarnWin;
                if (frontWin.isCoveredByOtherTopmost(backWin.hwnd())) {
                    SetWindowPos(frontWin.hwnd(), HWND_TOPMOST, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                    backWin.placeBehind(frontWin.hwnd());
                }
            } else {
                catWin.ensureTopmost(nullptr);
            }
        }

        if (!drawn) {
            drawn = true;
            if (!selfTest && !suspended && activeEvent && WaitForSingleObject(activeEvent, 0) != WAIT_OBJECT_0) {
                applyCursor(false, true);
            }
        }

        double renderElapsed = nowMs() - frameStartMs;
        if (renderElapsed >= 0.0 && renderElapsed < 100.0) {
            avgRenderMs = avgRenderMs * 0.9 + renderElapsed * 0.1;
        }
    }

    bool installMouseHook();
    void uninstallMouseHook();

    void syncActiveState() {
        if (selfTest || closing) return;
        bool wantSuspend = userPaused || (autoPauseFullscreen && autoPaused);
        if (wantSuspend == suspended) {
            if (suspended) {
                updateTrayTip(userPaused ? trayTipPaused() : trayTipSilent());
            }
            return;
        }
        suspended = wantSuspend;
        dragging = false;
        fileDragging = false;
        filePushGrabbed = false;
        resizeDragging = false;
        resizeTugGrabbed = false;
        hasOrigin = hasPrevPt = false;
        dragOriginIsFileArea = dragOriginIsResizeBorder = dragOriginIsText = textSelecting = suppressYarnThisDrag = false;
        textHoverActive = false;
        textHoverSinceMs = textLeftSinceMs = 0.0;
        catAlpha = catAlphaTarget = 255.0;
        inLowPowerTier.store(false, std::memory_order_relaxed);
        wakeSignaled.store(false, std::memory_order_relaxed);
        yarnHeld = false;
        yarnActive = false;
        yarnZState = 0;
        yarnWin.hide(true);
        wandBx = wandBy = wandBvx = wandBvy = wandSmVx = wandSmVy = 0.0;
        wandQx = wandQy = 0;
        wandInited = false;
        if (suspended) {
            if (waitTimer) CancelWaitableTimer(waitTimer);
            uninstallRawInput();
            uninstallMouseHook();
            restoreCursor();
            ctrl.reset();
            catWin.hide(false);
            updateTrayTip(userPaused ? trayTipPaused() : trayTipSilent());
        } else {
            installRawInput();
            installMouseHook();
            POINT pt{};
            GetCursorPos(&pt);
            updateMonitorFor(pt, true);
            double now = nowMs();
            pollPointer(pt, now);
            renderFrame(now);
            if (drawn && (!activeEvent || WaitForSingleObject(activeEvent, 0) != WAIT_OBJECT_0)) {
                applyCursor(false, true);
            }
            if (funAnimations && ctrl) ctrl->meow(0.65);
            updateTrayTip(trayTipRunning());
            armNextTimer(now);
        }
    }

    void togglePause() {
        if (selfTest) return;
        userPaused = !userPaused;
        syncActiveState();
    }

    void checkFullscreen() {
        if (selfTest || closing) return;
        if (!trayAdded) addTrayIcon();
        // Watchdog: keep global input hooks healthy if explorer/session restarts or hook thread exits unexpectedly
        if (!suspended) {
            if (!hookThread || WaitForSingleObject(hookThread, 0) == WAIT_OBJECT_0) {
                uninstallMouseHook();
                installMouseHook();
            }
            if (!rawInputActive) {
                installRawInput();
            }
        }
        // 500ms low-frequency safeguard: catch silent boot-time/driver resolution or DPI switches
        // even if a display driver skips broadcasting WM_DISPLAYCHANGE / WM_DPICHANGED.
        refreshDisplayMetrics(!suspended);
        bool fs = autoPauseFullscreen ? isFullscreenOrGameActive() : false;
        if (fs != autoPaused) {
            autoPaused = fs;
            syncActiveState();
        }
    }

    void handleSystemResume() {
        if (selfTest || closing) return;
        lastTickMs = nowMs();
        hasPrevPt = false;
        hasOrigin = false;
        wandInited = false;
        cancelYarnImmediately();
        refreshDisplayMetrics(true);
        if (!suspended) {
            uninstallRawInput();
            installRawInput();
            uninstallMouseHook();
            installMouseHook();
            if (drawn) applyCursor(false, true);
            armNextTimer(lastTickMs);
        }
    }

    void armNextTimer(double now) {
        if (!waitTimer || suspended || closing) return;
        bool alphaFading = (std::fabs(catAlpha - catAlphaTarget) > 1.5);
        int tier = (ctrl && !yarnActive && !isWandSettling() && !alphaFading && (now - lastMoveMs > 350.0)) ? ctrl->motionTier() : 0;
        int monitorCap = std::clamp(monHz, 60, 120);
        // Keep CPU headroom on slower laptops/iGPUs so rendering never saturates a core
        int budgetHz = std::clamp(static_cast<int>(420.0 / std::max(avgRenderMs, 1.0)), 30, monitorCap);
        int activeHz = (fpsCap > 0) ? fpsCap : budgetHz;
        int targetHz = (tier == 2) ? std::min(30, activeHz)
                     : (tier == 1) ? std::min(60, activeHz)
                                   : activeHz;
        lastTargetHz_ = targetHz;
        bool lowPower = (targetHz < activeHz);
        inLowPowerTier.store(lowPower, std::memory_order_relaxed);
        if (!lowPower) wakeSignaled.store(false, std::memory_order_relaxed);
        LARGE_INTEGER due{};
        due.QuadPart = -static_cast<LONGLONG>(10000000.0 / targetHz);
        SetWaitableTimer(waitTimer, &due, 0, nullptr, nullptr, FALSE);
    }
};

// Dedicated lightweight WH_MOUSE_LL thread: never shares the render thread, so mouse input never stutters.
struct HookThreadInit {
    App* app = nullptr;
    HANDLE readyEvent = nullptr;
    bool ok = false;
};

LRESULT CALLBACK mouseHookProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code >= 0 && g_app && g_app->hookActive.load(std::memory_order_acquire)) {
        if (wParam == WM_MOUSEMOVE) {
            if (g_app->inLowPowerTier.load(std::memory_order_relaxed)) {
                if (!g_app->wakeSignaled.exchange(true, std::memory_order_acq_rel)) {
                    PostMessageW(g_app->msgHwnd, WM_APP_WAKE, 0, 0);
                }
            }
        } else {
            const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
            int delta = static_cast<short>(HIWORD(ms->mouseData));
            g_app->mouseRing.push({static_cast<UINT>(wParam), ms->pt, delta});
            PostMessageW(g_app->msgHwnd, WM_APP_MOUSE, 0, 0);
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

DWORD WINAPI mouseHookThreadProc(LPVOID param) {
    auto* init = static_cast<HookThreadInit*>(param);
    App* app = init->app;
    HANDLE readyEv = init->readyEvent;

    // Ensure message queue exists before signaling ready
    MSG msg{};
    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    HHOOK hk = SetWindowsHookExW(WH_MOUSE_LL, mouseHookProc, app->hInst, 0);
    init->ok = (hk != nullptr);
    SetEvent(readyEv);
    if (!hk) return 1;

    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        // Message pump only services WH_MOUSE_LL and WM_QUIT
    }
    UnhookWindowsHookEx(hk);
    return 0;
}

bool App::installMouseHook() {
    if (hookThread) return true;
    HANDLE readyEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!readyEv) return false;

    HookThreadInit init{this, readyEv, false};
    hookActive.store(true, std::memory_order_release);
    hookThread = CreateThread(nullptr, 0, mouseHookThreadProc, &init, 0, &hookThreadId);
    if (!hookThread) {
        hookActive.store(false, std::memory_order_release);
        CloseHandle(readyEv);
        return false;
    }
    DWORD waitRes = WaitForSingleObject(readyEv, 3000);
    CloseHandle(readyEv);
    if (waitRes != WAIT_OBJECT_0 || !init.ok) {
        uninstallMouseHook();
        return false;
    }
    return true;
}

void App::uninstallMouseHook() {
    hookActive.store(false, std::memory_order_release);
    if (hookThread) {
        if (hookThreadId != 0) {
            PostThreadMessageW(hookThreadId, WM_QUIT, 0, 0);
        }
        WaitForSingleObject(hookThread, 2000);
        CloseHandle(hookThread);
        hookThread = nullptr;
        hookThreadId = 0;
    }
}

DWORD WINAPI guardWatcherProc(LPVOID param) {
    auto* app = static_cast<App*>(param);
    if (app && app->guardProc) {
        WaitForSingleObject(app->guardProc, INFINITE);
        if (!app->closing && app->msgHwnd) {
            PostMessageW(app->msgHwnd, WM_APP_GUARD_DEAD, 0, 0);
        }
    }
    return 0;
}

LRESULT CALLBACK spriteWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (g_app && (msg == WM_DISPLAYCHANGE || msg == kMsgDpiChanged)) {
        g_app->refreshDisplayMetrics(true);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK msgWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_app && msg == g_app->taskbarCreatedMsg && msg != 0) {
        g_app->addTrayIcon();
        g_app->refreshDisplayMetrics(true);
        return 0;
    }
    switch (msg) {
        case WM_DISPLAYCHANGE:
        case kMsgDpiChanged:
            if (g_app) g_app->refreshDisplayMetrics(true);
            return 0;
        case WM_SETTINGCHANGE:
            if (g_app && (wp == SPI_SETWORKAREA || wp == 0)) {
                g_app->refreshDisplayMetrics(true);
            }
            return 0;
        case WM_APP_TRAY:
            if (g_app) {
                UINT trayMsg = LOWORD(lp);
                if (trayMsg == WM_LBUTTONDBLCLK) g_app->togglePause();
                else if (trayMsg == WM_LBUTTONUP || trayMsg == NIN_SELECT) g_app->showTrayMenu();
                else if (trayMsg == WM_RBUTTONUP || trayMsg == WM_CONTEXTMENU) g_app->showNativeContextMenu();
            }
            return 0;
        case WM_CLIPBOARDUPDATE:
            if (g_app && !g_app->suspended && !g_app->closing && g_app->funAnimations && g_app->ctrl) {
                g_app->ctrl->onClipboardCopy(nowMs());
                if (g_app->inLowPowerTier.load(std::memory_order_relaxed)) {
                    g_app->inLowPowerTier.store(false, std::memory_order_relaxed);
                    g_app->wakeSignaled.store(false, std::memory_order_relaxed);
                    g_app->armNextTimer(nowMs());
                }
            }
            return 0;
        case WM_INPUT:
            if (g_app) g_app->handleRawInput(reinterpret_cast<HRAWINPUT>(lp), nowMs());
            break; // DefWindowProcW performs required WM_INPUT cleanup
        case WM_APP_MOUSE:
            if (g_app) g_app->handleMouseEvents(nowMs());
            return 0;
        case WM_APP_WAKE:
            if (g_app && !g_app->suspended && !g_app->closing) {
                g_app->inLowPowerTier.store(false, std::memory_order_relaxed);
                g_app->wakeSignaled.store(false, std::memory_order_relaxed);
                double now = nowMs();
                POINT pt{};
                GetCursorPos(&pt);
                g_app->pollPointer(pt, now);
                g_app->renderFrame(now);
                g_app->armNextTimer(now);
            }
            return 0;
        case WM_APP_GUARD_DEAD:
            if (g_app && !g_app->closing) {
                g_app->restoreCursor();
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_APP_SHOW_PANEL:
            if (g_app && !g_app->closing) g_app->showTrayMenu();
            return 0;
        case WM_POWERBROADCAST:
            if (g_app && !g_app->closing) {
                if (wp == PBT_APMSUSPEND) {
                    g_app->hasOrigin = false;
                    g_app->cancelYarnImmediately();
                } else if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
                    g_app->handleSystemResume();
                }
            }
            return TRUE;
        case WM_TIMER:
            if (g_app && wp == IDT_FULLSCREEN_CHECK) {
                g_app->checkFullscreen();
            }
            return 0;
        case WM_COMMAND:
            if (g_app) {
                g_app->handleCommand(LOWORD(wp));
            }
            return 0;
        case WM_QUERYENDSESSION:
        case WM_ENDSESSION:
            if (g_app) g_app->restoreCursor();
            return TRUE;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int runGuard(DWORD parentPid) {
    std::wstring evName = activeEventName(parentPid);
    std::wstring readyName = evName + L".Ready";
    std::wstring stopName  = evName + L".Stop";
    HANDLE hActive = OpenEventW(SYNCHRONIZE, FALSE, evName.c_str());
    HANDLE hParent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);
    HANDLE hReady  = OpenEventW(EVENT_MODIFY_STATE, FALSE, readyName.c_str());
    HANDLE hStop   = OpenEventW(SYNCHRONIZE, FALSE, stopName.c_str());
    if (!hActive || !hParent || !hReady) {
        if (hStop) CloseHandle(hStop);
        if (hActive) CloseHandle(hActive);
        if (hParent) CloseHandle(hParent);
        if (hReady) CloseHandle(hReady);
        return 1;
    }
    SetEvent(hReady);
    CloseHandle(hReady);

    // Aggressively trim working set while idle waiting (~0.5 MB RAM!)
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    bool parentDied = false;
    if (hStop) {
        HANDLE waits[2] = {hParent, hStop};
        DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        parentDied = (w == WAIT_OBJECT_0);
    } else {
        parentDied = (WaitForSingleObject(hParent, INFINITE) == WAIT_OBJECT_0);
    }
    if (parentDied && WaitForSingleObject(hActive, 0) == WAIT_OBJECT_0) {
        cat::LaserCursor::restore();
    }
    if (hStop) CloseHandle(hStop);
    CloseHandle(hActive);
    CloseHandle(hParent);
    return 0;
}

int runRenderSamples(const std::wstring& outDir) {
    CreateDirectoryW(outDir.c_str(), nullptr);
    cat::CatRig rig;
    const auto& clips = cat::CatClips::instance();
    cat::Canvas2D canvas;
    constexpr int W = 450, H = 450;
    constexpr double DPI = 1.5;
    canvas.resize(W, H, nullptr);

    struct Sample {
        const wchar_t* filename;
        cat::CatCoat coat;
        cat::ClipId clip;
        double t;
        double yaw;
        bool withYarn;
    };
    const Sample samples[] = {
        {L"01_black_idle.png",    cat::CatCoat::Black,  cat::ClipId::Idle,     0.0,  -45 * cat::DEG, false},
        {L"02_black_run.png",     cat::CatCoat::Black,  cat::ClipId::Run,      0.25, -45 * cat::DEG, false},
        {L"03_black_paw.png",     cat::CatCoat::Black,  cat::ClipId::PawLeft,  0.42, -45 * cat::DEG, false},
        {L"04_black_sleep.png",   cat::CatCoat::Black,  cat::ClipId::Sleep,    0.35, -45 * cat::DEG, false},
        {L"05_black_spin.png",    cat::CatCoat::Black,  cat::ClipId::SpinFall, 0.70, -45 * cat::DEG, false},
        {L"06_black_purr.png",    cat::CatCoat::Black,  cat::ClipId::Purr360,  0.45, -45 * cat::DEG, false},
        {L"07_black_meow.png",    cat::CatCoat::Black,  cat::ClipId::Meow,     0.35, -30 * cat::DEG, false},
        {L"08_orange_idle.png",   cat::CatCoat::Orange, cat::ClipId::Idle,     0.15, -45 * cat::DEG, false},
        {L"09_orange_yarn.png",   cat::CatCoat::Orange, cat::ClipId::Stretch,  0.25, -45 * cat::DEG, true},
        {L"10_calico_frontL.png", cat::CatCoat::Calico, cat::ClipId::Idle,     0.0,  -45 * cat::DEG, false},
        {L"11_calico_frontR.png", cat::CatCoat::Calico, cat::ClipId::Idle,     0.15,  45 * cat::DEG, false},
        {L"12_calico_back.png",   cat::CatCoat::Calico, cat::ClipId::Walk,     0.30, 145 * cat::DEG, false},
        {L"13_calico_sleep.png",  cat::CatCoat::Calico, cat::ClipId::Sleep,    0.35, -45 * cat::DEG, false},
        {L"14_calico_meow.png",   cat::CatCoat::Calico, cat::ClipId::Meow,     0.35, -20 * cat::DEG, false},
        {L"15_calico_yarn.png",   cat::CatCoat::Calico, cat::ClipId::Stretch,  0.25, -45 * cat::DEG, true},
        {L"16_jianzhou_front.png", cat::CatCoat::Jianzhou, cat::ClipId::Idle,     0.0,              0.0, false},
        {L"17_jianzhou_walk.png",  cat::CatCoat::Jianzhou, cat::ClipId::Walk,     0.30,  54 * cat::DEG, false},
        {L"18_jianzhou_back.png",  cat::CatCoat::Jianzhou, cat::ClipId::Idle,     0.40, 158 * cat::DEG, false},
        {L"19_jianzhou_sleep.png", cat::CatCoat::Jianzhou, cat::ClipId::Sleep,    0.40, -22 * cat::DEG, false},
        {L"20_jianzhou_meow.png",  cat::CatCoat::Jianzhou, cat::ClipId::Meow,     0.35, -20 * cat::DEG, false},
        {L"21_jianzhou_yarn.png",  cat::CatCoat::Jianzhou, cat::ClipId::Stretch,  0.25, -45 * cat::DEG, true},
        {L"22_pounce_wiggle.png",  cat::CatCoat::Calico,   cat::ClipId::PounceWiggle, 0.35, -45 * cat::DEG, false},
        {L"23_big_stretch.png",    cat::CatCoat::Calico,   cat::ClipId::BigStretch,   0.32, -45 * cat::DEG, false},
        {L"24_head_shake.png",     cat::CatCoat::Jianzhou, cat::ClipId::HeadShake,    0.35, -35 * cat::DEG, false},
        {L"25_groom_paw.png",      cat::CatCoat::Jianzhou, cat::ClipId::GroomPaw,     0.45, -30 * cat::DEG, false},
        {L"26_tail_chase.png",     cat::CatCoat::Orange,   cat::ClipId::TailChase,    0.40, -45 * cat::DEG, false},
        {L"28_calico_sleep_a.png",   cat::CatCoat::Calico,   cat::ClipId::Sleep,      0.05, -62 * cat::DEG, false},
        {L"29_calico_sleep_b.png",   cat::CatCoat::Calico,   cat::ClipId::Sleep,      0.55, -32 * cat::DEG, false},
        {L"30_calico_sleep_c.png",   cat::CatCoat::Calico,   cat::ClipId::Sleep,      0.80, -75 * cat::DEG, false},
        {L"31_jianzhou_sleep_a.png", cat::CatCoat::Jianzhou, cat::ClipId::Sleep,      0.10, -52 * cat::DEG, false},
        {L"32_jianzhou_sleep_b.png", cat::CatCoat::Jianzhou, cat::ClipId::Sleep,      0.55, -72 * cat::DEG, false},
        {L"33_jianzhou_walk_side.png", cat::CatCoat::Jianzhou, cat::ClipId::Walk,     0.25, -85 * cat::DEG, false},
        {L"34_spin_ccw_mid.png",       cat::CatCoat::Calico,   cat::ClipId::SpinFall, 0.22, -45 * cat::DEG, false},
        {L"35_spin_cw_mid.png",        cat::CatCoat::Calico,   cat::ClipId::SpinFall, 0.22,  45 * cat::DEG, false},
        {L"maodie_01_front_idle.png",  cat::CatCoat::Maodie,   cat::ClipId::Idle,     0.0,   0.0,           false},
        {L"maodie_02_3q_idle.png",     cat::CatCoat::Maodie,   cat::ClipId::Idle,     0.0,  -38 * cat::DEG, false},
        {L"maodie_03_sit_front.png",   cat::CatCoat::Maodie,   cat::ClipId::Sit,      0.5,   0.0,           false},
        {L"maodie_04_walk_3q.png",     cat::CatCoat::Maodie,   cat::ClipId::Walk,     0.25, -45 * cat::DEG, false},
        {L"maodie_05_side_walk.png",   cat::CatCoat::Maodie,   cat::ClipId::Walk,     0.25, -82 * cat::DEG, false},
        {L"maodie_06_hiss.png",        cat::CatCoat::Maodie,   cat::ClipId::Meow,     0.38,   0.0,           false},
        {L"maodie_07_look_left.png",   cat::CatCoat::Maodie,   cat::ClipId::Idle,     0.0,    0.0,           false},
        {L"maodie_08_look_right.png",  cat::CatCoat::Maodie,   cat::ClipId::Idle,     0.0,    0.0,           false},
        {L"maodie_09_catch_reach.png", cat::CatCoat::Maodie,   cat::ClipId::Idle,     0.0,  -30 * cat::DEG,  false},
        {L"maodie_10_catch_pounce.png",cat::CatCoat::Maodie,   cat::ClipId::PawBoth,  0.42, -25 * cat::DEG,  false},
        {L"maodie_11_roll.png",        cat::CatCoat::Maodie,   cat::ClipId::Roll,     0.42, -45 * cat::DEG,  false},
        {L"maodie_12_sleep.png",       cat::CatCoat::Maodie,   cat::ClipId::Sleep,    0.35, -45 * cat::DEG,  false},
        {L"maodie_13_yarn.png",        cat::CatCoat::Maodie,   cat::ClipId::Stretch,  0.25, -45 * cat::DEG,  true},
        {L"maodie_14_hiss_3q.png",     cat::CatCoat::Maodie,   cat::ClipId::Meow,     0.38, -52 * cat::DEG,  false},
    };

    for (const auto& s : samples) {
        if (wcsncmp(s.filename, L"maodie_", 7) != 0) continue;
        double sDir = (wcscmp(s.filename, L"35_spin_cw_mid.png") == 0) ? -1.0 : 1.0;
        cat::CatPose pose = clips.eval(s.clip, s.t, s.yaw, sDir);
        pose.root.yaw += s.yaw;
        if (wcscmp(s.filename, L"maodie_06_hiss.png") == 0 ||
            wcscmp(s.filename, L"maodie_14_hiss_3q.png") == 0) {
            // Showcase screen-facing arched-back hiss + double-paw slam + bottle-brush tail + "哈!!" bubble
            pose.root.squash *= 1.10;
            pose.pelvis.y += 13.5;
            pose.pelvis.z +=  7.5;
            pose.chest.y  +=  7.5;
            pose.chest.z  += -1.0;
            pose.head.y   += -5.5;
            pose.head.z   +=  5.5;
            pose.head.pitch -= 18.0 * cat::DEG;
            pose.legFL.x  +=  4.5; pose.legFR.x -=  4.5;
            pose.legFL.z  += 15.0; pose.legFR.z += 15.0;
            pose.legBL.x  +=  3.5; pose.legBR.x -=  3.5;
            pose.legBL.z  +=  5.5; pose.legBR.z +=  5.5;
            pose.earL.pitch += 60.0 * cat::DEG; pose.earR.pitch += 60.0 * cat::DEG;
            pose.earL.splay += 68.0 * cat::DEG; pose.earR.splay += 68.0 * cat::DEG;
            pose.tail.lift   = 96.0 * cat::DEG;
            pose.tail.curlUp = -18.0 * cat::DEG;
            pose.mouth.open = 1.08;
            pose.fx.meow = 1.0;
            pose.fx.loud = 1.0;
            pose.fx.impactL = 0.85;
            pose.fx.impactR = 0.85;
        } else if (wcscmp(s.filename, L"maodie_07_look_left.png") == 0) {
            pose.eyes.lookX = -1.0;
            pose.eyes.lookY = -0.15;
            pose.head.yaw = -0.18;
        } else if (wcscmp(s.filename, L"maodie_08_look_right.png") == 0) {
            pose.eyes.lookX = 1.0;
            pose.eyes.lookY = -0.15;
            pose.head.yaw = 0.18;
        } else if (wcscmp(s.filename, L"maodie_09_catch_reach.png") == 0) {
            // Stalking low lean + left paw reaching right onto the red dot cursor
            pose.chest.y -= 2.8;
            pose.chest.z += 2.6;
            pose.head.y  -= 2.0;
            pose.head.z  += 3.6;
            pose.head.pitch += 10.0 * cat::DEG;
            pose.head.yaw = -0.12;
            pose.eyes.lookX = -0.65;
            pose.eyes.lookY = -0.55;
            pose.legFL.x = 7.5;
            pose.legFL.z = 36.0;
            pose.legFL.y = 4.5;
            pose.legFL.curl = 0.35;
        } else if (wcscmp(s.filename, L"maodie_10_catch_pounce.png") == 0) {
            pose.eyes.lookY = -0.65;
            pose.head.pitch += 12.0 * cat::DEG;
        }
        canvas.resetState();
        canvas.clear();
        canvas.save();
        canvas.scale(DPI, DPI);

        cat::CatRig::DrawOpts opts;
        opts.x = 150.0;
        opts.y = 190.0;
        opts.scale = 1.0;
        opts.coat = s.coat;
        opts.hasView = true;
        opts.view[0] = 0; opts.view[1] = 0; opts.view[2] = 300; opts.view[3] = 300;
        if (wcscmp(s.filename, L"10_calico_frontL.png") == 0) {
            // Also emit a dedicated clipboard-note sample right alongside the standard samples
            cat::CatRig::DrawOpts noteOpts = opts;
            noteOpts.clipNoteAlpha = 1.0;
            noteOpts.clipNoteToss = 0.0;
            rig.draw(canvas, pose, noteOpts);
            canvas.restore();
            savePremulBgraAsPng(outDir + L"\\27_clip_note.png", canvas.pixels(), W, H, true);
            canvas.resetState();
            canvas.clear();
            canvas.save();
            canvas.scale(DPI, DPI);
        }
        rig.draw(canvas, pose, opts);

        if (wcscmp(s.filename, L"maodie_09_catch_reach.png") == 0 ||
            wcscmp(s.filename, L"maodie_10_catch_pounce.png") == 0) {
            // Render the red laser dot right under the cat's reaching paws for visual inspection
            cat::LaserCursor::drawLaserDot(canvas, 150.0 - 34.0, 190.0 - 16.0, 1.35);
        }

        if (s.withYarn) {
            cat::YarnBall yb;
            yb.beginAt(120.0, 200.0, 300.0, 300.0, 1.0);
            yb.carry(110.0, yb.z + 5.0, 0.016);
            yb.step(0.016, true);
            yb.draw(canvas);
        }
        canvas.restore();
        savePremulBgraAsPng(outDir + L"\\" + s.filename, canvas.pixels(), W, H, true);
    }

    // Export high-contrast transparent Maodie head render for crisp multi-size taskbar tray icon
    {
        cat::CatPose iconPose = clips.eval(cat::ClipId::Idle, 0.0, 0.0, 1.0);
        iconPose.root.yaw = 0.0;
        iconPose.head.pitch = 0.0;
        iconPose.head.roll = 0.0;
        iconPose.head.yaw = 0.0;
        canvas.resetState();
        canvas.clear();
        canvas.save();
        canvas.scale(DPI, DPI);
        cat::CatRig::DrawOpts iopts;
        iopts.x = 150.0;
        iopts.y = 215.0;
        iopts.scale = 2.35;
        iopts.coat = cat::CatCoat::Maodie;
        iopts.shadow = false;
        iopts.fx = false;
        rig.draw(canvas, iconPose, iopts);
        canvas.restore();
        savePremulBgraAsPng(outDir + L"\\maodie_icon_src.png", canvas.pixels(), W, H, false);
    }
    return 0;
}

int runRenderCursors(const std::wstring& outPath) {
    // 3x3 directional bend matrix (Left/Center/Right x Up/Center/Down) inside 32x32 logical box (4x zoom = 128x128 cell)
    constexpr int CELL = 128;
    constexpr int W = CELL * 3, H = CELL * 3;
    cat::Canvas2D c;
    c.resize(W, H, nullptr);
    c.clear();

    const double bVals[3] = {-1.0, 0.0, 1.0};
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 3; ++col) {
            double x0 = col * CELL, y0 = row * CELL;
            bool dark = ((row + col) & 1) == 1;
            c.setFillStyle(dark ? cat::RGBA::fromHex(0x2B2D30) : cat::RGBA::fromHex(0xF3F4F6));
            c.beginPath();
            c.moveTo(x0, y0); c.lineTo(x0 + CELL, y0); c.lineTo(x0 + CELL, y0 + CELL); c.lineTo(x0, y0 + CELL);
            c.closePath(); c.fill();

            // Subtle crosshair at the fixed click hotspot so we can visually confirm 0-px hotspot drift!
            double sc = 4.0;
            double hx = x0 + cat::LaserCursor::HOT_X * sc;
            double hy = y0 + cat::LaserCursor::HOT_Y * sc;
            c.setStrokeStyle(dark ? cat::RGBA{220, 225, 235, 110} : cat::RGBA{70, 75, 85, 110});
            c.setLineWidth(1.5);
            c.beginPath();
            c.moveTo(hx - 8, hy - 8); c.lineTo(hx + 8, hy + 8);
            c.moveTo(hx + 8, hy - 8); c.lineTo(hx - 8, hy + 8);
            c.stroke();

            cat::LaserCursor::drawCatnipWand(c, x0, y0, sc, bVals[col], bVals[row]);
        }
    }

    // Verify 48x48 bounding box at neutral AND extreme bend states (confirm zero clipping inside 48x48!)
    std::ofstream f(getExeDir() + L"\\build\\wand_bbox.txt", std::ios::trunc);
    for (double by : {-1.0, 0.0, 1.0}) {
        for (double bx : {-1.0, 0.0, 1.0}) {
            cat::Canvas2D c48;
            c48.resize(48, 48, nullptr);
            c48.clear();
            cat::LaserCursor::drawCatnipWand(c48, 0.0, 0.0, 48.0 / 32.0, bx, by);
            int minX = 48, minY = 48, maxX = -1, maxY = -1;
            for (int y = 0; y < 48; ++y) {
                for (int x = 0; x < 48; ++x) {
                    if ((c48.pixels()[y * 48 + x] >> 24) > 20) {
                        minX = std::min(minX, x); minY = std::min(minY, y);
                        maxX = std::max(maxX, x); maxY = std::max(maxY, y);
                    }
                }
            }
            bool clipped = (minX == 0 || minY == 0 || maxX == 47 || maxY == 47);
            f << "b=(" << bx << "," << by << ") bbox=(" << minX << "," << minY << ")..(" << maxX << "," << maxY
              << ") W=" << (maxX - minX + 1) << " H=" << (maxY - minY + 1)
              << (clipped ? " CLIPPED!" : " ok") << "\n";
        }
    }
    // Also render extra cursor sheet (LaserDot + 5 green resize arrows + 5 red resize arrows) alongside outPath
    {
        constexpr int COLS = 6, ROWS = 2;
        cat::Canvas2D ex;
        ex.resize(CELL * COLS, CELL * ROWS, nullptr);
        ex.clear();
        for (int row = 0; row < ROWS; ++row) {
            for (int col = 0; col < COLS; ++col) {
                double x0 = col * CELL, y0 = row * CELL;
                bool dark = ((row + col) & 1) == 1;
                ex.setFillStyle(dark ? cat::RGBA::fromHex(0x2B2D30) : cat::RGBA::fromHex(0xF3F4F6));
                ex.beginPath();
                ex.moveTo(x0, y0); ex.lineTo(x0 + CELL, y0); ex.lineTo(x0 + CELL, y0 + CELL); ex.lineTo(x0, y0 + CELL);
                ex.closePath(); ex.fill();
                double sc = 4.0;
                if (col == 0) {
                    if (row == 0) cat::LaserCursor::drawCatnipWand(ex, x0, y0, sc, 0.0, 0.0);
                    else cat::LaserCursor::drawLaserDot(ex, x0, y0, sc);
                } else {
                    cat::LaserCursor::drawResizeArrow(ex, x0, y0, sc, col - 1, row == 1);
                }
            }
        }
        savePremulBgraAsPng(getExeDir() + L"\\build\\cursors_extra.png", ex.pixels(), CELL * COLS, CELL * ROWS, false);
    }
    return savePremulBgraAsPng(outPath, c.pixels(), W, H, false) ? 0 : 1;
}

int runRenderMenu(const std::wstring& outDir) {
    CreateDirectoryW(outDir.c_str(), nullptr);
    cat::LiquidGlassMenu menu;
    cat::LiquidGlassMenu::State st;
    st.coat = 2;        // Calico
    st.sizeVal = 78;    // Medium
    st.cursorStyle = 0; // CatnipWand
    st.yarnMode = 1;    // HideOnFileDrag
    st.fpsCap = 0;      // Auto
    st.langMode = 0;    // Auto
    st.isEnglish = false;
    st.autoPauseFs = true;
    st.funAnims = true;
    st.textFade = true;
    st.hideCapture = false;
    st.autoStart = true;

    std::vector<uint32_t> px;
    int w = 0, h = 0;
    bool ok = true;
    if (!menu.renderPreview(st, App::makeTrayCmdIds(), 1.5, true, px, w, h) ||
        !savePremulBgraAsPng(outDir + L"\\menu_dark_zh.png", px.data(), w, h, false)) {
        ok = false;
    }
    st.coat = 3; // Jianzhou on Light ZH preview
    st.sizeVal = 116;
    if (!menu.renderPreview(st, App::makeTrayCmdIds(), 1.5, false, px, w, h) ||
        !savePremulBgraAsPng(outDir + L"\\menu_light_zh.png", px.data(), w, h, false)) {
        ok = false;
    }
    st.coat = 3; // Jianzhou on Dark EN preview (tests longest English coat name!)
    st.sizeVal = 78;
    st.langMode = 2;
    st.isEnglish = true;
    if (!menu.renderPreview(st, App::makeTrayCmdIds(), 1.5, true, px, w, h) ||
        !savePremulBgraAsPng(outDir + L"\\menu_dark_en.png", px.data(), w, h, false)) {
        ok = false;
    }
    st.coat = 1; // Orange on Light EN preview
    st.sizeVal = 116;
    if (!menu.renderPreview(st, App::makeTrayCmdIds(), 1.5, false, px, w, h) ||
        !savePremulBgraAsPng(outDir + L"\\menu_light_en.png", px.data(), w, h, false)) {
        ok = false;
    }
    return ok ? 0 : 1;
}

int runSelfTest(HINSTANCE hInst) {
    App app;
    app.hInst = hInst;
    app.selfTest = true;

    WNDCLASSW sc{};
    sc.lpfnWndProc = spriteWndProc;
    sc.hInstance = hInst;
    sc.lpszClassName = L"CatCursorSpriteTest";
    RegisterClassW(&sc);

    if (!app.catWin.create(hInst, sc.lpszClassName) || !app.yarnWin.create(hInst, sc.lpszClassName)) {
        return 1;
    }

    POINT center{GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2};
    app.updateMonitorFor(center);
    double t = nowMs();

    auto stepAt = [&](POINT p, const char* act, int dx = 0, int dy = 0) {
        app.updateMonitorFor(p);
        double dipX = (p.x - app.monRect.left) / app.dpiScale;
        double dipY = (p.y - app.monRect.top) / app.dpiScale;
        app.ensureController(dipX, dipY, t);
        app.ctrl->pointerMove(dipX, dipY, t);
        if (std::strcmp(act, "left") == 0) app.ctrl->press(cat::PawSide::Left, dipX, dipY, t);
        else if (std::strcmp(act, "right") == 0) app.ctrl->press(cat::PawSide::Right, dipX, dipY, t);
        else if (std::strcmp(act, "both") == 0) app.ctrl->press(cat::PawSide::Both, dipX, dipY, t);
        else if (std::strcmp(act, "scroll") == 0) app.ctrl->scroll(dx, dy, t);
        else if (std::strcmp(act, "drag") == 0) app.beginYarn(dipX, dipY);
        else if (std::strcmp(act, "drop") == 0) app.releaseYarn(t);
        else if (std::strcmp(act, "meow") == 0) app.ctrl->meow(1.0);

        for (int f = 0; f < 10; ++f) {
            t += 16.0;
            app.renderFrame(t);
        }
    };

    POINT p = center;
    const char* actions[] = {"", "left", "right", "both", "scroll", "drag", "", "drop", "meow"};
    for (const char* act : actions) {
        p.x += 12; p.y += 6;
        stepAt(p, act, 0, 120);
        if (std::strcmp(act, "drag") == 0 && !(app.yarnHeld && app.yarnActive)) return 2;
    }
    // Exercise the other coats, including Jianzhou's sleeping expression.
    app.coat = cat::CatCoat::Orange;
    stepAt(p, "");
    app.coat = cat::CatCoat::Calico;
    stepAt(p, "");
    app.coat = cat::CatCoat::Jianzhou;
    stepAt(p, "");

    // Also verify full calm/groom/lieDown/sleep progression reaches motionTier() == 2 (30Hz low-power)
    for (int f = 0; f < 400; ++f) {
        t += 20.0;
        app.renderFrame(t);
    }
    int sleepTier = app.ctrl ? app.ctrl->motionTier() : -1;

    // Verify visible alpha pixels in layered cat buffer
    int visible = 0;
    const uint32_t* px = app.catWin.bits();
    int total = app.catWin.width() * app.catWin.height();
    for (int i = 0; i < total; ++i) {
        if ((px[i] >> 24) > 0) ++visible;
    }
    LONG_PTR ex = GetWindowLongPtrW(app.catWin.hwnd(), GWL_EXSTYLE);
    bool clickThrough = ((ex & (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) ==
                         (WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE));

    // Verify 2D bend cursor template bank builds cleanly with zero handle leaks (without touching user's desktop cursor)
    DWORD gdiBefore = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD usrBefore = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    {
        cat::Canvas2D c48;
        c48.resize(48, 48, nullptr);
        for (int qy = -cat::LaserCursor::QY_HALF; qy <= cat::LaserCursor::QY_HALF; ++qy) {
            for (int qx = -cat::LaserCursor::QX_HALF; qx <= cat::LaserCursor::QX_HALF; ++qx) {
                c48.clear();
                cat::LaserCursor::drawCatnipWand(c48, 0.0, 0.0, 48.0 / 32.0,
                    static_cast<double>(qx) / cat::LaserCursor::QX_HALF,
                    static_cast<double>(qy) / cat::LaserCursor::QY_HALF);
            }
        }
    }
    DWORD gdiAfter = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    DWORD usrAfter = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);

    // Verify fullscreen detection (borderless fullscreen -> true, normal window & sprite window -> false)
    bool fsTestOk = !isWindowFullscreen(app.catWin.hwnd());
    {
        WNDCLASSW fc{};
        fc.lpfnWndProc = DefWindowProcW;
        fc.hInstance = hInst;
        fc.lpszClassName = L"CatCursorFsTestWnd";
        RegisterClassW(&fc);
        const RECT& m = app.monRect;
        HWND hSmall = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, fc.lpszClassName, L"",
            WS_OVERLAPPEDWINDOW, m.left + 100, m.top + 100, 400, 300, nullptr, nullptr, hInst, nullptr);
        if (hSmall) {
            ShowWindow(hSmall, SW_SHOWNOACTIVATE);
            if (isWindowFullscreen(hSmall)) fsTestOk = false;
            DestroyWindow(hSmall);
        }
        HWND hFull = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED, fc.lpszClassName, L"",
            WS_POPUP, m.left, m.top, m.right - m.left, m.bottom - m.top, nullptr, nullptr, hInst, nullptr);
        if (hFull) {
            SetLayeredWindowAttributes(hFull, 0, 0, LWA_ALPHA); // invisible during self-test so user sees no flash!
            ShowWindow(hFull, SW_SHOWNOACTIVATE);
            if (!isWindowFullscreen(hFull)) fsTestOk = false;
            DestroyWindow(hFull);
        }
    }

    // Verify sharp 180-deg turn & large flick has ZERO single-frame teleport and catches up smoothly
    bool noTeleportOk = true;
    double maxStepDip = 0.0;
    {
        cat::CatController tc(600.0, 400.0, 0.78, false);
        tc.setBounds(2560.0, 1440.0);
        double st = 1000.0;
        // Move right steadily first
        for (int i = 0; i < 15; ++i) {
            st += 16.0;
            tc.pointerMove(600.0 + i * 16.0, 400.0, st);
            tc.update(0.016, st);
        }
        // Sudden 180-degree reversal & large flick 520 DIP to the left
        auto prevOut = tc.update(0.016, st + 16.0);
        st += 16.0;
        tc.pointerMove(320.0, 400.0, st);
        for (int i = 0; i < 45; ++i) {
            st += 16.0;
            auto cur = tc.update(0.016, st);
            double stepD = std::hypot(cur.x - prevOut.x, cur.y - prevOut.y);
            maxStepDip = std::max(maxStepDip, stepD);
            prevOut = cur;
        }
        // Must never teleport (> 60 DIP in one 16ms frame) and must smoothly catch up close to pointer
        if (maxStepDip > 60.0 || prevOut.away > 25.0) noTeleportOk = false;
    }

    // Verify cross-monitor coordinate remapping preserves exact physical desktop coordinates (zero monitor-switch jump)
    bool remapOk = true;
    {
        cat::CatController mc(2500.0, 500.0, 0.78, false);
        mc.setBounds(2560.0, 1440.0);
        auto before = mc.update(0.016, 100.0);
        double oldPhysX = 0.0 + before.x * 1.5;
        double oldPhysY = 0.0 + before.y * 1.5;
        mc.remapMonitor(0.0, 0.0, 1.5, 3840.0, 0.0, 1.0, 1920.0, 1080.0);
        auto after = mc.update(0.0002, 100.2);
        double newPhysX = 3840.0 + after.x * 1.0;
        double newPhysY = 0.0 + after.y * 1.0;
        if (std::hypot(newPhysX - oldPhysX, newPhysY - oldPhysY) > 1.0) remapOk = false;
    }

    // Verify YarnMode suppression + Stretch front-paw push animation for both HideOnFileDrag & Disabled (Issues #5, #6)
    bool yarnModeOk = true;
    {
        if (app.yarnMode != YarnMode::HideOnFileDrag) yarnModeOk = false; // default must be HideOnFileDrag

        auto verifyPushOnly = [&](bool simActiveDrag) {
            if (!app.shouldSuppressYarnDrag(simActiveDrag)) { yarnModeOk = false; return; }
            app.beginFilePush();
            t += 16.0;
            app.renderFrame(t);
            if (app.yarnActive || !app.fileDragging || !app.filePushGrabbed) yarnModeOk = false;
            if (std::strcmp(app.ctrl->update(0.016, t + 16.0).state, "stretch") != 0) yarnModeOk = false;
            app.releaseBallFromInput(center, t + 32.0);
            if (app.fileDragging) yarnModeOk = false;
        };

        // 1) Disabled mode: any drag (sliders/windows/files) suppresses yarn and plays Stretch push pose
        app.yarnMode = YarnMode::Disabled;
        verifyPushOnly(false);

        // 2) HideOnFileDrag mode: real file drag suppresses yarn & plays Stretch; blank desktop drag does NOT suppress yarn!
        app.yarnMode = YarnMode::HideOnFileDrag;
        if (app.shouldSuppressYarnDrag(false)) yarnModeOk = false;
        verifyPushOnly(true);

        // 3) Always mode: does not suppress yarn even during file drag
        app.yarnMode = YarnMode::Always;
        if (app.shouldSuppressYarnDrag(true)) yarnModeOk = false;
    }

    // Verify 3D depth Z-order between catWin and yarnWin (Issue #4)
    bool yarnZOk = true;
    {
        auto isAbove = [](HWND topW, HWND botW) {
            for (HWND cur = GetWindow(topW, GW_HWNDNEXT); cur; cur = GetWindow(cur, GW_HWNDNEXT)) {
                if (cur == botW) return true;
            }
            return false;
        };
        double baseDipX = (center.x - app.monRect.left) / app.dpiScale;
        double baseDipY = (center.y - app.monRect.top) / app.dpiScale;
        app.beginYarn(baseDipX, baseDipY - 80.0);
        app.yarn.x = baseDipX;
        app.yarn.z = (baseDipY - 80.0) / cat::YarnBall::SE;
        app.yarnHeld = false;
        app.yarnReleasedMs = t + 5000.0;
        t += 16.0;
        app.renderFrame(t);
        if (app.yarnZState != 1 || !isAbove(app.catWin.hwnd(), app.yarnWin.hwnd())) yarnZOk = false;

        // Now place yarn clearly below/in front of cat and verify yarn moves above cat
        app.yarn.z = (baseDipY + 120.0) / cat::YarnBall::SE;
        t += 16.0;
        app.renderFrame(t);
        if (app.yarnZState != 2 || !isAbove(app.yarnWin.hwnd(), app.catWin.hwnd())) yarnZOk = false;
        app.cancelYarnImmediately();
    }

    // Verify capture exclusion (WDA_EXCLUDEFROMCAPTURE toggle on both catWin & yarnWin)
    bool captureHideOk = true;
    {
        app.hideFromCapture = true;
        app.applyCaptureVisibility();
        DWORD affCat = 0, affYarn = 0;
        if (!GetWindowDisplayAffinity(app.catWin.hwnd(), &affCat) || affCat != kWdaExcludeFromCapture) captureHideOk = false;
        if (!GetWindowDisplayAffinity(app.yarnWin.hwnd(), &affYarn) || affYarn != kWdaExcludeFromCapture) captureHideOk = false;
        app.hideFromCapture = false;
        app.applyCaptureVisibility();
        if (!GetWindowDisplayAffinity(app.catWin.hwnd(), &affCat) || affCat != kWdaNone) captureHideOk = false;
        if (!GetWindowDisplayAffinity(app.yarnWin.hwnd(), &affYarn) || affYarn != kWdaNone) captureHideOk = false;
    }

    // Verify preferences file (with BOM) + HKCU registry backup persistence (Issue #3) without touching real user prefs
    bool prefsOk = true;
    {
        constexpr wchar_t kTestReg[] = L"Software\\MaodieCursorSelfTestTmp";
        auto wApp = std::make_unique<App>();
        wApp->coat = cat::CatCoat::Maodie;
        wApp->sizeVal = 116;
        wApp->fpsCap = 60;
        wApp->cursorStyle = cat::CursorStyle::LaserDot;
        wApp->autoPauseFullscreen = false;
        wApp->yarnMode = YarnMode::HideOnFileDrag;
        wApp->hideFromCapture = true;
        wApp->fadeOnTextSelect = false;
        wApp->hissSound = false;
        wApp->langMode = LangMode::En;

        std::wstring tmpPref = getExeDir() + L"\\build\\selftest_prefs.txt";
        CreateDirectoryW((getExeDir() + L"\\build").c_str(), nullptr);
        if (!wApp->savePrefsToFile(tmpPref)) prefsOk = false;
        auto rFile = std::make_unique<App>();
        if (!rFile->loadPrefsFromFile(tmpPref) ||
            rFile->coat != wApp->coat || rFile->sizeVal != wApp->sizeVal || rFile->fpsCap != wApp->fpsCap ||
            rFile->cursorStyle != wApp->cursorStyle || rFile->autoPauseFullscreen != wApp->autoPauseFullscreen ||
            rFile->yarnMode != wApp->yarnMode || rFile->hideFromCapture != wApp->hideFromCapture ||
            rFile->fadeOnTextSelect != wApp->fadeOnTextSelect || rFile->hissSound != wApp->hissSound || rFile->langMode != wApp->langMode) {
            prefsOk = false;
        }
        DeleteFileW(tmpPref.c_str());

        if (!wApp->savePrefsToRegistry(kTestReg)) prefsOk = false;
        auto rReg = std::make_unique<App>();
        if (!rReg->loadPrefsFromRegistry(kTestReg) ||
            rReg->coat != wApp->coat || rReg->sizeVal != wApp->sizeVal || rReg->fpsCap != wApp->fpsCap ||
            rReg->cursorStyle != wApp->cursorStyle || rReg->autoPauseFullscreen != wApp->autoPauseFullscreen ||
            rReg->yarnMode != wApp->yarnMode || rReg->hideFromCapture != wApp->hideFromCapture ||
            rReg->fadeOnTextSelect != wApp->fadeOnTextSelect || rReg->hissSound != wApp->hissSound || rReg->langMode != wApp->langMode) {
            prefsOk = false;
        }
        RegDeleteKeyW(HKEY_CURRENT_USER, kTestReg);
        // Verify language resolution rules: En -> true, Zh -> false, Auto -> !isSystemChinese()
        rReg->langMode = LangMode::En;   if (!rReg->useEnglish()) prefsOk = false;
        rReg->langMode = LangMode::Zh;   if (rReg->useEnglish())  prefsOk = false;
        rReg->langMode = LangMode::Auto; if (rReg->useEnglish() != !isSystemChinese()) prefsOk = false;
    }

    // Verify responsive dizzy triggers (both CW & CCW circle swirls with matching spin direction & tail trail,
    // plus relaxed back-and-forth flick) + resize tug (Issue #8, #12)
    bool dizzyOk = true;
    {
        // 1a) Fast CLOCKWISE circular swirl (ang increasing in screen coords) -> SpinFall rotating CW (yaw decreases, tail trails -X)
        cat::CatController ccCw(500.0, 400.0, 0.78, false);
        ccCw.setBounds(2560.0, 1440.0);
        double ct = 2000.0;
        bool gotSpinCw = false;
        for (int i = 0; i < 42; ++i) {
            ct += 16.0;
            double ang = i * 0.36; // screen CW: (cos, sin) goes right -> down -> left -> up
            ccCw.pointerMove(500.0 + std::cos(ang) * 75.0, 400.0 + std::sin(ang) * 75.0, ct);
            auto out = ccCw.update(0.016, ct);
            if (std::strcmp(out.state, "spinFall") == 0) { gotSpinCw = true; break; }
        }
        // Advance past the 0.05 wind-up into mid-spin (t ~ 0.11 -> 0.19) to verify CW yaw decrease & -X tail trail
        for (int i = 0; i < 24; ++i) { ct += 16.0; ccCw.update(0.016, ct); }
        double yawCwA = ccCw.update(0.016, ct + 16.0).pose.root.yaw;
        ct += 16.0;
        for (int i = 0; i < 18; ++i) { ct += 16.0; ccCw.update(0.016, ct); }
        auto cwMid = ccCw.update(0.016, ct + 16.0);
        if (!gotSpinCw || !(cwMid.pose.root.yaw < yawCwA - 1.2) || !(cwMid.pose.tail.curlSide < -30.0 * cat::DEG)) dizzyOk = false;

        // 1b) Fast COUNTER-CLOCKWISE circular swirl (ang decreasing in screen coords) -> SpinFall rotating CCW (yaw increases, tail trails +X)
        cat::CatController ccCcw(500.0, 400.0, 0.78, false);
        ccCcw.setBounds(2560.0, 1440.0);
        double ct2 = 2000.0;
        bool gotSpinCcw = false;
        for (int i = 0; i < 42; ++i) {
            ct2 += 16.0;
            double ang = -i * 0.36; // screen CCW: right -> up -> left -> down
            ccCcw.pointerMove(500.0 + std::cos(ang) * 75.0, 400.0 + std::sin(ang) * 75.0, ct2);
            auto out = ccCcw.update(0.016, ct2);
            if (std::strcmp(out.state, "spinFall") == 0) { gotSpinCcw = true; break; }
        }
        for (int i = 0; i < 24; ++i) { ct2 += 16.0; ccCcw.update(0.016, ct2); }
        double yawCcwA = ccCcw.update(0.016, ct2 + 16.0).pose.root.yaw;
        ct2 += 16.0;
        for (int i = 0; i < 18; ++i) { ct2 += 16.0; ccCcw.update(0.016, ct2); }
        auto ccwMid = ccCcw.update(0.016, ct2 + 16.0);
        if (!gotSpinCcw || !(ccwMid.pose.root.yaw > yawCcwA + 1.2) || !(ccwMid.pose.tail.curlSide > 30.0 * cat::DEG)) dizzyOk = false;

        // 2) Fast slightly-curved back-and-forth shake (3.5 cycles in 600ms) must trigger SpinFall
        cat::CatController sc2(500.0, 400.0, 0.78, false);
        sc2.setBounds(2560.0, 1440.0);
        double st2 = 2000.0;
        bool gotSpinShake = false;
        for (int i = 0; i < 40; ++i) {
            st2 += 16.0;
            double ph = i * 0.55;
            sc2.pointerMove(500.0 + std::sin(ph) * 90.0, 400.0 + std::cos(ph * 2.0) * 18.0, st2);
            auto out = sc2.update(0.016, st2);
            if (std::strcmp(out.state, "spinFall") == 0) { gotSpinShake = true; break; }
        }
        if (!gotSpinShake) dizzyOk = false;

        // 3) Window-resize helper tug pose engages and drops cleanly
        if (!sc2.setResizeTug(false)) dizzyOk = false;
        cat::CatController rc(500.0, 400.0, 0.78, false);
        rc.setBounds(2560.0, 1440.0);
        if (!rc.setResizeTug(true)) dizzyOk = false;
        auto rout = rc.update(0.016, 2016.0);
        if (std::strcmp(rout.state, "stretch") != 0) dizzyOk = false;
        rc.setResizeTug(false);
    }

    // Verify all 8 new playful animations/triggers (zero-overhead procedural clips & signals)
    bool funAnimsOk = true;
    unsigned funMask = 0;
    {
        // bit 0: Loading cursor trigger -> "loading"
        cat::CatController fc(500.0, 400.0, 0.78, false);
        fc.setBounds(2560.0, 1440.0);
        fc.setSystemLoading(true);
        double ft = 3000.0;
        for (int i = 0; i < 20; ++i) { ft += 16.0; fc.update(0.016, ft); }
        if (std::strcmp(fc.update(0.016, ft + 16.0).state, "loading") == 0) funMask |= (1u << 0);
        else funAnimsOk = false;
        fc.setSystemLoading(false);

        // bit 1: Rapid triple-click -> "meow"
        cat::CatController mc2(500.0, 400.0, 0.78, false);
        mc2.setBounds(2560.0, 1440.0);
        mc2.press(cat::PawSide::Left, 500.0, 400.0, 3100.0);
        mc2.press(cat::PawSide::Left, 500.0, 400.0, 3220.0);
        mc2.press(cat::PawSide::Left, 500.0, 400.0, 3340.0);
        bool sawMeowFx = false;
        for (int i = 0; i < 15; ++i) {
            if (mc2.update(0.016, 3360.0 + i * 16.0).pose.fx.meow > 0.2) { sawMeowFx = true; break; }
        }
        if (sawMeowFx) funMask |= (1u << 1);
        else funAnimsOk = false;

        // bit 2: Realistic continuous 125Hz mouse flick after calm Idle stillness -> PounceWiggle (0.68s readable duration)!
        cat::CatController pc(400.0, 400.0, 0.78, false);
        pc.setBounds(2560.0, 1440.0);
        double pt2 = 4000.0;
        for (int i = 0; i < 30; ++i) { pt2 += 16.0; pc.update(0.016, pt2); }
        bool sawPounceIdle = false;
        for (int i = 1; i <= 25; ++i) {
            pt2 += 8.0; // realistic 125Hz continuous flick (~500 DIP in 200ms)
            pc.pointerMove(400.0 + i * 22.0, 400.0, pt2);
            auto pwOut = pc.update(0.008, pt2);
            if (std::strcmp(pwOut.state, "pounceWiggle") == 0) { sawPounceIdle = true; break; }
        }
        // Verify PounceWiggle stays readable (>0.50s) rather than feeling like a brief stutter (Issue #11)
        if (sawPounceIdle) {
            double holdMs = 0.0;
            for (int i = 0; i < 60; ++i) {
                pt2 += 16.0;
                auto ho = pc.update(0.016, pt2);
                if (std::strcmp(ho.state, "pounceWiggle") == 0) holdMs += 16.0;
                else break;
            }
            if (holdMs < 500.0) sawPounceIdle = false;
        }
        if (sawPounceIdle) funMask |= (1u << 2);
        else funAnimsOk = false;

        // bit 3: Realistic continuous 125Hz mouse flick while cat is Sitting -> PounceWiggle!
        cat::CatController ps(400.0, 400.0, 0.78, false);
        ps.setBounds(2560.0, 1440.0);
        double pst = 4500.0;
        for (int i = 0; i < 80; ++i) { pst += 16.0; ps.update(0.016, pst); } // now Sitting
        bool sawPounceSit = false;
        for (int i = 1; i <= 25; ++i) {
            pst += 8.0;
            ps.pointerMove(400.0 + i * 24.0, 400.0, pst);
            auto pwOut = ps.update(0.008, pst);
            if (std::strcmp(pwOut.state, "pounceWiggle") == 0) { sawPounceSit = true; break; }
        }
        if (sawPounceSit) funMask |= (1u << 3);
        else funAnimsOk = false;

        // Verify waking fast from Sleep stays strictly grounded (zero mid-air float) AND planted in place
        // while standing up (zero belly-slide!), then cleanly transitions to standing chase/pounce!
        {
            cat::CatController sw(500.0, 400.0, 0.78, false);
            sw.setBounds(2560.0, 1440.0);
            double swt = 4700.0;
            for (int i = 0; i < 450; ++i) { swt += 16.0; sw.update(0.016, swt); } // fully asleep
            auto swBase = sw.update(0.016, swt + 16.0);
            swt += 16.0;
            bool sleepWakeClean = true;
            bool leftWake = false;
            for (int i = 1; i <= 30; ++i) {
                swt += 16.0;
                double frac = std::min(1.0, static_cast<double>(i) / 8.0);
                sw.pointerMove(500.0 + 320.0 * frac, 400.0, swt);
                auto swo = sw.update(0.016, swt);
                if (std::strcmp(swo.state, "wake") == 0) {
                    if (swo.pose.root.y > 0.5) sleepWakeClean = false;
                    if (std::hypot(swo.x - swBase.x, swo.y - swBase.y) > 0.5) sleepWakeClean = false;
                } else {
                    leftWake = true;
                    if (std::strcmp(swo.state, "pounceWiggle") == 0 && swo.pose.root.y > 0.5) sleepWakeClean = false;
                }
            }
            if (!sleepWakeClean || !leftWake) funAnimsOk = false;
        }

        // bit 4 & bit 5: Issue #11 head-boop startle rules:
        // - Awake calm Idle & Sitting pokes trigger crisp micro-hop (<=16) + arched back + airplane ears + hiss gasp
        // - Sleeping cats NEVER hover/startle when brushed over; Running chases NEVER freeze/startle mid-sprint!
        auto runHeadBoop = [](int settleFrames, int pokeSteps, bool expectStartle) {
            cat::CatController hc(500.0, 400.0, 0.78, false);
            hc.setBounds(2560.0, 1440.0);
            double ht = 5000.0;
            cat::CatController::FrameOut hBase{};
            for (int i = 0; i < settleFrames; ++i) {
                ht += 16.0;
                hBase = hc.update(0.016, ht);
                if (hBase.pose.root.y > 8.0) return false;
            }
            double yawH = hBase.pose.root.yaw;
            double hx = hBase.pose.chest.x + (hBase.pose.head.x - hBase.pose.chest.x) * 0.85;
            double hy = hBase.pose.chest.y + (hBase.pose.head.y - hBase.pose.chest.y) * 0.85 + hBase.pose.root.y;
            double hz = hBase.pose.chest.z + (hBase.pose.head.z - hBase.pose.chest.z) * 0.85;
            double wxH = hx * std::cos(yawH) + hz * std::sin(yawH);
            double wzH = -hx * std::sin(yawH) + hz * std::cos(yawH);
            double headTargetX = hBase.x + wxH * 0.78;
            double headTargetY = hBase.y + (wzH * cat::CatRig::SE - hy * cat::CatRig::CE) * 0.78;
            double maxHop = 0.0;
            bool sawStartle = false;
            for (int i = 1; i <= pokeSteps + 36; ++i) {
                ht += 8.0;
                double frac = std::min(1.0, static_cast<double>(i) / pokeSteps);
                double px = 500.0 + (headTargetX - 500.0) * frac;
                double py = 400.0 + (headTargetY - 400.0) * frac;
                hc.pointerMove(px, py, ht);
                auto ho = hc.update(0.008, ht);
                if (expectStartle && std::strcmp(ho.state, "pounceWiggle") == 0) return false;
                maxHop = std::max(maxHop, ho.pose.root.y);
                if (ho.pose.earL.splay > 24.0 * cat::DEG && ho.pose.mouth.open > 0.20) sawStartle = true;
            }
            if (expectStartle) return sawStartle;
            return !sawStartle;
        };
        // Running chase sweep across the cat's head must NEVER trigger startle
        auto testNoRunStartle = []() {
            cat::CatController rc(300.0, 400.0, 0.78, false);
            rc.setBounds(2560.0, 1440.0);
            double rt = 5500.0;
            rc.update(0.016, rt);
            // Sprint right so cat enters full Run gait
            for (int i = 1; i <= 45; ++i) {
                rt += 16.0;
                rc.pointerMove(300.0 + i * 24.0, 400.0, rt);
                rc.update(0.016, rt);
            }
            // Sweep cursor straight back across the sprinting cat's head
            for (int i = 1; i <= 30; ++i) {
                rt += 8.0;
                rc.pointerMove(1380.0 - i * 26.0, 380.0, rt);
                auto ro = rc.update(0.008, rt);
                if (ro.pose.earL.splay > 24.0 * cat::DEG && ro.pose.mouth.open > 0.20) return false;
            }
            return true;
        };
        // Verify gentle back-and-forth petting directly across the cat's head triggers Purr360 (hearts) with ZERO startle!
        auto testGentlePetPurrNoStartle = []() {
            cat::CatController gp(500.0, 400.0, 0.78, false);
            gp.setBounds(2560.0, 1440.0);
            double gt = 5800.0;
            cat::CatController::FrameOut base{};
            for (int i = 0; i < 20; ++i) { gt += 16.0; base = gp.update(0.016, gt); }
            double yawH = base.pose.root.yaw;
            double hx = base.pose.chest.x + (base.pose.head.x - base.pose.chest.x) * 0.85;
            double hy = base.pose.chest.y + (base.pose.head.y - base.pose.chest.y) * 0.85 + base.pose.root.y;
            double hz = base.pose.chest.z + (base.pose.head.z - base.pose.chest.z) * 0.85;
            double cx = base.x + (hx * std::cos(yawH) + hz * std::sin(yawH)) * 0.78;
            double cy = base.y + ((-hx * std::sin(yawH) + hz * std::cos(yawH)) * cat::CatRig::SE - hy * cat::CatRig::CE) * 0.78;
            // Smoothly glide cursor onto the cat's head first (~120 DIP/s), then pet gently back & forth (~340 DIP/s peak)
            for (int i = 1; i <= 25; ++i) {
                gt += 16.0;
                double f = static_cast<double>(i) / 25.0;
                gp.pointerMove(500.0 + (cx - 500.0) * f, 400.0 + (cy - 400.0) * f, gt);
                auto go = gp.update(0.016, gt);
                if (go.pose.mouth.open > 0.25 && go.pose.earL.splay > 28.0 * cat::DEG) return false;
            }
            bool sawPurr = false;
            for (int i = 1; i <= 95; ++i) {
                gt += 16.0;
                double phase = i * 0.19; // ~0.26s half-cycle, +/-30 DIP = ~355 DIP/s peak gentle petting!
                gp.pointerMove(cx + std::sin(phase) * 30.0, cy, gt);
                auto go = gp.update(0.016, gt);
                if (go.pose.mouth.open > 0.25 && go.pose.earL.splay > 28.0 * cat::DEG) return false;
                if (std::strcmp(go.state, "purr360") == 0) sawPurr = true;
            }
            return sawPurr;
        };
        // Brisk direct poke (10 steps @ 8ms = 80ms, ~560 DIP/s) startles in Idle & Sit;
        // gentle head petting (~355 DIP/s peak) triggers Purr360 with 0 startle; Sleep & Run never startle!
        if (runHeadBoop(20, 10, true) && testGentlePetPurrNoStartle() && runHeadBoop(400, 10, false) && testNoRunStartle()) {
            funMask |= (1u << 4);
        } else {
            funAnimsOk = false;
        }
        if (runHeadBoop(80, 10, true)) funMask |= (1u << 5);
        else funAnimsOk = false;

        // bit 6: Clipboard copy (holds mini note + hop) & Ctrl+V paste (double-paw forward toss) + taskbar perch + 5 clips
        cat::CatController cp(500.0, 400.0, 0.78, false);
        cp.setBounds(2560.0, 1440.0);
        double tt = 6000.0;
        cp.update(0.016, tt);
        bool clipOk = true;
        cp.onClipboardCopy(tt + 32.0);
        auto cpOut = cp.update(0.016, tt + 48.0);
        if (cpOut.clipNoteAlpha < 0.9 || cpOut.clipNoteToss > 0.01) clipOk = false;
        cp.onClipboardPaste(tt + 80.0);
        auto psOut = cp.update(0.016, tt + 96.0);
        if (psOut.clipNoteToss <= 0.0 || std::strcmp(psOut.state, "pawBoth") != 0) clipOk = false;
        tt += 96.0;
        for (int i = 0; i < 32; ++i) { tt += 16.0; psOut = cp.update(0.016, tt); }
        if (psOut.clipNoteAlpha > 0.02 || psOut.clipNoteToss > 0.01) clipOk = false;
        cp.setEdgePerch(true);
        for (cat::ClipId cid : {cat::ClipId::PounceWiggle, cat::ClipId::BigStretch,
                                cat::ClipId::HeadShake, cat::ClipId::GroomPaw, cat::ClipId::TailChase}) {
            cp.trigger(cid);
            auto co = cp.update(0.016, tt + 16.0);
            if (!std::isfinite(co.pose.head.y) || !std::isfinite(co.pose.tail.lift)) clipOk = false;
        }
        if (LoadCursorW(nullptr, IDC_WAIT) == LoadCursorW(nullptr, IDC_ARROW)) clipOk = false;
        // Click paw-slap reliability, zero false wander hiss/auto-paw, and triple-click hiss check
        {
            cat::CatController clk(500.0, 400.0, 0.78, false);
            clk.setBounds(2560.0, 1440.0);
            double ct = 7000.0;
            clk.update(0.016, ct);
            // Left click -> pawLeft + impactL
            clk.press(cat::PawSide::Left, 500.0, 400.0, ct + 16.0);
            bool sawL = false, sawImpL = false;
            for (int i = 0; i < 30; ++i) {
                ct += 16.0;
                auto o = clk.update(0.016, ct);
                if (std::strcmp(o.state, "pawLeft") == 0) sawL = true;
                if (o.pose.fx.impactL > 0.05) sawImpL = true;
            }
            if (!sawL || !sawImpL) funAnimsOk = false;

            // Right click -> pawRight + impactR
            ct += 300.0;
            clk.press(cat::PawSide::Right, 500.0, 400.0, ct);
            bool sawR = false, sawImpR = false;
            for (int i = 0; i < 30; ++i) {
                ct += 16.0;
                auto o = clk.update(0.016, ct);
                if (std::strcmp(o.state, "pawRight") == 0) sawR = true;
                if (o.pose.fx.impactR > 0.05) sawImpR = true;
            }
            if (!sawR || !sawImpR) funAnimsOk = false;

            // Normal mouse wandering around the cat must trigger ZERO false hiss and ZERO false auto-paw
            bool wanderClean = true;
            for (int i = 1; i <= 80; ++i) {
                ct += 16.0;
                double ang = i * 0.16;
                clk.pointerMove(520.0 + std::cos(ang) * 90.0, 400.0 + std::sin(ang) * 65.0, ct);
                auto o = clk.update(0.016, ct);
                if (o.pose.mouth.open > 0.2 || std::strcmp(o.state, "pawLeft") == 0 || std::strcmp(o.state, "pawRight") == 0) {
                    wanderClean = false;
                }
            }
            if (!wanderClean) funAnimsOk = false;

            // Rapid triple-click turns to face screen, lifts both paws, slams down with impact & plays hiss sound
            ct += 200.0;
            clk.press(cat::PawSide::Left, 500.0, 400.0, ct);
            clk.press(cat::PawSide::Left, 500.0, 400.0, ct + 110.0);
            clk.press(cat::PawSide::Left, 500.0, 400.0, ct + 220.0);
            bool gotSound = clk.consumeHissSoundTrigger();
            cat::CatController::FrameOut hissOut{};
            double maxLift = 0.0;
            bool sawImpBoth = false;
            for (int i = 0; i < 20; ++i) {
                hissOut = clk.update(0.016, ct + 220.0 + (i + 1) * 16.0);
                maxLift = std::max(maxLift, std::min(hissOut.pose.legFL.y, hissOut.pose.legFR.y));
                if (hissOut.pose.fx.impactL > 0.25 && hissOut.pose.fx.impactR > 0.25) sawImpBoth = true;
            }
            if (!gotSound || hissOut.pose.mouth.open < 0.5 || hissOut.pose.fx.meow < 0.5 ||
                std::fabs(cat::CatPose::wrap(hissOut.pose.root.yaw)) > 0.35 ||
                maxLift < 10.0 || !sawImpBoth) {
                funAnimsOk = false;
            }
        }

        if (clipOk) funMask |= (1u << 6); else funAnimsOk = false;
    }

    // Verify boot-time / same-HMONITOR resolution & DPI transition self-healing:
    // Simulate booting at 1024x768 @ 1.0 DPI on the same HMONITOR handle, then moving pointer into the real display.
    bool displayChangeOk = true;
    {
        RECT realMon = app.monRect;
        double realDpi = app.dpiScale;
        int realSpriteW = app.catWin.width();

        // Corrupt cached metrics on the SAME curMon handle (exact repro of early auto-start before display/DPI init)
        app.monRect = {realMon.left, realMon.top, realMon.left + 1024, realMon.top + 768};
        app.workRect = app.monRect;
        app.dpiScale = 1.0;
        app.viewW = 1024.0;
        app.viewH = 768.0;
        app.updateSpriteSizes();
        if (app.ctrl) app.ctrl->setBounds(app.viewW, app.viewH);

        // Move cursor beyond the stale 1024x768 box (or force refresh if display itself is <= 1024x768)
        POINT farPt{
            realMon.left + std::min<LONG>((realMon.right - realMon.left) - 80, 1600),
            realMon.top  + std::min<LONG>((realMon.bottom - realMon.top) - 80, 900)
        };
        app.hasPrevPt = false;
        t += 16.0;
        app.pollPointer(farPt, t);
        if (realMon.right - realMon.left <= 1024 || realMon.bottom - realMon.top <= 768) {
            app.updateMonitorFor(farPt, true);
            app.pollPointer(farPt, t);
        }
        if (app.monRect.right != realMon.right || app.monRect.bottom != realMon.bottom ||
            std::fabs(app.dpiScale - realDpi) > 1e-4 || app.catWin.width() != realSpriteW) {
            displayChangeOk = false;
        }
        // Step frames so the cat smoothly runs to farPt without getting clamped inside 1024x768
        for (int i = 0; i < 60; ++i) {
            t += 16.0;
            app.renderFrame(t);
        }
        auto endOut = app.ctrl->update(0.016, t + 16.0);
        double catPhysX = app.monRect.left + endOut.x * app.dpiScale;
        double catPhysY = app.monRect.top  + endOut.y * app.dpiScale;
        if (std::hypot(catPhysX - farPt.x, catPhysY - farPt.y) > 220.0 * app.dpiScale) {
            displayChangeOk = false;
        }
        if (cat::LaserCursor::cursorSizeForDpi(1.5) < 40) {
            displayChangeOk = false;
        }
    }

    // Verify text-selection / I-beam auto-fade (hardware alpha fade down & restore, zero yarn overlap)
    bool textFadeOk = true;
    {
        if (LoadCursorW(nullptr, IDC_IBEAM) == LoadCursorW(nullptr, IDC_ARROW)) textFadeOk = false;
        app.fadeOnTextSelect = true;
        // Verify yarn active during hover fades in sync & switches cleanly to textSelecting when entering text
        app.beginYarn(center.x / app.dpiScale, center.y / app.dpiScale);
        app.dragging = true;
        app.switchYarnToTextSelect();
        if (app.yarnActive || app.dragging || !app.textSelecting) textFadeOk = false;
        app.textHoverActive = true;
        for (int i = 0; i < 25; ++i) { t += 16.0; app.renderFrame(t); }
        if (app.catAlpha > 72.0 || app.yarnActive) textFadeOk = false;
        app.textSelecting = false;
        for (int i = 0; i < 30; ++i) { t += 16.0; app.renderFrame(t); }
        if (app.catAlpha < 108.0 || app.catAlpha > 142.0) textFadeOk = false;
        app.textHoverActive = false;
        for (int i = 0; i < 40; ++i) { t += 16.0; app.renderFrame(t); }
        if (app.catAlpha < 250.0) textFadeOk = false;
    }

    // Verify Liquid Glass tray menu renders cleanly in dark & light themes, dispatches real clicks, and leaks 0 handles
    bool trayMenuOk = true;
    long menuGdiDelta = 0, menuUsrDelta = 0;
    {
        cat::LiquidGlassMenu tm;
        cat::LiquidGlassMenu::State st = app.getTrayMenuState();
        std::vector<uint32_t> pxDark, pxLight;
        int mw = 0, mh = 0;
        // First render warms up process-wide GDI font cache (Microsoft YaHei UI / Uniscribe)
        if (!tm.renderPreview(st, App::makeTrayCmdIds(), app.dpiScale, true, pxDark, mw, mh) || mw < 200 || mh < 300) {
            trayMenuOk = false;
        }
        DWORD gdiM0 = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        DWORD usrM0 = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
        st.langMode = 2; st.isEnglish = true;
        if (!tm.renderPreview(st, App::makeTrayCmdIds(), app.dpiScale, false, pxLight, mw, mh) || pxLight.size() != pxDark.size()) {
            trayMenuOk = false;
        }
        // Verify real Win32 WM_LBUTTONDOWN + SetCapture + ReleaseCapture/WM_CAPTURECHANGED + WM_LBUTTONUP click dispatch!
        UINT clickedCmd = 0;
        int clickCount = 0;
        if (!tm.open(hInst, center, app.workRect, app.dpiScale, App::makeTrayCmdIds(),
                     [&]() { return st; },
                     [&](UINT cid, bool) { clickedCmd = cid; ++clickCount; },
                     false, false)) {
            trayMenuOk = false;
        } else {
            // Click first coat segmented pill ("黑猫"/"Black") -> must fire IDM_COAT_BLACK and keep panel open
            int btnX = static_cast<int>(std::lround(65.0 * app.dpiScale));
            int btnY = static_cast<int>(std::lround(87.0 * app.dpiScale));
            SendMessageW(tm.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(btnX, btnY));
            SendMessageW(tm.hwnd(), WM_LBUTTONUP, 0, MAKELPARAM(btnX, btnY));
            if (clickCount != 1 || clickedCmd != IDM_COAT_JIANZHOU || !tm.isOpen()) trayMenuOk = false;
            // Click EN pill in the Language row -> must fire IDM_LANG_EN and keep panel open
            int langX = static_cast<int>(std::lround(265.0 * app.dpiScale));
            int langY = static_cast<int>(std::lround(524.0 * app.dpiScale));
            SendMessageW(tm.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(langX, langY));
            SendMessageW(tm.hwnd(), WM_LBUTTONUP, 0, MAKELPARAM(langX, langY));
            if (clickCount != 2 || clickedCmd != IDM_LANG_EN || !tm.isOpen()) trayMenuOk = false;
            // Click first Play Action pill ("弓背哈气"/"Hiss") -> must fire IDM_ACT_HISS and keep panel open
            int actX = static_cast<int>(std::lround(65.0 * app.dpiScale));
            int actY = static_cast<int>(std::lround(570.0 * app.dpiScale));
            SendMessageW(tm.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(actX, actY));
            SendMessageW(tm.hwnd(), WM_LBUTTONUP, 0, MAKELPARAM(actX, actY));
            if (clickCount != 3 || clickedCmd != IDM_ACT_HISS || !tm.isOpen()) trayMenuOk = false;
            // Click empty glass area inside card header -> must NOT close panel
            int hdrX = static_cast<int>(std::lround(120.0 * app.dpiScale));
            int hdrY = static_cast<int>(std::lround(40.0 * app.dpiScale));
            SendMessageW(tm.hwnd(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(hdrX, hdrY));
            SendMessageW(tm.hwnd(), WM_LBUTTONUP, 0, MAKELPARAM(hdrX, hdrY));
            if (!tm.isOpen()) trayMenuOk = false;
            tm.close();
        }
        if (tm.isOpen()) trayMenuOk = false;
        DWORD gdiM1 = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        DWORD usrM1 = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
        menuGdiDelta = static_cast<long>(gdiM1) - static_cast<long>(gdiM0);
        menuUsrDelta = static_cast<long>(usrM1) - static_cast<long>(usrM0);
        if (menuGdiDelta != 0 || menuUsrDelta != 0) trayMenuOk = false;
    }

    // Verify Raw Input + WH_MOUSE_LL registration & cross-source click deduplication (0 handle leaks)
    bool rawInputOk = true;
    bool hookOk = app.installMouseHook();
    app.uninstallMouseHook();
    {
        HWND tmpMsg = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
        if (!tmpMsg) {
            rawInputOk = false;
        } else {
            app.msgHwnd = tmpMsg;
            if (!app.installRawInput()) rawInputOk = false;
            app.uninstallRawInput();
            app.msgHwnd = nullptr;
            DestroyWindow(tmpMsg);
        }
        // Cross-source dedup: RawInput(1) + Hook(2) 5ms apart should register only ONCE
        app.lastBtnMs[0] = -1e9;
        app.lastBtnSrc[0] = 0;
        double dt0 = 9000.0;
        app.dispatchMouseButtonDown(0, center, dt0, 1);
        int srcAfter1 = app.lastBtnSrc[0];
        double msAfter1 = app.lastBtnMs[0];
        app.dispatchMouseButtonDown(0, center, dt0 + 5.0, 2);
        if (srcAfter1 != 1 || app.lastBtnSrc[0] != 1 || app.lastBtnMs[0] != msAfter1) {
            rawInputOk = false;
        }
        // Same-source rapid click must NOT be suppressed
        app.dispatchMouseButtonDown(0, center, dt0 + 25.0, 1);
        if (app.lastBtnMs[0] != dt0 + 25.0) {
            rawInputOk = false;
        }
    }

    PROCESS_MEMORY_COUNTERS_EX pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));

    std::ofstream log(getExeDir() + L"\\test.log", std::ios::trunc);
    log << "status=ok"
        << " sprite=" << app.catWin.width() << "x" << app.catWin.height()
        << " dpi=" << app.dpiScale
        << " visible_pixels=" << visible
        << " click_through=" << (clickThrough ? "true" : "false")
        << " sleep_tier=" << sleepTier
        << " fs_detect=" << (fsTestOk ? "true" : "false")
        << " no_teleport=" << (noTeleportOk ? "true" : "false")
        << " max_step_dip=" << maxStepDip
        << " remap_ok=" << (remapOk ? "true" : "false")
        << " yarn_mode_ok=" << (yarnModeOk ? "true" : "false")
        << " yarn_z_ok=" << (yarnZOk ? "true" : "false")
        << " capture_hide_ok=" << (captureHideOk ? "true" : "false")
        << " prefs_ok=" << (prefsOk ? "true" : "false")
        << " dizzy_ok=" << (dizzyOk ? "true" : "false")
        << " fun_anims_ok=" << (funAnimsOk ? "true" : "false")
        << " fun_mask=" << funMask
        << " display_change_ok=" << (displayChangeOk ? "true" : "false")
        << " text_fade_ok=" << (textFadeOk ? "true" : "false")
        << " tray_menu_ok=" << (trayMenuOk ? "true" : "false")
        << " raw_input_ok=" << (rawInputOk ? "true" : "false")
        << " hook_ok=" << (hookOk ? "true" : "false")
        << " integrity_rid=" << getProcessIntegrityRid()
        << " shell_integrity_rid=" << getShellIntegrityRid()
        << " menu_gdi_delta=" << menuGdiDelta
        << " menu_user_delta=" << menuUsrDelta
        << " gdi_delta=" << static_cast<long>(gdiAfter - gdiBefore)
        << " user_delta=" << static_cast<long>(usrAfter - usrBefore)
        << " private_kb=" << (pmc.PrivateUsage / 1024)
        << " working_set_kb=" << (pmc.WorkingSetSize / 1024)
        << "\n";

    if (!app.drawn || visible < 100 || !clickThrough || sleepTier != 2 || !fsTestOk ||
        !noTeleportOk || !remapOk || !yarnModeOk || !yarnZOk || !captureHideOk || !prefsOk ||
        !dizzyOk || !funAnimsOk || !displayChangeOk || !textFadeOk || !trayMenuOk) return 3;
    return 0;
}

int runBench(HINSTANCE hInst, int seconds) {
    App app;
    app.hInst = hInst;
    app.selfTest = true;

    WNDCLASSW sc{};
    sc.lpfnWndProc = spriteWndProc;
    sc.hInstance = hInst;
    sc.lpszClassName = L"CatCursorSpriteBench";
    RegisterClassW(&sc);

    if (!app.catWin.create(hInst, sc.lpszClassName) || !app.yarnWin.create(hInst, sc.lpszClassName)) return 1;

    POINT center{GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2};
    app.updateMonitorFor(center);

    // Trim once after init
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    double start = nowMs();
    double end = start + seconds * 1000.0;
    std::vector<double> renderTimes;
    renderTimes.reserve(static_cast<size_t>(seconds) * 140);
    int frames = 0;
    double cur = start;

    app.coat = cat::CatCoat::Orange; // worst-case coat (with tabby stripes + clip!)
    while ((cur = nowMs()) < end) {
        double phase = (cur - start) / 1000.0;
        POINT p{
            center.x + static_cast<LONG>(std::cos(phase * 2.5) * 360.0),
            center.y + static_cast<LONG>(std::sin(phase * 1.9) * 220.0)
        };
        double t0 = nowMs();
        app.pollPointer(p, t0);
        if (frames == 60) {
            app.beginYarn((p.x - app.monRect.left) / app.dpiScale, (p.y - app.monRect.top) / app.dpiScale);
        } else if (frames == 180) {
            app.releaseYarn(t0);
        }
        app.renderFrame(t0);
        double dtRender = nowMs() - t0;
        renderTimes.push_back(dtRender);
        frames++;

        // Pace to 120 Hz
        Sleep(7);
    }

    std::sort(renderTimes.begin(), renderTimes.end());
    double sum = 0;
    for (double v : renderTimes) sum += v;
    double avg = renderTimes.empty() ? 0 : sum / renderTimes.size();
    double p50 = renderTimes.empty() ? 0 : renderTimes[renderTimes.size() / 2];
    double p95 = renderTimes.empty() ? 0 : renderTimes[static_cast<size_t>(renderTimes.size() * 0.95)];
    double mx  = renderTimes.empty() ? 0 : renderTimes.back();

    PROCESS_MEMORY_COUNTERS_EX pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));

    std::ofstream log(getExeDir() + L"\\bench.log", std::ios::trunc);
    log << "frames=" << frames
        << " avg_ms=" << avg
        << " p50_ms=" << p50
        << " p95_ms=" << p95
        << " max_ms=" << mx
        << " private_kb=" << (pmc.PrivateUsage / 1024)
        << " working_set_kb=" << (pmc.WorkingSetSize / 1024)
        << " peak_ws_kb=" << (pmc.PeakWorkingSetSize / 1024)
        << "\n";
    return 0;
}

void enablePerMonitorDpiAwareness() {
    // 1) Win10 1703+ / Win11: Per-Monitor v2
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        using SetDpiCtxFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        if (auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"))) {
            if (fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
        }
    }
    // 2) Win8.1 / early Win10: Per-Monitor v1 via shcore.dll
    if (HMODULE sh = LoadLibraryW(L"shcore.dll")) {
        using SetDpiAwareFn = HRESULT(WINAPI*)(int);
        if (auto fn = reinterpret_cast<SetDpiAwareFn>(GetProcAddress(sh, "SetProcessDpiAwareness"))) {
            if (SUCCEEDED(fn(2 /* PROCESS_PER_MONITOR_DPI_AWARE */))) return;
        }
    }
    // 3) Win7 / Win8 fallback: System DPI aware
    SetProcessDPIAware();
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    enablePerMonitorDpiAwareness();

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    auto freeArgs = [&]() { if (argv) LocalFree(argv); };

    if (argc >= 2 && wcscmp(argv[1], L"--restore") == 0) {
        freeArgs();
        return cat::LaserCursor::restore() ? 0 : 1;
    }
    if (argc >= 3 && wcscmp(argv[1], L"--guard") == 0) {
        DWORD pid = static_cast<DWORD>(_wtoi(argv[2]));
        freeArgs();
        return runGuard(pid);
    }
    if (argc >= 2 && wcscmp(argv[1], L"--self-test") == 0) {
        freeArgs();
        return runSelfTest(hInst);
    }
    if (argc >= 3 && wcscmp(argv[1], L"--render-samples") == 0) {
        std::wstring dir = argv[2];
        freeArgs();
        return runRenderSamples(dir);
    }
    if (argc >= 3 && wcscmp(argv[1], L"--render-cursors") == 0) {
        std::wstring outPath = argv[2];
        freeArgs();
        return runRenderCursors(outPath);
    }
    if (argc >= 3 && wcscmp(argv[1], L"--render-menu") == 0) {
        std::wstring outDir = argv[2];
        freeArgs();
        return runRenderMenu(outDir);
    }
    if (argc >= 2 && wcscmp(argv[1], L"--bench") == 0) {
        int sec = (argc >= 3) ? std::max(1, _wtoi(argv[2])) : 4;
        freeArgs();
        return runBench(hInst, sec);
    }
    bool isRestart = false;
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--restart") == 0) isRestart = true;
    }
    freeArgs();

    // Single-instance mutex (wait briefly when handing off during --restart elevation)
    HANDLE mutex = nullptr;
    int maxTries = isRestart ? 60 : 1;
    for (int attempt = 0; attempt < maxTries; ++attempt) {
        mutex = CreateMutexW(nullptr, TRUE, L"Local\\MaodieCursor.SingleInstance");
        if (mutex && GetLastError() != ERROR_ALREADY_EXISTS) break;
        if (mutex) { CloseHandle(mutex); mutex = nullptr; }
        if (attempt + 1 < maxTries) Sleep(50);
    }
    if (!mutex) {
        if (!isRestart) {
            if (HWND existing = FindWindowW(L"MaodieCursorMsgWnd", L"MaodieCursor")) {
                PostMessageW(existing, WM_APP_SHOW_PANEL, 0, 0);
            }
            return 0;
        }
        return 2;
    }

    SetUnhandledExceptionFilter(crashRestoreCursorFilter);

    App app;
    g_app = &app;
    app.hInst = hInst;
    app.loadPrefs();
    app.taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

    DWORD selfPid = GetCurrentProcessId();
    std::wstring evName = activeEventName(selfPid);
    std::wstring readyName = evName + L".Ready";
    std::wstring stopName  = evName + L".Stop";
    app.activeEvent = CreateEventW(nullptr, TRUE, FALSE, evName.c_str());
    app.guardStopEvent = CreateEventW(nullptr, TRUE, FALSE, stopName.c_str());
    HANDLE hReady = CreateEventW(nullptr, TRUE, FALSE, readyName.c_str());

    // Register window classes
    WNDCLASSW mc{};
    mc.lpfnWndProc = msgWndProc;
    mc.hInstance = hInst;
    mc.lpszClassName = L"MaodieCursorMsgWnd";
    RegisterClassW(&mc);

    WNDCLASSW sc{};
    sc.lpfnWndProc = spriteWndProc;
    sc.hInstance = hInst;
    sc.lpszClassName = L"MaodieCursorSpriteWnd";
    RegisterClassW(&sc);

    app.msgHwnd = CreateWindowExW(0, mc.lpszClassName, L"MaodieCursor", 0, 0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (!app.msgHwnd || !app.catWin.create(hInst, sc.lpszClassName) || !app.yarnWin.create(hInst, sc.lpszClassName)) {
        if (hReady) CloseHandle(hReady);
        if (app.guardStopEvent) CloseHandle(app.guardStopEvent);
        if (app.activeEvent) CloseHandle(app.activeEvent);
        CloseHandle(mutex);
        return 1;
    }
    app.applyCaptureVisibility();

    // Spawn lightweight crash-recovery guard process; degrade gracefully if blocked (cat still runs, cursor untouched)
    {
        std::wstring cmd = L"\"" + getExePath() + L"\" --guard " + std::to_wstring(selfPid);
        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            app.guardProc = pi.hProcess;
            if (hReady && WaitForSingleObject(hReady, 5000) == WAIT_OBJECT_0) {
                app.guardWaitThread = CreateThread(nullptr, 0, guardWatcherProc, &app, 0, nullptr);
            } else {
                TerminateProcess(app.guardProc, 1);
                CloseHandle(app.guardProc);
                app.guardProc = nullptr;
            }
        }
        if (hReady) { CloseHandle(hReady); hReady = nullptr; }
    }

    app.addTrayIcon();
    app.clipListening = (AddClipboardFormatListener(app.msgHwnd) != FALSE);
    SetTimer(app.msgHwnd, IDT_FULLSCREEN_CHECK, 500, nullptr);

    // High-resolution waitable timer (Windows 10 1803+ / Windows 11)
    app.waitTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!app.waitTimer) {
        app.waitTimer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }

    // Check if already in fullscreen/game at startup before hooking/replacing cursor
    app.autoPaused = app.autoPauseFullscreen ? isFullscreenOrGameActive() : false;
    if (app.autoPaused) {
        app.suspended = true;
        app.updateTrayTip(app.trayTipSilent());
    } else {
        bool rawOk = app.installRawInput();
        bool hookOk = app.installMouseHook();
        if (!rawOk && !hookOk) {
            app.closing = true;
            PlaySoundW(nullptr, nullptr, 0);
            KillTimer(app.msgHwnd, IDT_FULLSCREEN_CHECK);
            app.restoreCursor();
            app.removeTrayIcon();
            if (app.guardStopEvent) SetEvent(app.guardStopEvent);
            if (app.guardProc) {
                if (WaitForSingleObject(app.guardProc, 1500) != WAIT_OBJECT_0) {
                    TerminateProcess(app.guardProc, 0);
                    WaitForSingleObject(app.guardProc, 500);
                }
            }
            if (app.guardWaitThread) {
                WaitForSingleObject(app.guardWaitThread, 1500);
                CloseHandle(app.guardWaitThread);
                app.guardWaitThread = nullptr;
            }
            if (app.guardProc) { CloseHandle(app.guardProc); app.guardProc = nullptr; }
            if (app.guardStopEvent) { CloseHandle(app.guardStopEvent); app.guardStopEvent = nullptr; }
            if (app.activeEvent) { CloseHandle(app.activeEvent); app.activeEvent = nullptr; }
            CloseHandle(mutex);
            g_app = nullptr;
            return 1;
        }
        POINT pt{};
        GetCursorPos(&pt);
        double tNow = nowMs();
        app.pollPointer(pt, tNow);
        app.renderFrame(tNow);
        app.armNextTimer(tNow);
    }

    // Shed one-time initialization pages
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    // Event-driven high-res message + animation loop
    MSG msg{};
    bool running = true;
    while (running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running) break;

        if (app.suspended) {
            if (GetMessageW(&msg, nullptr, 0, 0) <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }

        DWORD waitRes = MsgWaitForMultipleObjects(1, &app.waitTimer, FALSE, INFINITE, QS_ALLINPUT);
        if (waitRes == WAIT_OBJECT_0) {
            double now = nowMs();
            app.handleMouseEvents(now);
            POINT curPt{};
            GetCursorPos(&curPt);
            app.pollPointer(curPt, now);
            app.renderFrame(now);
            app.armNextTimer(now);
        }
    }

    // Clean teardown & restore cursor (signal guard to exit cleanly before waiting)
    app.closing = true;
    PlaySoundW(nullptr, nullptr, 0);
    app.trayMenu.close();
    if (app.clipListening) { RemoveClipboardFormatListener(app.msgHwnd); app.clipListening = false; }
    KillTimer(app.msgHwnd, IDT_FULLSCREEN_CHECK);
    if (app.waitTimer) { CancelWaitableTimer(app.waitTimer); CloseHandle(app.waitTimer); app.waitTimer = nullptr; }
    app.uninstallRawInput();
    app.uninstallMouseHook();
    app.restoreCursor();
    cat::LaserCursor::cleanupCache();
    app.removeTrayIcon();
    app.yarnWin.destroy();
    app.catWin.destroy();
    if (app.guardStopEvent) SetEvent(app.guardStopEvent);
    if (app.guardProc) {
        if (WaitForSingleObject(app.guardProc, 1500) != WAIT_OBJECT_0) {
            TerminateProcess(app.guardProc, 0);
            WaitForSingleObject(app.guardProc, 500);
        }
    }
    if (app.guardWaitThread) {
        WaitForSingleObject(app.guardWaitThread, 1500);
        CloseHandle(app.guardWaitThread);
        app.guardWaitThread = nullptr;
    }
    if (app.guardProc) { CloseHandle(app.guardProc); app.guardProc = nullptr; }
    if (app.guardStopEvent) { CloseHandle(app.guardStopEvent); app.guardStopEvent = nullptr; }
    if (app.activeEvent) { CloseHandle(app.activeEvent); app.activeEvent = nullptr; }
    CloseHandle(mutex);
    g_app = nullptr;
    return 0;
}
