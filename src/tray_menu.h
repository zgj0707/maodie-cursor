#pragma once

#include "canvas2d.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

namespace cat {

// Pure Win32 + software AA Apple-inspired Liquid Glass floating control panel for the system tray.
// - Zero GPU / zero D3D / zero VRAM: captures the desktop patch behind the popup, runs a fast
//   3-pass separable box blur (equivalent Gaussian sigma ~12px) with vibrancy boost, auto-adapts
//   to dark/light backdrops, and composites specular glass rim highlights + segmented pill controls.
// - Zero resident memory overhead: all DIBs and scratch buffers are freed immediately on close.
class LiquidGlassMenu {
public:
    struct State {
        int coat = 2;              // 0=Black, 1=Orange, 2=Calico, 3=Jianzhou
        int sizeVal = 78;          // 55, 78, 116
        int cursorStyle = 0;       // 0=CatnipWand, 1=Native, 2=CatnipStatic, 3=LaserDot
        int yarnMode = 1;          // 0=Always, 1=HideOnFileDrag, 2=Disabled
        int fpsCap = 0;            // 0=Auto, 60, 30
        int langMode = 0;          // 0=Auto, 1=Zh, 2=En
        bool isEnglish = false;    // resolved display language
        bool autoPauseFs = true;
        bool funAnims = true;
        bool textFade = true;
        bool hideCapture = false;
        bool autoStart = false;
        bool hissSound = true;
        bool userPaused = false;
        bool autoPaused = false;
        double liveFps = 0.0;
    };

    // Action callback: invoked with the classic IDM_* command ID when a control is clicked.
    // Returns updated State so the panel can stay open for rapid multi-option tweaking (macOS Control Center UX).
    // Passing closeAfter=true closes the panel after invoking the action (used for Pause/Resume & Exit).
    using ActionCallback = std::function<void(UINT cmdId, bool closeAfter)>;
    using StateGetter    = std::function<State()>;

    // Menu command IDs (injected by caller to stay in sync with main.cpp)
    struct CmdIds {
        UINT coatBlack, coatOrange, coatCalico, coatJianzhou;
        UINT sizeSmall, sizeMedium, sizeLarge;
        UINT curCatnip, curCatnipStatic, curLaserDot, curNative;
        UINT yarnHideFile, yarnAlways, yarnOff;
        UINT fpsAuto, fps60, fps30;
        UINT langAuto, langZh, langEn;
        UINT autoFs, funAnims, textFade, hideCapture, autoStart, hissSound;
        UINT actHiss, actPaw, actRoll, actSpin, actPurr, actStretch, actGroom, actTail;
        UINT togglePause, exitApp;
    };

    ~LiquidGlassMenu() { close(); }

    HWND hwnd() const { return hwnd_; }
    bool isOpen() const { return hwnd_ != nullptr && IsWindow(hwnd_); }

    bool containsScreenPoint(POINT pt) const {
        if (!isOpen()) return false;
        RECT r{};
        if (!GetWindowRect(hwnd_, &r)) return false;
        return pt.x >= r.left && pt.x < r.right && pt.y >= r.top && pt.y < r.bottom;
    }

    void close() {
        bool wasOpen = (hwnd_ != nullptr);
        if (hwnd_) {
            HWND h = hwnd_;
            hwnd_ = nullptr;
            DestroyWindow(h);
        }
        releaseBuffers();
        hoverIdx_ = -1;
        pressedIdx_ = -1;
        trackingLeave_ = false;
        if (wasOpen) {
            SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
        }
    }

    bool wasJustDismissedByTray() const {
        return dismissedByTrayMs_ != 0 && (GetTickCount64() - dismissedByTrayMs_) < 260;
    }

    void setExcludeFromCapture(bool exclude) {
        excludeCapture_ = exclude;
        if (hwnd_) {
            SetWindowDisplayAffinity(hwnd_, exclude ? 0x00000011u : 0x00000000u);
        }
    }

    bool open(HINSTANCE hInst, POINT anchorPt, const RECT& workRect, double dpiScale,
              const CmdIds& ids, StateGetter getter, ActionCallback onAction, bool excludeCapture,
              bool showVisible = true) {
        close();
        dismissedByTrayMs_ = 0;
        hInst_ = hInst;
        ids_ = ids;
        getState_ = std::move(getter);
        onAction_ = std::move(onAction);
        excludeCapture_ = excludeCapture;
        dpi_ = std::clamp(dpiScale, 1.0, 3.0);

        ensureWindowClass(hInst);
        buildLayout();

        physW_ = std::max(64, static_cast<int>(std::lround(totalDipW_ * dpi_)));
        physH_ = std::max(64, static_cast<int>(std::lround(totalDipH_ * dpi_)));

        int cardPhysW = static_cast<int>(std::lround(CARD_W * dpi_));
        int cardPhysH = static_cast<int>(std::lround(cardDipH_ * dpi_));
        int padPhys   = static_cast<int>(std::lround(SHADOW_PAD * dpi_));

        // Position floating glass card cleanly above the taskbar (or below if top taskbar), clamped to workRect
        int cardLeft = anchorPt.x - cardPhysW / 2;
        int margin = static_cast<int>(std::lround(10.0 * dpi_));
        cardLeft = std::clamp(cardLeft, static_cast<int>(workRect.left) + margin,
                              std::max(static_cast<int>(workRect.left) + margin,
                                       static_cast<int>(workRect.right) - cardPhysW - margin));

        int cardTop = anchorPt.y - cardPhysH - static_cast<int>(std::lround(12.0 * dpi_));
        if (cardTop < workRect.top + margin) {
            cardTop = static_cast<int>(workRect.bottom) - cardPhysH - margin;
        }
        if (cardTop < workRect.top + margin) {
            cardTop = static_cast<int>(workRect.top) + margin;
        }
        if (cardTop + cardPhysH > workRect.bottom - margin) {
            cardTop = std::max(static_cast<int>(workRect.top) + margin,
                               static_cast<int>(workRect.bottom) - cardPhysH - margin);
        }

        winX_ = cardLeft - padPhys;
        winY_ = cardTop - padPhys;

        // Capture live desktop backdrop BEFORE creating our layered window so our own glass never contaminates the blur!
        captureBackdrop(winX_, winY_, physW_, physH_);
        if (!createBuffers(physW_, physH_)) {
            releaseBuffers();
            return false;
        }

        hwnd_ = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
            kClassName, L"MaodieCursorMenu",
            WS_POPUP,
            winX_, winY_, physW_, physH_,
            nullptr, nullptr, hInst, this);
        if (!hwnd_) {
            releaseBuffers();
            return false;
        }
        if (excludeCapture_) {
            SetWindowDisplayAffinity(hwnd_, 0x00000011u);
        }

        renderAndPresent();
        openedMs_ = GetTickCount64();
        if (showVisible) {
            ShowWindow(hwnd_, SW_SHOW);
            SetForegroundWindow(hwnd_);
            SetFocus(hwnd_);
        }
        return true;
    }

