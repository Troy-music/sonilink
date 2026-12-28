#include "plugin/SonilinkView.h"
#include "plugin/SonilinkEffect.h"
#include "common/SonilinkIds.h"
#include "common/SonilinkProtocol.h"
#include "net/UpdateChecker.h"

#include <commctrl.h>
#include <initguid.h>
#include <oleacc.h>
#include <shellapi.h>
#include <UIAutomation.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "oleacc.lib")

namespace Sonilink {

namespace {

constexpr int kViewWidth  = 540;
constexpr int kViewHeight = 602;
constexpr UINT_PTR kRefreshTimerId = 1001;
constexpr UINT WM_SONILINK_ANNOUNCE = WM_APP + 42;
constexpr UINT WM_SONILINK_UPDATE_RESULT = WM_APP + 43;
constexpr wchar_t kWindowClassName[] = L"SonilinkVST3NativeViewClass";

// Control IDs
enum CtrlId : WORD {
    IDC_BTN_TOGGLE_STREAM = 1001,
    IDC_EDIT_SERVER_ADDR  = 1002,
    IDC_EDIT_PAIRING_CODE = 1003,
    IDC_BTN_COPY_CODE     = 1004,
    IDC_BTN_REGEN_CODE    = 1005,
    IDC_CMB_QUALITY       = 1006,
    IDC_PRG_METER_L       = 1007,
    IDC_PRG_METER_R       = 1008,
    IDC_LST_DEVICES       = 1009,
    IDC_BTN_DISCONNECT    = 1010,
    IDC_CHK_DISCOVERY     = 1011,
    IDC_CHK_LOCAL_ONLY    = 1012,
    IDC_LBL_ANNOUNCEMENT  = 1013,
    IDC_BTN_CHECK_UPDATES = 1014,
};

bool g_classRegistered = false;

} // namespace

std::wstring SonilinkView::utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (needed <= 1) return L"";
    std::wstring out(static_cast<size_t>(needed - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), needed);
    return out;
}

float SonilinkView::linearToDb(float linear) {
    if (linear <= 0.00001f) return -100.0f;
    return 20.0f * std::log10(linear);
}

SonilinkView::SonilinkView(SonilinkEffect* effect)
    : CPluginView(new Steinberg::ViewRect(0, 0, kViewWidth, kViewHeight))
    , m_effect(effect) {}

SonilinkView::~SonilinkView() {
    destroyControls();
}

Steinberg::tresult PLUGIN_API SonilinkView::isPlatformTypeSupported(Steinberg::FIDString type) {
    if (std::strcmp(type, Steinberg::kPlatformTypeHWND) == 0) {
        return Steinberg::kResultTrue;
    }
    return Steinberg::kResultFalse;
}

void SonilinkView::registerWindowClass() {
    if (g_classRegistered) return;

    INITCOMMONCONTROLSEX icex {};
    icex.dwSize = sizeof(icex);
    icex.dwICC = ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS;
    InitCommonControlsEx(&icex);

    WNDCLASSEXW wc {};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = SonilinkView::WindowProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.lpszClassName = kWindowClassName;

    if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
        g_classRegistered = true;
    }
}

