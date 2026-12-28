========================================================================
  SONILINK - User Guide
  "Your Studio. Your Sound. Anywhere."
  Developer: Troy Torres
  Version:   1.2.0
  Website:   https://github.com/Troy-music/sonilink
  License:   Open Source (MIT License)
========================================================================

WHAT IS SONILINK?
-----------------
Sonilink lets you listen to your REAPER Master Track wirelessly on your
Android phone or tablet over your home or studio Wi-Fi network.

It was built from the ground up to be simple, fast, and completely
usable by blind and visually impaired musicians using screen readers
(NVDA on Windows and TalkBack on Android). No QR codes are ever needed.

Your REAPER audio stays completely untouched — Sonilink never changes,
delays, or interrupts your master output.


1. HOW TO INSTALL
-----------------
On Windows (REAPER Plugin):
  1. Run Sonilink-VST3-Setup-1.2.0-x64.exe.
  2. Click Next to install Sonilink into your VST3 plugins folder.
     (The installer also allows Sonilink on your private home Wi-Fi
     network so your phone can find your computer.)
  3. Open REAPER and rescan your plugins if needed
     (Options > Preferences > Plug-ins > VST > Re-scan).

On Android (Companion App):
  1. Copy Sonilink-Android-1.2.0-release-signed.apk to your phone.
  2. Open the file and tap Install.
  3. Make sure your phone is connected to the SAME Wi-Fi network as
     your Windows computer.


2. HOW TO USE SONILINK
----------------------
In REAPER:
  1. Add Sonilink as an effect on the Master Track.
  2. Open the Sonilink window.
  3. Press "Start Streaming" (or Alt+S).
  4. You will see (and NVDA will announce) your 6-digit Pairing Code
     and your computer's local IP address.

On Your Android Phone:
  1. Open the Sonilink app. It opens straight to the connection screen
     and automatically scans your Wi-Fi for your computer.
  2. Tap your studio name from the Discovered Studios list
     (or type your computer's IP address manually if you prefer).
  3. Type the 6-digit Pairing Code shown in REAPER.
  4. Tap Connect. You will immediately hear your REAPER Master Track!

Tip: For security, pairing codes expire after 5 minutes. If a code
expires, click "Regenerate Code" (or Alt+R) in REAPER to get a fresh
code. You can also connect multiple phones or tablets at the same time.


3. STREAMING QUALITY OPTIONS
----------------------------
  - Low Bandwidth:       Best for weaker Wi-Fi signals (mono, uses very
                         little bandwidth).
  - Standard (Default):  Balanced stereo audio for everyday monitoring.
  - High Quality Studio: Stereo audio with the lowest possible delay.


4. KEYBOARD SHORTCUTS (INSIDE SONILINK FOR WINDOWS)
---------------------------------------------------
These shortcuts are designed not to conflict with REAPER:
  Tab / Shift+Tab         Move between controls
  Alt+S or Ctrl+Alt+S     Start or Stop Streaming
  Alt+C or Ctrl+Alt+C     Copy the 6-digit Pairing Code
  Alt+R or Ctrl+Alt+R     Generate a new Pairing Code
  Alt+Q                   Choose Streaming Quality
  Alt+K                   Disconnect the selected device
  Alt+D                   Turn Automatic Device Discovery on or off
  Alt+L                   Turn Local Network Only protection on or off
  Alt+U                   Check for Updates


5. CHECKING FOR UPDATES
-----------------------
Both the Windows plugin and the Android app have a built-in update
checker that checks the official public Sonilink GitHub Releases page.

  - On Windows: Click "Check for Updates" (or press Alt+U) in Sonilink.
  - On Android: Tap "Check for Updates" at the bottom of the screen.

If a newer version is available, you will be notified clearly and given
the option to open the download page right away. Updates are never forced.


6. PRIVACY & SECURITY
---------------------
  - Sonilink works strictly on your local Wi-Fi network — no internet
    connection is needed for streaming.
  - Your pairing code is never broadcast over the network.
  - Only devices that enter the valid 6-digit pairing code can listen.
  - Unwanted devices can be disconnected at any time from the
    Connected Devices list.


7. NEED HELP OR WANT TO CONTRIBUTE?
-----------------------------------
Sonilink is free and open source under the MIT License.
  Developer: Troy Torres
  GitHub:    https://github.com/Troy-music/sonilink

Thank you for using Sonilink!
========================================================================