    // Offline verification renderer: renders the glass menu over a synthetic colorful dark or light
    // wallpaper into `outBgra` (premultiplied BGRA32) so we can visually inspect typography, contrast & glass highlights.
    bool renderPreview(const State& st, const CmdIds& ids, double dpiScale, bool darkBg,
                       std::vector<uint32_t>& outBgra, int& outW, int& outH) {
        ids_ = ids;
        dpi_ = std::clamp(dpiScale, 1.0, 3.0);
        buildLayout();
        physW_ = std::max(64, static_cast<int>(std::lround(totalDipW_ * dpi_)));
        physH_ = std::max(64, static_cast<int>(std::lround(totalDipH_ * dpi_)));
        hoverIdx_ = -1;
        pressedIdx_ = -1;

        // Synthesize a rich macOS-style vibrant gradient backdrop with subtle shapes to test real glass refraction!
        backdropRaw_.assign(static_cast<size_t>(physW_) * physH_, 0);
        for (int y = 0; y < physH_; ++y) {
            double v = static_cast<double>(y) / std::max(1, physH_ - 1);
            for (int x = 0; x < physW_; ++x) {
                double u = static_cast<double>(x) / std::max(1, physW_ - 1);
                double b1 = std::exp(-((u - 0.25) * (u - 0.25) + (v - 0.30) * (v - 0.30)) * 6.5);
                double b2 = std::exp(-((u - 0.78) * (u - 0.78) + (v - 0.72) * (v - 0.72)) * 5.5);
                double r, g, b;
                if (darkBg) {
                    r = 22.0 + 35.0 * u + 115.0 * b1 + 25.0 * b2;
                    g = 26.0 + 28.0 * v + 45.0 * b1 + 98.0 * b2;
                    b = 46.0 + 48.0 * (1.0 - u) + 120.0 * b1 + 145.0 * b2;
                } else {
                    r = 212.0 + 30.0 * b1 - 24.0 * b2 + 12.0 * (1.0 - v);
                    g = 222.0 - 14.0 * b1 + 22.0 * b2 + 10.0 * u;
                    b = 242.0 + 10.0 * b1 + 12.0 * b2 - 18.0 * v;
                }
                uint8_t rb = static_cast<uint8_t>(std::clamp(static_cast<int>(r), 0, 255));
                uint8_t gb = static_cast<uint8_t>(std::clamp(static_cast<int>(g), 0, 255));
                uint8_t bb = static_cast<uint8_t>(std::clamp(static_cast<int>(b), 0, 255));
                backdropRaw_[static_cast<size_t>(y) * physW_ + x] = (0xFFu << 24) | (rb << 16) | (gb << 8) | bb;
            }
        }
        prepareBlurredBackdrop();

        if (!createBuffers(physW_, physH_)) {
            releaseBuffers();
            return false;
        }
        renderSurface(st);

        // Composite the premultiplied menu surface over the crisp unblurred wallpaper so the preview matches real desktop look
        outW = physW_;
        outH = physH_;
        outBgra.resize(static_cast<size_t>(physW_) * physH_);
        for (size_t i = 0; i < outBgra.size(); ++i) {
            uint32_t bg = backdropRaw_[i];
            uint32_t fg = mainBits_[i];
            uint32_t fa = (fg >> 24) & 0xFFu;
            uint32_t inv = 255u - fa;
            uint32_t r = std::min(255u, ((fg >> 16) & 0xFFu) + (((bg >> 16) & 0xFFu) * inv + 127u) / 255u);
            uint32_t g = std::min(255u, ((fg >> 8) & 0xFFu)  + (((bg >> 8) & 0xFFu)  * inv + 127u) / 255u);
            uint32_t b = std::min(255u, (fg & 0xFFu)         + ((bg & 0xFFu)         * inv + 127u) / 255u);
            outBgra[i] = (0xFFu << 24) | (r << 16) | (g << 8) | b;
        }
        releaseBuffers();
        return true;
    }

private:
    static constexpr wchar_t kClassName[] = L"MaodieCursorLiquidGlassMenu";
    static constexpr double SHADOW_PAD = 18.0; // soft floating drop shadow margin (DIP)
    static constexpr double CARD_W     = 306.0;
    static constexpr double CARD_R     = 20.0; // Apple Liquid Glass large corner radius
    static constexpr double PAD_X      = 13.0;

    enum class ItemKind {
        SegCoat,
        SegSize,
        SegCursor,
        SegYarn,
        SegFps,
        SegLang,
        Toggle,
        QuickAct,
        ActionBtn
    };

    struct HitItem {
        double x, y, w, h; // DIP relative to window top-left (including SHADOW_PAD)
        ItemKind kind;
        UINT cmdId;
        int val;           // coat/size/cursor/yarn/fps/lang enum value
        bool closeAfter;
        bool destructive;
        const wchar_t* labelZh;
        const wchar_t* labelEn;
    };

    struct SectionHeader {
        double x, y;
        const wchar_t* labelZh;
        const wchar_t* labelEn;
    };

    struct TrackRect {
        double x, y, w, h, r;
    };