Steinberg::tresult PLUGIN_API SonilinkView::attached(void* parent, Steinberg::FIDString type) {
    if (!parent || std::strcmp(type, Steinberg::kPlatformTypeHWND) != 0) {
        return Steinberg::kResultFalse;
    }

    registerWindowClass();

    HWND parentHwnd = static_cast<HWND>(parent);
    m_hwnd = CreateWindowExW(
        WS_EX_CONTROLPARENT,
        kWindowClassName,
        L"Sonilink",
        WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
        0, 0, kViewWidth, kViewHeight,
        parentHwnd,
        nullptr,
        GetModuleHandleW(nullptr),
        this
    );

    if (!m_hwnd) {
        return Steinberg::kResultFalse;
    }

    // Create accessible system-matched fonts
    m_fontRegular = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    m_fontBold = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    m_fontTitle = CreateFontW(-22, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    m_fontCode = CreateFontW(-20, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        FIXED_PITCH | FF_MODERN, L"Consolas");

    createControls();

    // Register thread-safe notification callback from streaming server
    if (m_effect) {
        m_effect->getServer().setNotificationCallback([this](const std::string& msg) {
            {
                std::lock_guard<std::mutex> lock(m_pendingMutex);
                m_pendingAnnouncements.push(msg);
            }
            if (m_hwnd && IsWindow(m_hwnd)) {
                PostMessageW(m_hwnd, WM_SONILINK_ANNOUNCE, 0, 0);
            }
        });
    }

    refreshUI();
    m_timerId = SetTimer(m_hwnd, kRefreshTimerId, 150, nullptr);

    return CPluginView::attached(parent, type);
}

Steinberg::tresult PLUGIN_API SonilinkView::removed() {
    if (m_effect) {
        m_effect->getServer().setNotificationCallback(nullptr);
    }
    destroyControls();
    return CPluginView::removed();
}

void SonilinkView::destroyControls() {
    if (m_hwnd) {
        if (m_timerId) {
            KillTimer(m_hwnd, m_timerId);
            m_timerId = 0;
        }
        DestroyWindow(m_hwnd);
        m_hwnd = nullptr;
    }
    if (m_fontRegular) { DeleteObject(m_fontRegular); m_fontRegular = nullptr; }
    if (m_fontBold)    { DeleteObject(m_fontBold);    m_fontBold = nullptr; }
    if (m_fontTitle)   { DeleteObject(m_fontTitle);   m_fontTitle = nullptr; }
    if (m_fontCode)    { DeleteObject(m_fontCode);    m_fontCode = nullptr; }
}

Steinberg::tresult PLUGIN_API SonilinkView::onSize(Steinberg::ViewRect* newSize) {
    if (newSize && m_hwnd) {
        SetWindowPos(m_hwnd, nullptr, 0, 0,
                     newSize->getWidth(), newSize->getHeight(),
                     SWP_NOZORDER | SWP_NOMOVE);
    }
    return CPluginView::onSize(newSize);
}

Steinberg::tresult PLUGIN_API SonilinkView::getSize(Steinberg::ViewRect* size) {
    if (!size) return Steinberg::kInvalidArgument;
    size->left   = 0;
    size->top    = 0;
    size->right  = kViewWidth;
    size->bottom = kViewHeight;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SonilinkView::onKeyDown(Steinberg::char16 key, Steinberg::int16 /*keyMsg*/, Steinberg::int16 modifiers) {
    // Support Ctrl+Alt shortcuts that do not conflict with REAPER defaults
    const bool ctrl = (modifiers & 2) != 0;
    const bool alt  = (modifiers & 4) != 0;
    if (ctrl && alt && m_effect) {
        if (key == 's' || key == 'S') {
            handleCommand(IDC_BTN_TOGGLE_STREAM, BN_CLICKED);
            return Steinberg::kResultTrue;
        }
        if (key == 'c' || key == 'C') {
            handleCommand(IDC_BTN_COPY_CODE, BN_CLICKED);
            return Steinberg::kResultTrue;
        }
        if (key == 'r' || key == 'R') {
            handleCommand(IDC_BTN_REGEN_CODE, BN_CLICKED);
            return Steinberg::kResultTrue;
        }
    }
    return Steinberg::kResultFalse;
}

void SonilinkView::setControlAccessibleNameAndHelp(HWND ctrl, const wchar_t* name, const wchar_t* help) {
    if (!ctrl) return;
    IAccPropServices* pAcc = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&pAcc))) && pAcc) {
        if (name) {
            pAcc->SetHwndPropStr(ctrl, OBJID_CLIENT, CHILDID_SELF, PROPID_ACC_NAME, name);
        }
        if (help) {
            pAcc->SetHwndPropStr(ctrl, OBJID_CLIENT, CHILDID_SELF, PROPID_ACC_DESCRIPTION, help);
        }
        pAcc->Release();
    }
}

