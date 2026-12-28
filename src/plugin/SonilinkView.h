#pragma once

#include "public.sdk/source/vst/vsteditcontroller.h"
#include "pluginterfaces/gui/iplugview.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <mutex>
#include <queue>
#include <string>
#include <vector>

namespace Sonilink {

class SonilinkEffect;

class SonilinkView : public Steinberg::CPluginView {
public:
    explicit SonilinkView(SonilinkEffect* effect);
    ~SonilinkView() override;

    // IPlugView
    Steinberg::tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API attached(void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API removed() SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API onSize(Steinberg::ViewRect* newSize) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API getSize(Steinberg::ViewRect* size) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canResize() SMTG_OVERRIDE { return Steinberg::kResultFalse; }
    Steinberg::tresult PLUGIN_API onKeyDown(Steinberg::char16 key, Steinberg::int16 keyMsg, Steinberg::int16 modifiers) SMTG_OVERRIDE;

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static void registerWindowClass();

    void createControls();
    void destroyControls();
    void refreshUI();
    void announceToScreenReader(const std::string& utf8Message);
    void setControlAccessibleNameAndHelp(HWND ctrl, const wchar_t* name, const wchar_t* help);
    void setLiveRegionPolite(HWND ctrl);
    void handleCommand(WORD ctrlId, WORD notifyCode);
    void copyPairingCodeToClipboard();
    void disconnectSelectedClient();
    void checkForUpdates();
    void updateMeterAndStatus();

    static std::wstring utf8ToWide(const std::string& s);
    static float linearToDb(float linear);

    SonilinkEffect* m_effect = nullptr;
    HWND m_hwnd = nullptr;
    HFONT m_fontRegular = nullptr;
    HFONT m_fontBold = nullptr;
    HFONT m_fontTitle = nullptr;
    HFONT m_fontCode = nullptr;
    UINT_PTR m_timerId = 0;

    // Child controls (all standard native Win32 controls for full NVDA / MSAA / UIA support)
    HWND m_lblTitle = nullptr;
    HWND m_lblTagline = nullptr;
    HWND m_lblStatusBadge = nullptr;

    HWND m_grpConnection = nullptr;
    HWND m_btnToggleStream = nullptr;
    HWND m_lblServerAddr = nullptr;
    HWND m_editServerAddr = nullptr;
    HWND m_lblPairingCode = nullptr;
    HWND m_editPairingCode = nullptr;
    HWND m_lblCodeExpiry = nullptr;
    HWND m_btnCopyCode = nullptr;
    HWND m_btnRegenCode = nullptr;

    HWND m_grpAudio = nullptr;
    HWND m_lblQuality = nullptr;
    HWND m_cmbQuality = nullptr;

    HWND m_grpMonitoring = nullptr;
    HWND m_lblMeterL = nullptr;
    HWND m_prgMeterL = nullptr;
    HWND m_lblMeterLVal = nullptr;
    HWND m_lblMeterR = nullptr;
    HWND m_prgMeterR = nullptr;
    HWND m_lblMeterRVal = nullptr;

    HWND m_grpDevices = nullptr;
    HWND m_lstDevices = nullptr;
    HWND m_btnDisconnect = nullptr;

    HWND m_grpAdvanced = nullptr;
    HWND m_chkDiscovery = nullptr;
    HWND m_chkLocalOnly = nullptr;
    HWND m_btnCheckUpdates = nullptr;

    HWND m_lblAnnouncement = nullptr;

    // Cached state to prevent redundant updates/announcements
    bool m_lastRunning = false;
    std::string m_lastPairingCode;
    std::string m_lastAnnouncement;
    std::vector<uint32_t> m_displayedClientTokens;

    std::mutex m_pendingMutex;
    std::queue<std::string> m_pendingAnnouncements;
};

} // namespace Sonilink
