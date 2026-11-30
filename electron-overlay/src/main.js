// Overlay window: fully interactive, but hidden from the taskbar / Alt+Tab / Task Manager
// "Apps" list, floats above other windows, follows the user across workspaces/desktops, and
// is excluded from most screen-recording and screenshot tools (e.g. so it never shows up in
// an OBS / screen-share capture of the desktop).
'use strict';

const { app, BrowserWindow } = require('electron');
const path = require('path');

let win = null;

function applyOverlayBehaviors(win) {
  // Always on top, above nearly everything else (uses the highest standard macOS window level
  // short of true screen-saver windows; on Windows/Linux this just means "always on top").
  win.setAlwaysOnTop(true, 'screen-saver');

  // Keep the window visible when the user switches virtual desktops/Spaces, including when
  // another window is fullscreen.
  win.setVisibleOnAllWorkspaces(true, { visibleOnFullScreen: true });

  // Exclude the window's contents from most screen-capture APIs (screen recording, screenshot
  // tools, remote-desktop/screen-share capture of the desktop).
  win.setContentProtection(true);

  // Re-apply skip-taskbar every time the window becomes visible again. On some platforms this
  // flag can be dropped by the OS when a window is shown/restored, so we reassert it here.
  win.setSkipTaskbar(true);
}

function createWindow() {
  win = new BrowserWindow({
    width: 420,
    height: 280,
    show: false,
    frame: true,
    resizable: true,
    skipTaskbar: true, // hide from the taskbar / Alt+Tab / Task Manager "Apps" list at creation time
    webPreferences: {
      contextIsolation: true,
      nodeIntegration: false,
    },
  });

  // Re-assert the hidden-from-taskbar state whenever the window is (re)shown or restored from
  // being minimized. Covers: initial show, show() after hide(), and restore() after minimize().
  win.on('show', () => win.setSkipTaskbar(true));
  win.on('restore', () => win.setSkipTaskbar(true));

  applyOverlayBehaviors(win);

  win.loadFile(path.join(__dirname, 'index.html'));

  win.once('ready-to-show', () => {
    win.show();
  });

  win.on('closed', () => {
    win = null;
  });
}

app.whenReady().then(createWindow);

// Keep the process alive and fully functional even with no windows open (standard behavior on
// macOS; explicit here so the app does not quit on all platforms when the overlay is hidden).
app.on('window-all-closed', () => {
  // Intentionally do not quit: the overlay is meant to persist. Recreate it if needed.
  if (BrowserWindow.getAllWindows().length === 0) {
    createWindow();
  }
});

app.on('activate', () => {
  if (BrowserWindow.getAllWindows().length === 0) {
    createWindow();
  }
});