void SonilinkView::setLiveRegionPolite(HWND ctrl) {
    if (!ctrl) return;
    IAccPropServices* pAcc = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&pAcc))) && pAcc) {
        // UIA LiveSetting property = Polite (1)
        // Property GUID: {2299288a-6d9e-4b0b-b7ec-3528f89e04af}
        VARIANT var;
        VariantInit(&var);
        var.vt = VT_I4;
        var.lVal = 1; // Polite
        pAcc->SetHwndProp(ctrl, OBJID_CLIENT, CHILDID_SELF, LiveSetting_Property_GUID, var);
        pAcc->Release();
    }
}

void SonilinkView::createControls() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    auto setFont = [](HWND h, HFONT f) { if (h && f) SendMessageW(h, WM_SETFONT, (WPARAM)f, TRUE); };

    // Header
    m_lblTitle = CreateWindowExW(0, L"STATIC", L"Sonilink",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        16, 12, 220, 28, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_lblTitle, m_fontTitle);

    m_lblStatusBadge = CreateWindowExW(0, L"STATIC", L"Status: Stopped",
        WS_CHILD | WS_VISIBLE | SS_RIGHT,
        280, 18, 240, 22, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_lblStatusBadge, m_fontBold);

    m_lblTagline = CreateWindowExW(0, L"STATIC", L"Your Studio. Your Sound. Anywhere.  |  v1.1.0 by Troy Torres",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        16, 42, 508, 20, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_lblTagline, m_fontRegular);

    // 1. Connection & Pairing group
    m_grpConnection = CreateWindowExW(0, L"BUTTON", L"Connection and Accessible Pairing",
        WS_CHILD | WS_VISIBLE | BS_GROUPBOX,
        14, 70, 512, 150, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_grpConnection, m_fontBold);

    m_btnToggleStream = CreateWindowExW(0, L"BUTTON", L"&Start Streaming (Alt+S)",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        28, 96, 210, 32, m_hwnd, (HMENU)(UINT_PTR)IDC_BTN_TOGGLE_STREAM, hInst, nullptr);
    setFont(m_btnToggleStream, m_fontBold);
    setControlAccessibleNameAndHelp(m_btnToggleStream,
        L"Start Streaming",
        L"Starts or stops the local Wi-Fi audio streaming server without interrupting REAPER playback.");

    m_lblServerAddr = CreateWindowExW(0, L"STATIC", L"Server Address:",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        254, 102, 100, 20, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_lblServerAddr, m_fontRegular);

    m_editServerAddr = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"127.0.0.1:45451",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_READONLY | ES_AUTOHSCROLL,
        356, 99, 156, 24, m_hwnd, (HMENU)(UINT_PTR)IDC_EDIT_SERVER_ADDR, hInst, nullptr);
    setFont(m_editServerAddr, m_fontRegular);
    setControlAccessibleNameAndHelp(m_editServerAddr,
        L"Local Server Address",
        L"Enter this IP address and port manually in the Sonilink mobile app if automatic discovery is unavailable.");

    m_lblPairingCode = CreateWindowExW(0, L"STATIC", L"Pairing Code:",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        28, 145, 96, 22, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_lblPairingCode, m_fontRegular);

    m_editPairingCode = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"000000",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_READONLY | ES_CENTER,
        128, 138, 128, 32, m_hwnd, (HMENU)(UINT_PTR)IDC_EDIT_PAIRING_CODE, hInst, nullptr);
    setFont(m_editPairingCode, m_fontCode);
    setControlAccessibleNameAndHelp(m_editPairingCode,
        L"Pairing Code",
        L"6-digit manual pairing code required to authenticate a mobile device. Expires automatically after 5 minutes.");

    m_btnCopyCode = CreateWindowExW(0, L"BUTTON", L"&Copy Code",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        268, 140, 110, 28, m_hwnd, (HMENU)(UINT_PTR)IDC_BTN_COPY_CODE, hInst, nullptr);
    setFont(m_btnCopyCode, m_fontRegular);
    setControlAccessibleNameAndHelp(m_btnCopyCode,
        L"Copy Pairing Code",
        L"Copies the current 6-digit pairing code to the clipboard.");

    m_btnRegenCode = CreateWindowExW(0, L"BUTTON", L"&Regenerate Code",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        386, 140, 126, 28, m_hwnd, (HMENU)(UINT_PTR)IDC_BTN_REGEN_CODE, hInst, nullptr);
    setFont(m_btnRegenCode, m_fontRegular);
    setControlAccessibleNameAndHelp(m_btnRegenCode,
        L"Regenerate Pairing Code",
        L"Creates a new 6-digit pairing code and resets its 5-minute expiration timer.");

    m_lblCodeExpiry = CreateWindowExW(0, L"STATIC", L"Expires in 5:00",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        28, 184, 480, 20, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_lblCodeExpiry, m_fontRegular);

    // 2. Audio Configuration group
    m_grpAudio = CreateWindowExW(0, L"BUTTON", L"Audio Configuration",
        WS_CHILD | WS_VISIBLE | BS_GROUPBOX,
        14, 228, 512, 66, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_grpAudio, m_fontBold);

    m_lblQuality = CreateWindowExW(0, L"STATIC", L"Streaming &Quality:",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        28, 256, 130, 22, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_lblQuality, m_fontRegular);

    m_cmbQuality = CreateWindowExW(0, L"COMBOBOX", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        162, 252, 348, 160, m_hwnd, (HMENU)(UINT_PTR)IDC_CMB_QUALITY, hInst, nullptr);
    setFont(m_cmbQuality, m_fontRegular);
    SendMessageW(m_cmbQuality, CB_ADDSTRING, 0, (LPARAM)L"Low Bandwidth (24 kHz Mono, ~384 kbps)");
    SendMessageW(m_cmbQuality, CB_ADDSTRING, 0, (LPARAM)L"Standard (48 kHz Stereo, Balanced)");
    SendMessageW(m_cmbQuality, CB_ADDSTRING, 0, (LPARAM)L"High Quality Studio (48 kHz Stereo, Low Latency)");
    SendMessageW(m_cmbQuality, CB_SETCURSEL, 1, 0);
    setControlAccessibleNameAndHelp(m_cmbQuality,
        L"Streaming Quality",
        L"Choose audio streaming quality preset. Low Bandwidth uses less Wi-Fi data; High Quality Studio lowers packet latency.");

    // 3. Monitoring group
    m_grpMonitoring = CreateWindowExW(0, L"BUTTON", L"Monitoring (Transparent Master Passthrough)",
        WS_CHILD | WS_VISIBLE | BS_GROUPBOX,
        14, 302, 512, 82, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_grpMonitoring, m_fontBold);

    m_lblMeterL = CreateWindowExW(0, L"STATIC", L"Input Left:",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        28, 328, 80, 20, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_lblMeterL, m_fontRegular);

    m_prgMeterL = CreateWindowExW(0, PROGRESS_CLASSW, L"Input Level Left",
        WS_CHILD | WS_VISIBLE,
        112, 328, 310, 18, m_hwnd, (HMENU)(UINT_PTR)IDC_PRG_METER_L, hInst, nullptr);
    SendMessageW(m_prgMeterL, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
    setControlAccessibleNameAndHelp(m_prgMeterL,
        L"Input Level Left",
        L"Current peak level of the left master channel entering Sonilink.");

    m_lblMeterLVal = CreateWindowExW(0, L"STATIC", L"-inf dB",
        WS_CHILD | WS_VISIBLE | SS_RIGHT,
        430, 328, 80, 20, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_lblMeterLVal, m_fontRegular);

    m_lblMeterR = CreateWindowExW(0, L"STATIC", L"Input Right:",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        28, 354, 80, 20, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_lblMeterR, m_fontRegular);

    m_prgMeterR = CreateWindowExW(0, PROGRESS_CLASSW, L"Input Level Right",
        WS_CHILD | WS_VISIBLE,
        112, 354, 310, 18, m_hwnd, (HMENU)(UINT_PTR)IDC_PRG_METER_R, hInst, nullptr);
    SendMessageW(m_prgMeterR, PBM_SETRANGE, 0, MAKELPARAM(0, 100));
    setControlAccessibleNameAndHelp(m_prgMeterR,
        L"Input Level Right",
        L"Current peak level of the right master channel entering Sonilink.");

    m_lblMeterRVal = CreateWindowExW(0, L"STATIC", L"-inf dB",
        WS_CHILD | WS_VISIBLE | SS_RIGHT,
        430, 354, 80, 20, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_lblMeterRVal, m_fontRegular);

    // 4. Connected Devices group
    m_grpDevices = CreateWindowExW(0, L"BUTTON", L"Connected Devices",
        WS_CHILD | WS_VISIBLE | BS_GROUPBOX,
        14, 392, 512, 92, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_grpDevices, m_fontBold);

    m_lstDevices = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
        28, 414, 356, 56, m_hwnd, (HMENU)(UINT_PTR)IDC_LST_DEVICES, hInst, nullptr);
    setFont(m_lstDevices, m_fontRegular);
    setControlAccessibleNameAndHelp(m_lstDevices,
        L"Connected Devices",
        L"Lists authenticated mobile devices currently receiving the audio stream.");

    m_btnDisconnect = CreateWindowExW(0, L"BUTTON", L"Disconnect &Selected",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        394, 424, 118, 34, m_hwnd, (HMENU)(UINT_PTR)IDC_BTN_DISCONNECT, hInst, nullptr);
    setFont(m_btnDisconnect, m_fontRegular);
    setControlAccessibleNameAndHelp(m_btnDisconnect,
        L"Disconnect Selected Device",
        L"Disconnects the selected device from the Sonilink audio stream.");

    // 5. Advanced Settings group
    m_grpAdvanced = CreateWindowExW(0, L"BUTTON", L"Advanced Settings & Updates",
        WS_CHILD | WS_VISIBLE | BS_GROUPBOX,
        14, 490, 512, 82, m_hwnd, nullptr, hInst, nullptr);
    setFont(m_grpAdvanced, m_fontBold);

    m_chkDiscovery = CreateWindowExW(0, L"BUTTON", L"Automatic Device &Discovery",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        28, 512, 220, 22, m_hwnd, (HMENU)(UINT_PTR)IDC_CHK_DISCOVERY, hInst, nullptr);
    setFont(m_chkDiscovery, m_fontRegular);
    setControlAccessibleNameAndHelp(m_chkDiscovery,
        L"Automatic Device Discovery",
        L"Broadcasts Sonilink availability on the local Wi-Fi network without exposing the pairing code.");

    m_chkLocalOnly = CreateWindowExW(0, L"BUTTON", L"&Local Network Only (Recommended)",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        262, 512, 250, 22, m_hwnd, (HMENU)(UINT_PTR)IDC_CHK_LOCAL_ONLY, hInst, nullptr);
    setFont(m_chkLocalOnly, m_fontRegular);
    setControlAccessibleNameAndHelp(m_chkLocalOnly,
        L"Local Network Only",
        L"Restricts connections to private local Wi-Fi and LAN addresses for security.");

    m_btnCheckUpdates = CreateWindowExW(0, L"BUTTON", L"Check for &Updates (Alt+U)",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        28, 538, 220, 26, m_hwnd, (HMENU)(UINT_PTR)IDC_BTN_CHECK_UPDATES, hInst, nullptr);
    setFont(m_btnCheckUpdates, m_fontRegular);
    setControlAccessibleNameAndHelp(m_btnCheckUpdates,
        L"Check for Updates",
        L"Checks the official public Sonilink GitHub Releases page for a newer version.");

    // 6. Screen Reader Live Status Line
    m_lblAnnouncement = CreateWindowExW(0, L"STATIC", L"Ready. Press Start Streaming to begin.",
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        16, 576, 508, 20, m_hwnd, (HMENU)(UINT_PTR)IDC_LBL_ANNOUNCEMENT, hInst, nullptr);
    setFont(m_lblAnnouncement, m_fontRegular);
    setControlAccessibleNameAndHelp(m_lblAnnouncement, L"Status Notification", L"Latest Sonilink status message.");
    setLiveRegionPolite(m_lblAnnouncement);
}