    static void ensureWindowClass(HINSTANCE hInst) {
        static bool registered = false;
        if (registered) return;
        WNDCLASSW wc{};
        wc.lpfnWndProc = wndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClassName;
        RegisterClassW(&wc);
        registered = true;
    }

    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        LiquidGlassMenu* self = reinterpret_cast<LiquidGlassMenu*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = static_cast<LiquidGlassMenu*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
        return self->handleMessage(hwnd, msg, wp, lp);
    }

    static bool isWindowTaskbarOrTray(HWND h) {
        if (!h) return false;
        HWND root = GetAncestor(h, GA_ROOT);
        if (!root) root = h;
        wchar_t cls[128]{};
        if (GetClassNameW(root, cls, static_cast<int>(std::size(cls))) <= 0) return false;
        return wcscmp(cls, L"Shell_TrayWnd") == 0 ||
               wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
               wcscmp(cls, L"NotifyIconOverflowWindow") == 0 ||
               wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0;
    }

    LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case WM_ACTIVATE:
                if (LOWORD(wp) == WA_INACTIVE) {
                    if (openedMs_ != 0 && (GetTickCount64() - openedMs_) < 160) {
                        return 0;
                    }
                    POINT pt{};
                    GetCursorPos(&pt);
                    if (isWindowTaskbarOrTray(WindowFromPoint(pt))) {
                        dismissedByTrayMs_ = GetTickCount64();
                    }
                    close();
                }
                return 0;
            case WM_CAPTURECHANGED:
                if (pressedIdx_ != -1) {
                    pressedIdx_ = -1;
                    if (isOpen()) renderAndPresent();
                }
                return 0;
            case WM_KEYDOWN:
                if (wp == VK_ESCAPE) {
                    close();
                    return 0;
                }
                break;
            case WM_MOUSEMOVE: {
                double dx = static_cast<short>(LOWORD(lp)) / dpi_;
                double dy = static_cast<short>(HIWORD(lp)) / dpi_;
                int idx = hitTest(dx, dy);
                if (idx != hoverIdx_) {
                    hoverIdx_ = idx;
                    renderAndPresent();
                }
                if (!trackingLeave_) {
                    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                    TrackMouseEvent(&tme);
                    trackingLeave_ = true;
                }
                return 0;
            }
            case WM_MOUSELEAVE:
                trackingLeave_ = false;
                if (hoverIdx_ != -1 || pressedIdx_ != -1) {
                    hoverIdx_ = -1;
                    pressedIdx_ = -1;
                    renderAndPresent();
                }
                return 0;
            case WM_LBUTTONDOWN: {
                double dx = static_cast<short>(LOWORD(lp)) / dpi_;
                double dy = static_cast<short>(HIWORD(lp)) / dpi_;
                int idx = hitTest(dx, dy);
                if (idx >= 0) {
                    pressedIdx_ = idx;
                    SetCapture(hwnd);
                    renderAndPresent();
                } else if (dx < SHADOW_PAD || dx > SHADOW_PAD + CARD_W ||
                           dy < SHADOW_PAD || dy > SHADOW_PAD + cardDipH_) {
                    // Clicked outside the glass card (on transparent shadow margin) -> dismiss cleanly
                    close();
                }
                return 0;
            }
            case WM_LBUTTONUP: {
                // Save pressedIdx_ BEFORE ReleaseCapture(), because ReleaseCapture() synchronously
                // dispatches WM_CAPTURECHANGED which resets pressedIdx_ to -1!
                int wasPressed = pressedIdx_;
                pressedIdx_ = -1;
                if (GetCapture() == hwnd) ReleaseCapture();
                double dx = static_cast<short>(LOWORD(lp)) / dpi_;
                double dy = static_cast<short>(HIWORD(lp)) / dpi_;
                int idx = hitTest(dx, dy);
                if (idx >= 0 && idx == wasPressed) {
                    UINT cmd = items_[idx].cmdId;
                    bool shouldClose = items_[idx].closeAfter;
                    auto cb = onAction_;
                    if (shouldClose) {
                        close();
                        if (cb) cb(cmd, true);
                    } else {
                        if (cb) cb(cmd, false);
                        if (isOpen()) renderAndPresent();
                    }
                } else if (isOpen()) {
                    renderAndPresent();
                }
                return 0;
            }
            case WM_RBUTTONUP:
                close();
                return 0;
            case WM_NCDESTROY:
                hwnd_ = nullptr;
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    int hitTest(double dipX, double dipY) const {
        for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
            const auto& it = items_[i];
            if (dipX >= it.x && dipX <= it.x + it.w && dipY >= it.y && dipY <= it.y + it.h) {
                return i;
            }
        }
        return -1;
    }

    void buildLayout() {
        items_.clear();
        headers_.clear();
        tracks_.clear();
        dividers_.clear();

        const double ox = SHADOW_PAD;
        const double oy = SHADOW_PAD;
        const double innerX = ox + PAD_X;
        const double innerW = CARD_W - PAD_X * 2.0;

        // Top header bar (title + status pill)
        double y = oy + 11.0;
        headerBarY_ = y;
        y += 26.0;

        struct SegDef { const wchar_t* zh; const wchar_t* en; UINT cmdId; int val; };
        auto addSegmentedRow = [&](const wchar_t* secZh, const wchar_t* secEn, double h, double gapAfter,
                                   ItemKind kind, const std::vector<SegDef>& segs) {
            headers_.push_back({innerX + 4.0, y, secZh, secEn});
            y += 16.0;
            tracks_.push_back({innerX, y, innerW, h, h * 0.5});
            const double pad = 2.5;
            const double gap = 2.0;
            const int n = static_cast<int>(segs.size());
            const double sw = (innerW - pad * 2.0 - gap * (n - 1)) / n;
            for (int i = 0; i < n; ++i) {
                const auto& sd = segs[i];
                items_.push_back({
                    innerX + pad + i * (sw + gap), y + pad, sw, h - pad * 2.0,
                    kind, sd.cmdId, sd.val, false, false, sd.zh, sd.en
                });
            }
            y += h + gapAfter;
        };

        // 1) Merged Cat Coat selector (4-way Segmented Control with coat swatch dots)
        addSegmentedRow(L"猫咪花色", L"Cat Coat", 32.0, 7.5, ItemKind::SegCoat, {
            {L"耄耋", L"Maodie",   ids_.coatJianzhou, 4},
            {L"黑猫", L"Black",    ids_.coatBlack,    0},
            {L"橘猫", L"Orange",   ids_.coatOrange,   1},
            {L"三花", L"Calico",   ids_.coatCalico,   2},
        });

        // 2) Merged Cat Size selector (3-way Segmented Control: 小 / 中 / 大)
        addSegmentedRow(L"猫咪尺寸", L"Cat Size", 27.0, 7.5, ItemKind::SegSize, {
            {L"小", L"Small",  ids_.sizeSmall,  55},
            {L"中", L"Medium", ids_.sizeMedium, 78},
            {L"大", L"Large",  ids_.sizeLarge, 116},
        });

        // 3) Merged Cursor Style selector (4-way Segmented Control)
        addSegmentedRow(L"指针样式", L"Cursor Style", 27.0, 7.5, ItemKind::SegCursor, {
            {L"弹性棒", L"Flex",   ids_.curCatnip,       0},
            {L"静态棒", L"Static", ids_.curCatnipStatic, 2},
            {L"小红点", L"Laser",  ids_.curLaserDot,     3},
            {L"原指针", L"Native", ids_.curNative,       1},
        });

        // 4) Merged Yarn Ball mode (3-way) + FPS Cap (3-way)
        addSegmentedRow(L"拖动毛线球", L"Drag Yarn Ball", 27.0, 7.5, ItemKind::SegYarn, {
            {L"拖文件隐藏", L"Hide on File", ids_.yarnHideFile, 1},
            {L"始终显示",   L"Always",       ids_.yarnAlways,   0},
            {L"仅伸爪推",   L"Push Only",    ids_.yarnOff,      2},
        });

        addSegmentedRow(L"刷新率上限", L"Frame Rate Cap", 27.0, 7.5, ItemKind::SegFps, {
            {L"自动高刷", L"Auto",   ids_.fpsAuto, 0},
            {L"60 FPS",  L"60 FPS", ids_.fps60,  60},
            {L"30 FPS",  L"30 FPS", ids_.fps30,  30},
        });

        dividers_.push_back(y + 0.5);
        y += 7.0;

        // 5) 5 Toggle switch rows
        struct ToggleDef { const wchar_t* zh; const wchar_t* en; UINT cmdId; int val; };
        const ToggleDef toggles[] = {
            {L"全屏/游戏自动静默",     L"Auto-Pause in Fullscreen", ids_.autoFs,      0},
            {L"趣味互动彩蛋",          L"Playful Animations",       ids_.funAnims,    1},
            {L"选字/输入时自动半透明", L"Auto-Fade on Text Select", ids_.textFade,    2},
            {L"截图/录屏时隐藏",       L"Hide from Screen Capture", ids_.hideCapture, 3},
            {L"开机自启动",            L"Launch at Startup",        ids_.autoStart,   4},
            {L"原声哈气音效",          L"Hiss Sound FX",            ids_.hissSound,   5},
        };
        for (const auto& td : toggles) {
            items_.push_back({
                innerX - 2.0, y, innerW + 4.0, 27.5,
                ItemKind::Toggle, td.cmdId, td.val, false, false, td.zh, td.en
            });
            y += 28.0;
        }

        dividers_.push_back(y + 2.5);
        y += 9.0;

        // 6) Language segmented control (Auto | 中文 | EN)
        addSegmentedRow(L"语言 / Language", L"Language / 语言", 27.0, 7.5, ItemKind::SegLang, {
            {L"自动", L"Auto", ids_.langAuto, 0},
            {L"中文", L"中文", ids_.langZh,   1},
            {L"EN",   L"EN",   ids_.langEn,   2},
        });

        // 7) Interactive play actions (2x4 compact frosted glass pills)
        headers_.push_back({innerX + 2.0, y, L"互动动作", L"Play Actions"});
        y += 17.5;
        struct ActDef { const wchar_t* zh; const wchar_t* en; UINT cmdId; };
        const ActDef acts[2][4] = {
            {
                {L"弓背哈气", L"Hiss",    ids_.actHiss},
                {L"双爪拍地", L"Slap",    ids_.actPaw},
                {L"滚团翻滚", L"Roll",    ids_.actRoll},
                {L"转晕冒星", L"Dizzy",   ids_.actSpin},
            },
            {
                {L"呼噜爱心", L"Purr",    ids_.actPurr},
                {L"伸大懒腰", L"Stretch", ids_.actStretch},
                {L"舔爪洗脸", L"Groom",   ids_.actGroom},
                {L"追咬尾巴", L"Tail",    ids_.actTail},
            }
        };
        const double actGap = 5.0;
        const double actW = (innerW - actGap * 3.0) / 4.0;
        const double actH = 25.0;
        for (int row = 0; row < 2; ++row) {
            for (int col = 0; col < 4; ++col) {
                const auto& ad = acts[row][col];
                items_.push_back({
                    innerX + col * (actW + actGap), y, actW, actH,
                    ItemKind::QuickAct, ad.cmdId, row * 4 + col, false, false, ad.zh, ad.en
                });
            }
            y += actH + (row == 0 ? 4.5 : 8.5);
        }

        // 8) Bottom glass action pills: Pause/Resume & Exit
        const double btnGap = 8.0;
        const double btnW = (innerW - btnGap) * 0.5;
        items_.push_back({innerX, y, btnW, 32.0, ItemKind::ActionBtn, ids_.togglePause, 0, true, false, L"暂停猫猫", L"Pause Cat"});
        items_.push_back({innerX + btnW + btnGap, y, btnW, 32.0, ItemKind::ActionBtn, ids_.exitApp, 1, true, true, L"退出", L"Exit"});
        y += 32.0 + 12.0;

        cardDipH_ = y - oy;
        totalDipW_ = CARD_W + SHADOW_PAD * 2.0;
        totalDipH_ = cardDipH_ + SHADOW_PAD * 2.0;
    }

    void captureBackdrop(int sx, int sy, int w, int h) {
        backdropRaw_.assign(static_cast<size_t>(w) * h, 0xFF202226u);
        HDC scrDC = GetDC(nullptr);
        if (!scrDC) return;
        HDC memDC = CreateCompatibleDC(scrDC);
        if (!memDC) { ReleaseDC(nullptr, scrDC); return; }

        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(scrDC, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dib && bits) {
            HGDIOBJ old = SelectObject(memDC, dib);
            BitBlt(memDC, 0, 0, w, h, scrDC, sx, sy, SRCCOPY);
            SelectObject(memDC, old);
            std::memcpy(backdropRaw_.data(), bits, static_cast<size_t>(w) * h * 4);
            for (auto& px : backdropRaw_) px |= 0xFF000000u;
        }
        if (dib) DeleteObject(dib);
        DeleteDC(memDC);
        ReleaseDC(nullptr, scrDC);

        prepareBlurredBackdrop();
    }

    // Fast O(N) 3-pass separable box blur (approximates smooth Gaussian blur for frosted liquid glass)
    // + automatic dark/light luminance sensing + Apple-style vibrancy saturation lift.
    void prepareBlurredBackdrop() {
        const int w = physW_, h = physH_;
        const size_t n = static_cast<size_t>(w) * h;
        if (backdropRaw_.size() != n || w <= 0 || h <= 0) return;

        // Compute average perceived luminance inside the card area to auto-pick Dark vs Light Liquid Glass!
        double lumaSum = 0.0;
        int lumaCnt = 0;
        int pad = static_cast<int>(std::lround(SHADOW_PAD * dpi_));
        for (int y = pad; y < h - pad; y += 4) {
            for (int x = pad; x < w - pad; x += 4) {
                uint32_t p = backdropRaw_[static_cast<size_t>(y) * w + x];
                double r = (p >> 16) & 0xFFu, g = (p >> 8) & 0xFFu, b = p & 0xFFu;
                lumaSum += 0.299 * r + 0.587 * g + 0.114 * b;
                ++lumaCnt;
            }
        }
        double avgLuma = (lumaCnt > 0) ? (lumaSum / lumaCnt) : 40.0;
        darkTheme_ = (avgLuma < 138.0);

        // Downsample 2x for 4x faster, creamier high-radius liquid-glass blur (~0.6ms total!)
        int bw = std::max(1, (w + 1) / 2);
        int bh = std::max(1, (h + 1) / 2);
        std::vector<uint32_t> a(static_cast<size_t>(bw) * bh);
        std::vector<uint32_t> tmp(static_cast<size_t>(bw) * bh);
        for (int y = 0; y < bh; ++y) {
            int y0 = std::min(h - 1, y * 2);
            int y1 = std::min(h - 1, y * 2 + 1);
            for (int x = 0; x < bw; ++x) {
                int x0 = std::min(w - 1, x * 2);
                int x1 = std::min(w - 1, x * 2 + 1);
                uint32_t p00 = backdropRaw_[static_cast<size_t>(y0) * w + x0];
                uint32_t p10 = backdropRaw_[static_cast<size_t>(y0) * w + x1];
                uint32_t p01 = backdropRaw_[static_cast<size_t>(y1) * w + x0];
                uint32_t p11 = backdropRaw_[static_cast<size_t>(y1) * w + x1];
                uint32_t r = (((p00 >> 16) & 255) + ((p10 >> 16) & 255) + ((p01 >> 16) & 255) + ((p11 >> 16) & 255) + 2) >> 2;
                uint32_t g = (((p00 >> 8) & 255)  + ((p10 >> 8) & 255)  + ((p01 >> 8) & 255)  + ((p11 >> 8) & 255)  + 2) >> 2;
                uint32_t b = ((p00 & 255)         + (p10 & 255)         + (p01 & 255)         + (p11 & 255)         + 2) >> 2;
                a[static_cast<size_t>(y) * bw + x] = (0xFFu << 24) | (r << 16) | (g << 8) | b;
            }
        }

        int rad = std::max(5, static_cast<int>(std::lround(9.0 * dpi_)));
        auto blurH = [&](const std::vector<uint32_t>& src, std::vector<uint32_t>& dst, int r) {
            int win = 2 * r + 1;
            for (int y = 0; y < bh; ++y) {
                int row = y * bw;
                int sr = 0, sg = 0, sb = 0;
                for (int k = -r; k <= r; ++k) {
                    uint32_t p = src[row + std::clamp(k, 0, bw - 1)];
                    sr += (p >> 16) & 255; sg += (p >> 8) & 255; sb += p & 255;
                }
                for (int x = 0; x < bw; ++x) {
                    dst[row + x] = (0xFFu << 24) | ((sr / win) << 16) | ((sg / win) << 8) | (sb / win);
                    uint32_t pOut = src[row + std::clamp(x - r, 0, bw - 1)];
                    uint32_t pIn  = src[row + std::clamp(x + r + 1, 0, bw - 1)];
                    sr += static_cast<int>((pIn >> 16) & 255) - static_cast<int>((pOut >> 16) & 255);
                    sg += static_cast<int>((pIn >> 8) & 255)  - static_cast<int>((pOut >> 8) & 255);
                    sb += static_cast<int>(pIn & 255)         - static_cast<int>(pOut & 255);
                }
            }
        };
        auto blurV = [&](const std::vector<uint32_t>& src, std::vector<uint32_t>& dst, int r) {
            int win = 2 * r + 1;
            for (int x = 0; x < bw; ++x) {
                int sr = 0, sg = 0, sb = 0;
                for (int k = -r; k <= r; ++k) {
                    uint32_t p = src[std::clamp(k, 0, bh - 1) * bw + x];
                    sr += (p >> 16) & 255; sg += (p >> 8) & 255; sb += p & 255;
                }
                for (int y = 0; y < bh; ++y) {
                    dst[y * bw + x] = (0xFFu << 24) | ((sr / win) << 16) | ((sg / win) << 8) | (sb / win);
                    uint32_t pOut = src[std::clamp(y - r, 0, bh - 1) * bw + x];
                    uint32_t pIn  = src[std::clamp(y + r + 1, 0, bh - 1) * bw + x];
                    sr += static_cast<int>((pIn >> 16) & 255) - static_cast<int>((pOut >> 16) & 255);
                    sg += static_cast<int>((pIn >> 8) & 255)  - static_cast<int>((pOut >> 8) & 255);
                    sb += static_cast<int>(pIn & 255)         - static_cast<int>(pOut & 255);
                }
            }
        };
        for (int pass = 0; pass < 3; ++pass) {
            blurH(a, tmp, rad);
            blurV(tmp, a, rad);
        }

        // Upsample with bilinear interpolation + Apple vibrancy boost & liquid-glass tint
        backdropGlass_.resize(n);
        for (int y = 0; y < h; ++y) {
            double fy = std::clamp((y - 0.5) * 0.5, 0.0, static_cast<double>(bh - 1));
            int y0 = static_cast<int>(fy), y1 = std::min(bh - 1, y0 + 1);
            double ty = fy - y0;
            for (int x = 0; x < w; ++x) {
                double fx = std::clamp((x - 0.5) * 0.5, 0.0, static_cast<double>(bw - 1));
                int x0 = static_cast<int>(fx), x1 = std::min(bw - 1, x0 + 1);
                double tx = fx - x0;
                auto ch = [&](int shift) {
                    double v00 = (a[static_cast<size_t>(y0) * bw + x0] >> shift) & 255;
                    double v10 = (a[static_cast<size_t>(y0) * bw + x1] >> shift) & 255;
                    double v01 = (a[static_cast<size_t>(y1) * bw + x0] >> shift) & 255;
                    double v11 = (a[static_cast<size_t>(y1) * bw + x1] >> shift) & 255;
                    return (v00 * (1.0 - tx) + v10 * tx) * (1.0 - ty) + (v01 * (1.0 - tx) + v11 * tx) * ty;
                };
                double r = ch(16), g = ch(8), b = ch(0);
                // Vibrancy saturation boost (~1.42x) for luminous Apple Liquid Glass depth
                double lum = 0.299 * r + 0.587 * g + 0.114 * b;
                r = lum + (r - lum) * 1.42;
                g = lum + (g - lum) * 1.42;
                b = lum + (b - lum) * 1.42;
                // Blend subtle tinted glass medium (keep genuine translucency in both Dark & Light!)
                if (darkTheme_) {
                    // Smoky obsidian liquid glass with luminous desktop color bleed-through
                    r = r * 0.56 + 22.0 * 0.44;
                    g = g * 0.56 + 25.0 * 0.44;
                    b = b * 0.56 + 33.0 * 0.44;
                } else {
                    // Crystal frosted water-drop liquid glass (translucent, never flat white paper)
                    r = r * 0.52 + 245.0 * 0.48;
                    g = g * 0.52 + 248.0 * 0.48;
                    b = b * 0.52 + 252.0 * 0.48;
                }
                uint8_t rb = static_cast<uint8_t>(std::clamp(static_cast<int>(r), 0, 255));
                uint8_t gb = static_cast<uint8_t>(std::clamp(static_cast<int>(g), 0, 255));
                uint8_t bb = static_cast<uint8_t>(std::clamp(static_cast<int>(b), 0, 255));
                backdropGlass_[static_cast<size_t>(y) * w + x] = (0xFFu << 24) | (rb << 16) | (gb << 8) | bb;
            }
        }
    }

    bool createBuffers(int w, int h) {
        releaseSurfaceBuffers();
        HDC scr = GetDC(nullptr);
        mainDC_ = CreateCompatibleDC(scr);
        textDC_ = CreateCompatibleDC(scr);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* pMain = nullptr;
        void* pText = nullptr;
        mainDib_ = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &pMain, nullptr, 0);
        textDib_ = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, &pText, nullptr, 0);
        ReleaseDC(nullptr, scr);
        if (!mainDC_ || !textDC_ || !mainDib_ || !textDib_ || !pMain || !pText) {
            releaseSurfaceBuffers();
            return false;
        }
        oldMainBmp_ = SelectObject(mainDC_, mainDib_);
        oldTextBmp_ = SelectObject(textDC_, textDib_);
        mainBits_ = static_cast<uint32_t*>(pMain);
        textBits_ = static_cast<uint32_t*>(pText);
        canvas_.resize(w, h, mainBits_);

        auto mkFont = [&](double dipPt, int weight) -> HFONT {
            return CreateFontW(
                -static_cast<int>(std::lround(dipPt * dpi_)), 0, 0, 0, weight,
                FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        };
        // Use ONLY Microsoft YaHei UI's true native weights (FW_NORMAL=400 & FW_BOLD=700) to avoid
        // GDI synthetic faux-bold smearing and uneven Chinese stroke widths!
        fontTitle_ = mkFont(14.0, FW_BOLD);
        fontSec_   = mkFont(11.0, FW_NORMAL);
        fontBody_  = mkFont(12.0, FW_NORMAL);
        fontPill_  = mkFont(11.5, FW_NORMAL);
        fontPillB_ = mkFont(11.5, FW_BOLD);
        fontCoatE_ = mkFont(10.5, FW_NORMAL);
        fontCoatEB_= mkFont(10.5, FW_BOLD);
        fontSmall_ = mkFont(10.5, FW_NORMAL);
        return true;
    }

    void releaseSurfaceBuffers() {
        auto delFont = [](HFONT& f) { if (f) { DeleteObject(f); f = nullptr; } };
        delFont(fontTitle_); delFont(fontSec_); delFont(fontBody_);
        delFont(fontPill_);  delFont(fontPillB_);
        delFont(fontCoatE_); delFont(fontCoatEB_); delFont(fontSmall_);
        if (mainDC_) {
            if (oldMainBmp_) SelectObject(mainDC_, oldMainBmp_);
            DeleteDC(mainDC_);
            mainDC_ = nullptr;
            oldMainBmp_ = nullptr;
        }
        if (textDC_) {
            if (oldTextBmp_) SelectObject(textDC_, oldTextBmp_);
            DeleteDC(textDC_);
            textDC_ = nullptr;
            oldTextBmp_ = nullptr;
        }
        if (mainDib_) { DeleteObject(mainDib_); mainDib_ = nullptr; }
        if (textDib_) { DeleteObject(textDib_); textDib_ = nullptr; }
        mainBits_ = textBits_ = nullptr;
        canvas_.resize(0, 0, nullptr);
    }

    void releaseBuffers() {
        releaseSurfaceBuffers();
        std::vector<uint32_t>().swap(backdropRaw_);
        std::vector<uint32_t>().swap(backdropGlass_);
    }

    static void traceRoundRect(Canvas2D& c, double x, double y, double w, double h, double r) {
        r = std::min(r, std::min(w, h) * 0.5);
        c.beginPath();
        c.moveTo(x + r, y);
        c.lineTo(x + w - r, y);
        c.arc(x + w - r, y + r, r, -PI * 0.5, 0.0);
        c.lineTo(x + w, y + h - r);
        c.arc(x + w - r, y + h - r, r, 0.0, PI * 0.5);
        c.lineTo(x + r, y + h);
        c.arc(x + r, y + h - r, r, PI * 0.5, PI);
        c.lineTo(x, y + r);
        c.arc(x + r, y + r, r, PI, PI * 1.5);
        c.closePath();
    }

    // Native Windows ClearType text rendered directly onto the actual opaque frosted-glass background
    // so ClearType applies exact gamma-corrected RGB subpixel hinting with uniform stroke weights,
    // then blended back with `col.a` while preserving 0xFF layered-window alpha.
    void drawTextAA(const wchar_t* text, double dipX, double dipY, double dipW, double dipH,
                    HFONT font, RGBA col, UINT alignFlags) {
        if (!text || !text[0] || !textDC_ || !textBits_ || !mainBits_) return;
        int rx0 = std::clamp(static_cast<int>(std::floor(dipX * dpi_)) - 2, 0, physW_);
        int ry0 = std::clamp(static_cast<int>(std::floor(dipY * dpi_)) - 2, 0, physH_);
        int rx1 = std::clamp(static_cast<int>(std::ceil((dipX + dipW) * dpi_)) + 2, 0, physW_);
        int ry1 = std::clamp(static_cast<int>(std::ceil((dipY + dipH) * dpi_)) + 2, 0, physH_);
        if (rx1 <= rx0 || ry1 <= ry0) return;

        // Copy the exact opaque frosted-glass background patch into textBits_ so ClearType blends against real pixels
        for (int y = ry0; y < ry1; ++y) {
            const uint32_t* srcRow = mainBits_ + static_cast<size_t>(y) * physW_;
            uint32_t* dstRow = textBits_ + static_cast<size_t>(y) * physW_;
            for (int x = rx0; x < rx1; ++x) {
                dstRow[x] = srcRow[x] & 0x00FFFFFFu;
            }
        }

        HGDIOBJ oldF = SelectObject(textDC_, font);
        SetBkMode(textDC_, TRANSPARENT);
        SetTextColor(textDC_, RGB(col.r, col.g, col.b));
        RECT rc{
            static_cast<LONG>(std::lround(dipX * dpi_)),
            static_cast<LONG>(std::lround(dipY * dpi_)),
            static_cast<LONG>(std::lround((dipX + dipW) * dpi_)),
            static_cast<LONG>(std::lround((dipY + dipH) * dpi_))
        };
        DrawTextW(textDC_, text, -1, &rc, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | alignFlags);
        SelectObject(textDC_, oldF);
        GdiFlush();

        const uint32_t a = col.a;
        const uint32_t inv = 255u - a;
        for (int y = ry0; y < ry1; ++y) {
            uint32_t* dstRow = mainBits_ + static_cast<size_t>(y) * physW_;
            const uint32_t* txtRow = textBits_ + static_cast<size_t>(y) * physW_;
            for (int x = rx0; x < rx1; ++x) {
                uint32_t orig = dstRow[x];
                if ((orig >> 24) < 255u) continue; // safety: never alter semi-transparent card outer border
                uint32_t txt = txtRow[x];
                if (a >= 255u) {
                    dstRow[x] = 0xFF000000u | (txt & 0x00FFFFFFu);
                } else {
                    uint32_t r = (((txt >> 16) & 255u) * a + ((orig >> 16) & 255u) * inv + 127u) / 255u;
                    uint32_t g = (((txt >> 8)  & 255u) * a + ((orig >> 8)  & 255u) * inv + 127u) / 255u;
                    uint32_t b = ((txt         & 255u) * a + (orig         & 255u) * inv + 127u) / 255u;
                    dstRow[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
                }
            }
        }
    }

    bool isItemSelected(const HitItem& it, const State& st) const {
        switch (it.kind) {
            case ItemKind::SegCoat:   return st.coat == it.val;
            case ItemKind::SegSize:   return st.sizeVal == it.val;
            case ItemKind::SegCursor: return st.cursorStyle == it.val;
            case ItemKind::SegYarn:   return st.yarnMode == it.val;
            case ItemKind::SegFps:    return st.fpsCap == it.val;
            case ItemKind::SegLang:   return st.langMode == it.val;
            case ItemKind::Toggle:
                switch (it.val) {
                    case 0: return st.autoPauseFs;
                    case 1: return st.funAnims;
                    case 2: return st.textFade;
                    case 3: return st.hideCapture;
                    case 4: return st.autoStart;
                    case 5: return st.hissSound;
                }
                return false;
            default: return false;
        }
    }

    void drawCoatDot(Canvas2D& c, double cx, double cy, int coatVal) const {
        // Tiny iconic coat color badge inside each segmented cat button
        constexpr double r = 4.2;
        if (coatVal == 0) { // Black cat (ink + amber dot)
            c.setFillStyle(RGBA::fromHex(0x18181A));
            c.beginPath(); c.arc(cx, cy, r, 0.0, TAU); c.fill();
            c.setFillStyle(RGBA::fromHex(0xEAB73C));
            c.beginPath(); c.arc(cx - 1.3, cy, 1.0, 0.0, TAU); c.arc(cx + 1.3, cy, 1.0, 0.0, TAU); c.fill();
        } else if (coatVal == 1) { // Orange tabby
            c.setFillStyle(RGBA::fromHex(0xEE8E35));
            c.beginPath(); c.arc(cx, cy, r, 0.0, TAU); c.fill();
            c.setStrokeStyle(RGBA::fromHex(0xB85310));
            c.setLineWidth(1.0);
            c.beginPath(); c.moveTo(cx - 2.2, cy - 1.5); c.lineTo(cx + 2.2, cy - 1.5); c.stroke();
        } else if (coatVal == 2) { // Calico (milk white + orange + black ears)
            c.setFillStyle(RGBA::fromHex(0xF0EAE0));
            c.beginPath(); c.arc(cx, cy, r, 0.0, TAU); c.fill();
            c.setFillStyle(RGBA::fromHex(0xEE8E35));
            c.beginPath(); c.arc(cx, cy, r, -PI * 0.5, 0.25); c.lineTo(cx, cy); c.closePath(); c.fill();
            c.setFillStyle(RGBA::fromHex(0x231F1E));
            c.beginPath(); c.arc(cx, cy, r, PI * 0.9, PI * 1.5); c.lineTo(cx, cy); c.closePath(); c.fill();
        } else if (coatVal == 4) { // Maodie (soft sand-apricot round head + dark pupils)
            c.setFillStyle(RGBA::fromHex(0xDDB27B));
            c.beginPath(); c.arc(cx, cy, r, 0.0, TAU); c.fill();
            c.setFillStyle(RGBA::fromHex(0xEFE1CB));
            c.beginPath(); c.arc(cx, cy + 1.5, 2.2, 0.0, TAU); c.fill();
            c.setFillStyle(RGBA::fromHex(0x16110D));
            c.beginPath(); c.arc(cx - 1.4, cy - 0.5, 0.9, 0.0, TAU); c.arc(cx + 1.4, cy - 0.5, 0.9, 0.0, TAU); c.fill();
        } else { // Jianzhou (warm cream + grey-brown saddle)
            c.setFillStyle(RGBA::fromHex(0xF0EAE0));
            c.beginPath(); c.arc(cx, cy, r, 0.0, TAU); c.fill();
            c.setFillStyle(RGBA::fromHex(0x9A8169));
            c.beginPath(); c.arc(cx, cy, r, PI, TAU); c.closePath(); c.fill();
        }
        // Subtle ring so light coats stay crisp on light glass
        c.setStrokeStyle(darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.30) : RGBA::fromFloatAlpha(0, 0, 0, 0.16));
        c.setLineWidth(0.75);
        c.beginPath(); c.arc(cx, cy, r, 0.0, TAU); c.stroke();
    }

    void renderSurface(const State& st) {
        std::memset(mainBits_, 0, static_cast<size_t>(physW_) * physH_ * 4);
        canvas_.resetState();
        canvas_.save();
        canvas_.scale(dpi_, dpi_);

        const double cx = SHADOW_PAD, cy = SHADOW_PAD, cw = CARD_W, ch = cardDipH_;

        // 1) Multi-layer soft floating Apple Liquid Glass ambient drop shadow
        for (int s = 5; s >= 1; --s) {
            double spread = s * 2.4;
            double dy = s * 1.15;
            double alpha = (darkTheme_ ? 0.095 : 0.045) * (6.0 - s) / 5.0;
            canvas_.setFillStyle(RGBA::fromFloatAlpha(0, 0, 0, alpha));
            traceRoundRect(canvas_, cx - spread * 0.5, cy + dy - spread * 0.2, cw + spread, ch + spread * 0.85, CARD_R + spread * 0.35);
            canvas_.fill();
        }

        // 2) Analytic rounded-rect Apple Liquid Glass compositing with curved-edge lens refraction & specular rim
        const double halfW = cw * 0.5, halfH = ch * 0.5;
        const double centerX = cx + halfW, centerY = cy + halfH;
        const double innerWBox = halfW - CARD_R, innerHBox = halfH - CARD_R;
        for (int py = 0; py < physH_; ++py) {
            double dipY = (py + 0.5) / dpi_;
            if (dipY < cy - 1.5 || dipY > cy + ch + 1.5) continue;
            // Subtle Apple liquid-glass top specular dome + bottom internal bounce sheen
            double vNorm = std::clamp((dipY - cy) / std::max(1.0, ch), 0.0, 1.0);
            double topSheen = std::pow(std::max(0.0, 1.0 - vNorm * 3.4), 2.2) * (darkTheme_ ? 0.12 : 0.16);
            double botBounce = std::pow(std::max(0.0, (vNorm - 0.82) / 0.18), 2.0) * (darkTheme_ ? 0.05 : 0.08);
            double sheen = topSheen + botBounce;
            for (int px = 0; px < physW_; ++px) {
                double dipX = (px + 0.5) / dpi_;
                if (dipX < cx - 1.5 || dipX > cx + cw + 1.5) continue;
                // Analytic rounded-rect SDF & outward unit normal for silky edge AA + curved-glass refraction
                double relX = dipX - centerX;
                double relY = dipY - centerY;
                double qx = std::fabs(relX) - innerWBox;
                double qy = std::fabs(relY) - innerHBox;
                double sdf = std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) + std::min(std::max(qx, qy), 0.0) - CARD_R;
                double cov = std::clamp(0.5 - sdf * dpi_, 0.0, 1.0);
                if (cov <= 0.001) continue;

                double distIn = std::max(0.0, -sdf);
                double nx = 0.0, ny = 0.0;
                if (distIn < 16.0) {
                    double sx = (relX >= 0.0) ? 1.0 : -1.0;
                    double sy = (relY >= 0.0) ? 1.0 : -1.0;
                    if (qx > 0.0 && qy > 0.0) {
                        double len = std::hypot(qx, qy);
                        if (len > 1e-6) { nx = sx * qx / len; ny = sy * qy / len; }
                    } else if (qx > qy) {
                        nx = sx;
                    } else {
                        ny = sy;
                    }
                }

                // Subtle curved-edge lens refraction sampling from pre-blurred vibrant backdrop
                int spx = px, spy = py;
                if (distIn < 14.0) {
                    double lens = std::exp(-distIn * 0.28) * 6.0 * dpi_;
                    spx = std::clamp(static_cast<int>(std::lround(px - nx * lens)), 0, physW_ - 1);
                    spy = std::clamp(static_cast<int>(std::lround(py - ny * lens)), 0, physH_ - 1);
                }

                uint32_t gpx = backdropGlass_[static_cast<size_t>(spy) * physW_ + spx];
                double r = (gpx >> 16) & 255;
                double g = (gpx >> 8) & 255;
                double b = gpx & 255;

                // Directional top-left specular caustic + bottom-right internal bounce along the curved glass bevel
                double rimAdd = 0.0;
                if (distIn < 11.0) {
                    double dirSpec   = std::max(0.0, -nx * 0.55 - ny * 0.83);
                    double oppBounce = std::max(0.0,  nx * 0.55 + ny * 0.83);
                    double rimBand   = std::exp(-distIn * 0.78);
                    rimAdd = rimBand * ((darkTheme_ ? 0.25 : 0.32) * dirSpec +
                                        (darkTheme_ ? 0.12 : 0.16) * oppBounce +
                                        (darkTheme_ ? 0.05 : 0.09));
                }
                double addW = (sheen + rimAdd) * 255.0;
                r = std::min(255.0, r + addW);
                g = std::min(255.0, g + addW * (darkTheme_ ? 1.02 : 1.0));
                b = std::min(255.0, b + addW * (darkTheme_ ? 1.08 : 1.01));

                uint32_t sa = static_cast<uint32_t>(std::lround(cov * 255.0));
                uint32_t sr = static_cast<uint32_t>(std::lround(r * cov));
                uint32_t sg = static_cast<uint32_t>(std::lround(g * cov));
                uint32_t sb = static_cast<uint32_t>(std::lround(b * cov));
                uint32_t dst = mainBits_[static_cast<size_t>(py) * physW_ + px];
                uint32_t inv = 255u - sa;
                uint32_t oa = std::min(255u, sa + (((dst >> 24) & 255u) * inv + 127u) / 255u);
                uint32_t or_ = std::min(255u, sr + (((dst >> 16) & 255u) * inv + 127u) / 255u);
                uint32_t og = std::min(255u, sg + (((dst >> 8) & 255u) * inv + 127u) / 255u);
                uint32_t ob = std::min(255u, sb + ((dst & 255u) * inv + 127u) / 255u);
                mainBits_[static_cast<size_t>(py) * physW_ + px] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
            }
        }

        // 3) Double-layer Apple Liquid Glass specular rim stroke
        traceRoundRect(canvas_, cx + 0.65, cy + 0.65, cw - 1.3, ch - 1.3, CARD_R - 0.65);
        canvas_.setStrokeStyle(darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.28)
                                          : RGBA::fromFloatAlpha(255, 255, 255, 0.88));
        canvas_.setLineWidth(1.15);
        canvas_.stroke();
        traceRoundRect(canvas_, cx, cy, cw, ch, CARD_R);
        canvas_.setStrokeStyle(darkTheme_ ? RGBA::fromFloatAlpha(0, 0, 0, 0.38)
                                          : RGBA::fromFloatAlpha(20, 28, 44, 0.14));
        canvas_.setLineWidth(0.85);
        canvas_.stroke();

        // Color palette tuned for crystal legibility on both Dark & Light Liquid Glass
        const RGBA colTextMain  = darkTheme_ ? RGBA::fromFloatAlpha(248, 250, 255, 0.96) : RGBA::fromFloatAlpha(18, 22, 30, 0.92);
        const RGBA colTextMuted = darkTheme_ ? RGBA::fromFloatAlpha(224, 232, 246, 0.66) : RGBA::fromFloatAlpha(38, 46, 60, 0.62);
        const RGBA colTrackBg   = darkTheme_ ? RGBA::fromFloatAlpha(0, 0, 0, 0.26)       : RGBA::fromFloatAlpha(15, 23, 42, 0.075);
        const RGBA colTrackRim  = darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.10) : RGBA::fromFloatAlpha(15, 23, 42, 0.06);
        const RGBA colSelPill   = darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.22) : RGBA::fromFloatAlpha(255, 255, 255, 0.86);
        const RGBA colSelRim    = darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.38) : RGBA::fromFloatAlpha(255, 255, 255, 0.98);
        const RGBA colSelOuter  = darkTheme_ ? RGBA::fromFloatAlpha(0, 0, 0, 0.20)       : RGBA::fromFloatAlpha(15, 23, 42, 0.09);
        const RGBA colHoverPill = darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.12) : RGBA::fromFloatAlpha(255, 255, 255, 0.48);
        const RGBA colDiv       = darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.13) : RGBA::fromFloatAlpha(15, 23, 42, 0.09);
        const RGBA colAccentOn  = RGBA::fromHex(0x34C759); // Apple iOS/macOS vibrant emerald green toggle
        const RGBA colDangerTxt = darkTheme_ ? RGBA::fromHex(0xFF6961) : RGBA::fromHex(0xD93025);

        // 4) Header emblem (tiny cat silhouette badge) + Status pill
        {
            double bx = cx + PAD_X + 10.0;
            double by = headerBarY_ + 11.5;
            // Cute mini black-cat icon inside a luminous glass circle
            canvas_.setFillStyle(darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.17) : RGBA::fromFloatAlpha(255, 255, 255, 0.82));
            canvas_.beginPath(); canvas_.arc(bx, by, 10.2, 0.0, TAU); canvas_.fill();
            canvas_.setStrokeStyle(darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.24) : RGBA::fromFloatAlpha(15, 23, 42, 0.10));
            canvas_.setLineWidth(0.75);
            canvas_.beginPath(); canvas_.arc(bx, by, 10.2, 0.0, TAU); canvas_.stroke();
            canvas_.setFillStyle(RGBA::fromHex(0x161618));
            canvas_.beginPath();
            canvas_.arc(bx, by + 1.4, 5.4, 0.0, TAU);
            canvas_.fill();
            // Pointy ears
            canvas_.beginPath();
            canvas_.moveTo(bx - 5.0, by - 0.2); canvas_.lineTo(bx - 4.2, by - 5.4); canvas_.lineTo(bx - 0.8, by - 2.6); canvas_.closePath();
            canvas_.moveTo(bx + 5.0, by - 0.2); canvas_.lineTo(bx + 4.2, by - 5.4); canvas_.lineTo(bx + 0.8, by - 2.6); canvas_.closePath();
            canvas_.fill();
            // Amber eyes
            canvas_.setFillStyle(RGBA::fromHex(0xF2C23A));
            canvas_.beginPath();
            canvas_.arc(bx - 2.0, by + 1.2, 1.35, 0.0, TAU);
            canvas_.arc(bx + 2.0, by + 1.2, 1.35, 0.0, TAU);
            canvas_.fill();

            // Status pill on top-right
            const bool en = st.isEnglish;
            const wchar_t* stTxt = st.userPaused ? (en ? L"Paused" : L"已暂停")
                                 : st.autoPaused ? (en ? L"Silent" : L"全屏静默")
                                                 : (en ? L"Active" : L"运行中");
            RGBA dotCol = (st.userPaused || st.autoPaused) ? RGBA::fromHex(0xFF9F0A) : RGBA::fromHex(0x30D158);
            double pw = en ? (st.userPaused ? 60.0 : 56.0) : (st.autoPaused ? 68.0 : 56.0);
            double px = cx + cw - PAD_X - pw;
            double py = headerBarY_ + 2.0;
            traceRoundRect(canvas_, px, py, pw, 19.0, 9.5);
            canvas_.setFillStyle(colTrackBg);
            canvas_.fill();
            canvas_.setFillStyle(dotCol);
            canvas_.beginPath(); canvas_.arc(px + 9.5, py + 9.5, 3.0, 0.0, TAU); canvas_.fill();
            drawTextAA(stTxt, px + 15.0, py, pw - 19.0, 19.0, fontSmall_, colTextMuted, DT_CENTER);
            drawTextAA(en ? L"Maodie Cursor" : L"圆头耄耋", cx + PAD_X + 26.0, headerBarY_, 130.0, 23.0, fontTitle_, colTextMain, DT_LEFT);
        }

        // 5) Segmented control background tracks
        for (const auto& tr : tracks_) {
            traceRoundRect(canvas_, tr.x, tr.y, tr.w, tr.h, tr.r);
            canvas_.setFillStyle(colTrackBg);
            canvas_.fill();
            canvas_.setStrokeStyle(colTrackRim);
            canvas_.setLineWidth(0.75);
            canvas_.stroke();
        }

        // 6) Section labels
        for (const auto& hd : headers_) {
            drawTextAA(st.isEnglish ? hd.labelEn : hd.labelZh, hd.x, hd.y, 180.0, 15.0, fontSec_, colTextMuted, DT_LEFT);
        }

        // 7) Hairline glass dividers
        for (double dy : dividers_) {
            double x0 = cx + PAD_X, x1 = cx + cw - PAD_X;
            canvas_.setFillStyle(colDiv);
            canvas_.beginPath();
            canvas_.moveTo(x0, dy);
            canvas_.lineTo(x1, dy);
            canvas_.lineTo(x1, dy + 0.85);
            canvas_.lineTo(x0, dy + 0.85);
            canvas_.closePath();
            canvas_.fill();
        }

        // 8) Interactive items (Segmented pills, iOS toggles, bottom glass buttons)
        for (int i = 0; i < static_cast<int>(items_.size()); ++i) {
            const auto& it = items_[i];
            bool hovered = (i == hoverIdx_);
            bool pressed = (i == pressedIdx_);
            bool sel = isItemSelected(it, st);
            const wchar_t* lbl = st.isEnglish ? it.labelEn : it.labelZh;

            if (it.kind == ItemKind::SegCoat || it.kind == ItemKind::SegSize ||
                it.kind == ItemKind::SegCursor || it.kind == ItemKind::SegYarn ||
                it.kind == ItemKind::SegFps || it.kind == ItemKind::SegLang) {
                const double pillR = it.h * 0.5; // Full capsule segmented pill
                if (sel) {
                    // Soft elevated drop shadow under the active floating glass lens
                    traceRoundRect(canvas_, it.x, it.y + 1.1, it.w, it.h, pillR);
                    canvas_.setFillStyle(RGBA::fromFloatAlpha(0, 0, 0, darkTheme_ ? 0.22 : 0.085));
                    canvas_.fill();
                    // Seamless translucent active capsule
                    traceRoundRect(canvas_, it.x, it.y, it.w, it.h, pillR);
                    canvas_.setFillStyle(colSelPill);
                    canvas_.fill();
                    // Inner specular rim + crisp outer hairline
                    traceRoundRect(canvas_, it.x + 0.45, it.y + 0.45, it.w - 0.9, it.h - 0.9, pillR - 0.45);
                    canvas_.setStrokeStyle(colSelRim);
                    canvas_.setLineWidth(1.0);
                    canvas_.stroke();
                    traceRoundRect(canvas_, it.x, it.y, it.w, it.h, pillR);
                    canvas_.setStrokeStyle(colSelOuter);
                    canvas_.setLineWidth(0.65);
                    canvas_.stroke();
                } else if (hovered || pressed) {
                    traceRoundRect(canvas_, it.x, it.y, it.w, it.h, pillR);
                    canvas_.setFillStyle(colHoverPill);
                    canvas_.fill();
                }

                RGBA txtCol = sel ? colTextMain : colTextMuted;
                if (hovered && !sel) txtCol = colTextMain;
                if (it.kind == ItemKind::SegCoat) {
                    if (st.isEnglish) {
                        drawCoatDot(canvas_, it.x + 9.8, it.y + it.h * 0.5, it.val);
                        drawTextAA(lbl, it.x + 15.6, it.y, it.w - 19.0, it.h, sel ? fontCoatEB_ : fontCoatE_, txtCol, DT_CENTER);
                    } else {
                        drawCoatDot(canvas_, it.x + 18.5, it.y + it.h * 0.5, it.val);
                        drawTextAA(lbl, it.x + 27.2, it.y, it.w - 28.5, it.h, sel ? fontPillB_ : fontPill_, txtCol, DT_LEFT);
                    }
                } else {
                    HFONT pf = (st.isEnglish && it.kind == ItemKind::SegYarn && it.val == 1)
                                   ? (sel ? fontCoatEB_ : fontCoatE_)
                                   : (sel ? fontPillB_ : fontPill_);
                    drawTextAA(lbl, it.x + 3.0, it.y, it.w - 6.0, it.h, pf, txtCol, DT_CENTER);
                }
            } else if (it.kind == ItemKind::Toggle) {
                if (hovered || pressed) {
                    traceRoundRect(canvas_, it.x, it.y + 1.0, it.w, it.h - 2.0, 11.0);
                    canvas_.setFillStyle(colHoverPill);
                    canvas_.fill();
                }
                drawTextAA(lbl, it.x + 6.0, it.y, it.w - 52.0, it.h, fontBody_, colTextMain, DT_LEFT);

                // Smooth pill toggle switch
                const double swW = 34.0, swH = 19.0;
                const double swX = it.x + it.w - swW - 6.0;
                const double swY = it.y + (it.h - swH) * 0.5;
                traceRoundRect(canvas_, swX, swY, swW, swH, swH * 0.5);
                canvas_.setFillStyle(sel ? colAccentOn : (darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.20)
                                                                     : RGBA::fromFloatAlpha(15, 23, 42, 0.16)));
                canvas_.fill();
                // Glossy white thumb knob with soft drop shadow
                double knobR = 7.4;
                double knobX = sel ? (swX + swW - swH * 0.5) : (swX + swH * 0.5);
                double knobY = swY + swH * 0.5;
                canvas_.setFillStyle(RGBA::fromFloatAlpha(0, 0, 0, 0.18));
                canvas_.beginPath(); canvas_.arc(knobX, knobY + 0.9, knobR, 0.0, TAU); canvas_.fill();
                canvas_.setFillStyle(RGBA::fromHex(0xFFFFFF));
                canvas_.beginPath(); canvas_.arc(knobX, knobY, knobR, 0.0, TAU); canvas_.fill();
            } else if (it.kind == ItemKind::QuickAct) {
                const double pillR = 9.0;
                RGBA bg = pressed
                    ? (darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.28) : RGBA::fromFloatAlpha(255, 255, 255, 0.96))
                    : hovered
                    ? (darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.20) : RGBA::fromFloatAlpha(255, 255, 255, 0.86))
                    : (darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.10) : RGBA::fromFloatAlpha(255, 255, 255, 0.58));
                traceRoundRect(canvas_, it.x, it.y, it.w, it.h, pillR);
                canvas_.setFillStyle(bg);
                canvas_.fill();
                traceRoundRect(canvas_, it.x, it.y, it.w, it.h, pillR);
                canvas_.setStrokeStyle(darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, hovered ? 0.30 : 0.14)
                                                  : RGBA::fromFloatAlpha(15, 23, 42, hovered ? 0.16 : 0.08));
                canvas_.setLineWidth(0.75);
                canvas_.stroke();
                drawTextAA(lbl, it.x + 2.0, it.y, it.w - 4.0, it.h, st.isEnglish ? fontCoatE_ : fontPill_,
                           hovered ? colTextMain : colTextMuted, DT_CENTER);
            } else if (it.kind == ItemKind::ActionBtn) {
                const double btnR = it.h * 0.5; // Full capsule button
                RGBA bg = it.destructive
                    ? (darkTheme_
                        ? (hovered ? RGBA::fromFloatAlpha(255, 76, 66, 0.30) : RGBA::fromFloatAlpha(255, 76, 66, 0.16))
                        : (hovered ? RGBA::fromFloatAlpha(255, 232, 230, 0.92) : RGBA::fromFloatAlpha(255, 242, 240, 0.78)))
                    : (hovered ? (darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.24) : RGBA::fromFloatAlpha(255, 255, 255, 0.94))
                               : (darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.15) : RGBA::fromFloatAlpha(255, 255, 255, 0.76)));
                if (pressed) {
                    bg.a = static_cast<uint8_t>(std::min(255, static_cast<int>(bg.a) + 32));
                }
                // Soft button elevation shadow
                traceRoundRect(canvas_, it.x, it.y + 1.2, it.w, it.h, btnR);
                canvas_.setFillStyle(RGBA::fromFloatAlpha(0, 0, 0, darkTheme_ ? 0.18 : 0.07));
                canvas_.fill();
                // Seamless translucent capsule body
                traceRoundRect(canvas_, it.x, it.y, it.w, it.h, btnR);
                canvas_.setFillStyle(bg);
                canvas_.fill();
                // Inner specular rim + crisp outer hairline
                traceRoundRect(canvas_, it.x + 0.5, it.y + 0.5, it.w - 1.0, it.h - 1.0, btnR - 0.5);
                canvas_.setStrokeStyle(it.destructive
                    ? (darkTheme_ ? RGBA::fromFloatAlpha(255, 130, 120, 0.38) : RGBA::fromFloatAlpha(255, 255, 255, 0.90))
                    : (darkTheme_ ? RGBA::fromFloatAlpha(255, 255, 255, 0.30) : RGBA::fromFloatAlpha(255, 255, 255, 0.96)));
                canvas_.setLineWidth(0.95);
                canvas_.stroke();
                traceRoundRect(canvas_, it.x, it.y, it.w, it.h, btnR);
                canvas_.setStrokeStyle(it.destructive ? RGBA::fromFloatAlpha(220, 48, 40, darkTheme_ ? 0.32 : 0.24) : colSelOuter);
                canvas_.setLineWidth(0.75);
                canvas_.stroke();

                const wchar_t* btnLabel = (it.val == 0)
                    ? (st.userPaused ? (st.isEnglish ? L"Resume Cat" : L"恢复猫猫")
                                     : (st.isEnglish ? L"Pause Cat"  : L"暂停猫猫"))
                    : lbl;
                drawTextAA(btnLabel, it.x, it.y, it.w, it.h, fontPillB_, it.destructive ? colDangerTxt : colTextMain, DT_CENTER);
            }
        }

        canvas_.restore();
    }

    void renderAndPresent() {
        if (!hwnd_ || !mainDC_ || !mainBits_ || !getState_) return;
        renderSurface(getState_());
        POINT ptDst{winX_, winY_};
        POINT ptSrc{0, 0};
        SIZE sz{physW_, physH_};
        BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(hwnd_, nullptr, &ptDst, &sz, mainDC_, &ptSrc, 0, &bf, ULW_ALPHA);
    }

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    CmdIds ids_{};
    StateGetter getState_;
    ActionCallback onAction_;
    bool excludeCapture_ = false;

    double dpi_ = 1.0;
    double cardDipH_ = 440.0;
    double totalDipW_ = 332.0;
    double totalDipH_ = 476.0;
    double headerBarY_ = 0.0;
    int winX_ = 0, winY_ = 0;
    int physW_ = 0, physH_ = 0;
    bool darkTheme_ = true;

    std::vector<HitItem> items_;
    std::vector<SectionHeader> headers_;
    std::vector<TrackRect> tracks_;
    std::vector<double> dividers_;
    int hoverIdx_ = -1;
    int pressedIdx_ = -1;
    bool trackingLeave_ = false;
    ULONGLONG dismissedByTrayMs_ = 0;
    ULONGLONG openedMs_ = 0;

    std::vector<uint32_t> backdropRaw_;
    std::vector<uint32_t> backdropGlass_;

    HDC mainDC_ = nullptr, textDC_ = nullptr;
    HBITMAP mainDib_ = nullptr, textDib_ = nullptr;
    HGDIOBJ oldMainBmp_ = nullptr, oldTextBmp_ = nullptr;
    uint32_t* mainBits_ = nullptr;
    uint32_t* textBits_ = nullptr;
    Canvas2D canvas_;

    HFONT fontTitle_ = nullptr, fontSec_ = nullptr, fontBody_ = nullptr;
    HFONT fontPill_ = nullptr, fontPillB_ = nullptr;
    HFONT fontCoatE_ = nullptr, fontCoatEB_ = nullptr, fontSmall_ = nullptr;
};

} // namespace cat