void SonilinkView::announceToScreenReader(const std::string& utf8Message) {
    if (utf8Message.empty() || utf8Message == m_lastAnnouncement) return;
    m_lastAnnouncement = utf8Message;

    if (m_lblAnnouncement && IsWindow(m_lblAnnouncement)) {
        std::wstring wide = utf8ToWide(utf8Message);
        SetWindowTextW(m_lblAnnouncement, wide.c_str());
        // Notify NVDA / JAWS / Narrator of the live region text update
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, m_lblAnnouncement, OBJID_CLIENT, CHILDID_SELF);
        NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, m_lblAnnouncement, OBJID_CLIENT, CHILDID_SELF);
    }
}

void SonilinkView::refreshUI() {
    if (!m_effect || !m_hwnd) return;
    ServerStatusSnapshot snap = m_effect->getServer().getStatus();

    if (snap.running != m_lastRunning || m_lastPairingCode.empty()) {
        m_lastRunning = snap.running;
        SetWindowTextW(m_lblStatusBadge, snap.running ? L"Status: Streaming" : L"Status: Stopped");
        SetWindowTextW(m_btnToggleStream,
            snap.running ? L"&Stop Streaming (Alt+S)" : L"&Start Streaming (Alt+S)");
        setControlAccessibleNameAndHelp(m_btnToggleStream,
            snap.running ? L"Stop Streaming" : L"Start Streaming",
            L"Starts or stops the local Wi-Fi audio streaming server without interrupting REAPER playback.");
    }

    std::string addr = snap.localIpAddress + ":" + std::to_string(snap.controlPort);
    std::wstring wAddr = utf8ToWide(addr);
    SetWindowTextW(m_editServerAddr, wAddr.c_str());

    if (snap.pairingCode != m_lastPairingCode) {
        m_lastPairingCode = snap.pairingCode;
        std::wstring wCode = utf8ToWide(snap.pairingCode);
        SetWindowTextW(m_editPairingCode, wCode.c_str());
    }

    wchar_t expiryBuf[128];
    if (snap.pairingLockedOut) {
        swprintf_s(expiryBuf, L"Pairing temporarily locked (%d seconds remaining)", snap.lockoutRemainingSec);
    } else if (snap.pairingCodeExpired) {
        swprintf_s(expiryBuf, L"Pairing code expired — click Regenerate Code");
    } else {
        int mins = snap.pairingCodeRemainingSec / 60;
        int secs = snap.pairingCodeRemainingSec % 60;
        swprintf_s(expiryBuf, L"Code expires in %d:%02d  |  Active clients: %zu", mins, secs, snap.clients.size());
    }
    SetWindowTextW(m_lblCodeExpiry, expiryBuf);

    // Quality combo selection
    int qIdx = static_cast<int>(snap.quality);
    if (SendMessageW(m_cmbQuality, CB_GETCURSEL, 0, 0) != qIdx) {
        SendMessageW(m_cmbQuality, CB_SETCURSEL, qIdx, 0);
    }

    // Checkboxes
    SendMessageW(m_chkDiscovery, BM_SETCHECK, snap.discoveryEnabled ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(m_chkLocalOnly, BM_SETCHECK, snap.localOnly ? BST_CHECKED : BST_UNCHECKED, 0);

    // Connected devices list (only rebuild if changed to preserve keyboard selection)
    bool listChanged = (snap.clients.size() != m_displayedClientTokens.size());
    if (!listChanged) {
        for (size_t i = 0; i < snap.clients.size(); ++i) {
            if (snap.clients[i].tokenId != m_displayedClientTokens[i]) {
                listChanged = true;
                break;
            }
        }
    }
    if (listChanged) {
        int prevSel = static_cast<int>(SendMessageW(m_lstDevices, LB_GETCURSEL, 0, 0));
        SendMessageW(m_lstDevices, LB_RESETCONTENT, 0, 0);
        m_displayedClientTokens.clear();

        if (snap.clients.empty()) {
            SendMessageW(m_lstDevices, LB_ADDSTRING, 0, (LPARAM)L"(No devices connected)");
            EnableWindow(m_btnDisconnect, FALSE);
        } else {
            for (const auto& c : snap.clients) {
                std::string row = c.deviceName + " (" + c.ipAddress + ", connected " + c.connectedAt + ")";
                std::wstring wRow = utf8ToWide(row);
                SendMessageW(m_lstDevices, LB_ADDSTRING, 0, (LPARAM)wRow.c_str());
                m_displayedClientTokens.push_back(c.tokenId);
            }
            if (prevSel >= 0 && prevSel < static_cast<int>(snap.clients.size())) {
                SendMessageW(m_lstDevices, LB_SETCURSEL, prevSel, 0);
            } else {
                SendMessageW(m_lstDevices, LB_SETCURSEL, 0, 0);
            }
            EnableWindow(m_btnDisconnect, TRUE);
        }
    }

    updateMeterAndStatus();
}

void SonilinkView::updateMeterAndStatus() {
    if (!m_effect) return;
    float pL = m_effect->getPeakLevelL();
    float pR = m_effect->getPeakLevelR();
    float dbL = linearToDb(pL);
    float dbR = linearToDb(pR);

    int posL = std::clamp(static_cast<int>((dbL + 60.0f) * (100.0f / 60.0f)), 0, 100);
    int posR = std::clamp(static_cast<int>((dbR + 60.0f) * (100.0f / 60.0f)), 0, 100);

    SendMessageW(m_prgMeterL, PBM_SETPOS, posL, 0);
    SendMessageW(m_prgMeterR, PBM_SETPOS, posR, 0);

    wchar_t buf[32];
    if (dbL <= -90.0f) swprintf_s(buf, L"-inf dB");
    else swprintf_s(buf, L"%.1f dB", dbL);
    SetWindowTextW(m_lblMeterLVal, buf);

    if (dbR <= -90.0f) swprintf_s(buf, L"-inf dB");
    else swprintf_s(buf, L"%.1f dB", dbR);
    SetWindowTextW(m_lblMeterRVal, buf);
}

void SonilinkView::copyPairingCodeToClipboard() {
    if (!m_effect) return;
    std::string code = m_effect->getServer().getStatus().pairingCode;
    std::wstring wCode = utf8ToWide(code);

    if (OpenClipboard(m_hwnd)) {
        EmptyClipboard();
        size_t bytes = (wCode.size() + 1) * sizeof(wchar_t);
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (hMem) {
            void* dst = GlobalLock(hMem);
            if (dst) {
                std::memcpy(dst, wCode.c_str(), bytes);
                GlobalUnlock(hMem);
                SetClipboardData(CF_UNICODETEXT, hMem);
            }
        }
        CloseClipboard();
        m_lastAnnouncement.clear();
        announceToScreenReader("Pairing code copied to clipboard");
    }
}

void SonilinkView::disconnectSelectedClient() {
    if (!m_effect || m_displayedClientTokens.empty()) return;
    int sel = static_cast<int>(SendMessageW(m_lstDevices, LB_GETCURSEL, 0, 0));
    if (sel >= 0 && sel < static_cast<int>(m_displayedClientTokens.size())) {
        m_effect->getServer().disconnectClient(m_displayedClientTokens[sel]);
        refreshUI();
    }
}

void SonilinkView::handleCommand(WORD ctrlId, WORD notifyCode) {
    if (!m_effect) return;

    switch (ctrlId) {
        case IDC_BTN_TOGGLE_STREAM:
            if (notifyCode == BN_CLICKED) {
                bool running = m_effect->getServer().isRunning();
                m_effect->setStreamingEnabledFromUI(!running);
                refreshUI();
            }
            break;

        case IDC_BTN_COPY_CODE:
            if (notifyCode == BN_CLICKED) {
                copyPairingCodeToClipboard();
            }
            break;

        case IDC_BTN_REGEN_CODE:
            if (notifyCode == BN_CLICKED) {
                m_effect->getServer().regeneratePairingCode(true);
                refreshUI();
            }
            break;

        case IDC_CMB_QUALITY:
            if (notifyCode == CBN_SELCHANGE) {
                int sel = static_cast<int>(SendMessageW(m_cmbQuality, CB_GETCURSEL, 0, 0));
                if (sel >= 0 && sel <= 2) {
                    m_effect->setQualityPresetFromUI(static_cast<QualityPreset>(sel));
                }
            }
            break;

        case IDC_BTN_DISCONNECT:
            if (notifyCode == BN_CLICKED) {
                disconnectSelectedClient();
            }
            break;

        case IDC_CHK_DISCOVERY:
            if (notifyCode == BN_CLICKED) {
                bool checked = (SendMessageW(m_chkDiscovery, BM_GETCHECK, 0, 0) == BST_CHECKED);
                m_effect->setDiscoveryEnabledFromUI(checked);
            }
            break;

        case IDC_CHK_LOCAL_ONLY:
            if (notifyCode == BN_CLICKED) {
                bool checked = (SendMessageW(m_chkLocalOnly, BM_GETCHECK, 0, 0) == BST_CHECKED);
                m_effect->setLocalOnlyFromUI(checked);
            }
            break;

        case IDC_BTN_CHECK_UPDATES:
            if (notifyCode == BN_CLICKED) {
                checkForUpdates();
            }
            break;

        default:
            break;
    }
}

void SonilinkView::checkForUpdates() {
    if (m_btnCheckUpdates) EnableWindow(m_btnCheckUpdates, FALSE);
    m_lastAnnouncement.clear();
    announceToScreenReader("Checking for updates...");

    HWND targetHwnd = m_hwnd;
    UpdateChecker::checkAsync(kPluginVersion, [targetHwnd](const UpdateCheckResult& res) {
        if (!targetHwnd || !IsWindow(targetHwnd)) return;
        auto* copy = new UpdateCheckResult(res);
        PostMessageW(targetHwnd, WM_SONILINK_UPDATE_RESULT, 0, reinterpret_cast<LPARAM>(copy));
    });
}

LRESULT CALLBACK SonilinkView::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SonilinkView* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<SonilinkView*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<SonilinkView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        switch (msg) {
            case WM_COMMAND:
                self->handleCommand(LOWORD(wParam), HIWORD(wParam));
                return 0;

            case WM_TIMER:
                if (wParam == kRefreshTimerId) {
                    self->refreshUI();
                }
                return 0;

            case WM_SONILINK_ANNOUNCE: {
                std::string msgToSpeak;
                {
                    std::lock_guard<std::mutex> lock(self->m_pendingMutex);
                    if (!self->m_pendingAnnouncements.empty()) {
                        msgToSpeak = std::move(self->m_pendingAnnouncements.front());
                        self->m_pendingAnnouncements.pop();
                    }
                }
                if (!msgToSpeak.empty()) {
                    self->announceToScreenReader(msgToSpeak);
                }
                return 0;
            }

            case WM_SONILINK_UPDATE_RESULT: {
                auto* res = reinterpret_cast<UpdateCheckResult*>(lParam);
                if (self->m_btnCheckUpdates) EnableWindow(self->m_btnCheckUpdates, TRUE);
                if (res) {
                    self->m_lastAnnouncement.clear();
                    if (!res->success) {
                        self->announceToScreenReader(res->errorMessage);
                    } else if (res->updateAvailable) {
                        std::string msg = "Sonilink update available: version " + res->latestVersion +
                                          " (you have " + res->currentVersion + ").";
                        self->announceToScreenReader(msg);
                        std::wstring prompt = utf8ToWide(
                            msg + "\n\nWould you like to open the download page in your browser?");
                        if (MessageBoxW(hwnd, prompt.c_str(), L"Sonilink Update Available",
                                        MB_YESNO | MB_ICONINFORMATION) == IDYES) {
                            std::string openUrl = res->installerUrl.empty() ? res->releaseUrl : res->installerUrl;
                            std::wstring wUrl = utf8ToWide(openUrl);
                            ShellExecuteW(hwnd, L"open", wUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        }
                    } else {
                        self->announceToScreenReader(
                            "Sonilink is up to date (version " + res->currentVersion + ").");
                    }
                    delete res;
                }
                return 0;
            }

            case WM_CTLCOLORSTATIC: {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                SetBkColor(hdc, GetSysColor(COLOR_BTNFACE));
                SetTextColor(hdc, GetSysColor(COLOR_WINDOWTEXT));
                return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
            }
        }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace Sonilink
