const { app, BrowserWindow } = require('electron')
const path = require('path')
const url = require('url')
const { registerIpcHandlers } = require('./ipc-handlers')

const DEV_SERVER_ORIGIN = 'http://localhost:5173'

function isAllowedNavigation(targetUrl, isDev, rendererFileUrl) {
  try {
    const parsed = new URL(targetUrl)
    if (isDev) {
      return parsed.origin === DEV_SERVER_ORIGIN
    }
    return parsed.protocol === 'file:' && parsed.href.split('#')[0] === rendererFileUrl
  } catch {
    return false
  }
}

function createWindow() {
  const isDev = !app.isPackaged
  const rendererFileUrl = url.pathToFileURL(path.join(__dirname, '../renderer/index.html')).href

  const mainWindow = new BrowserWindow({
    width: 1200,
    height: 800,
    webPreferences: {
      preload: path.join(__dirname, '../preload/index.js'),
      contextIsolation: true,
      nodeIntegration: false,
      sandbox: true,
      webSecurity: true,
      allowRunningInsecureContent: false,
      nodeIntegrationInWorker: false,
      nodeIntegrationInSubFrames: false,
      webviewTag: false,
      navigateOnDragDrop: false
    }
  })

  // Prevent untrusted origins from opening new windows or navigating the privileged BrowserWindow
  mainWindow.webContents.setWindowOpenHandler(() => ({ action: 'deny' }))
  mainWindow.webContents.on('will-navigate', (event, targetUrl) => {
    if (!isAllowedNavigation(targetUrl, isDev, rendererFileUrl)) {
      event.preventDefault()
    }
  })
  mainWindow.webContents.on('will-redirect', (event, targetUrl) => {
    if (!isAllowedNavigation(targetUrl, isDev, rendererFileUrl)) {
      event.preventDefault()
    }
  })

  // Load the app
  if (isDev) {
    mainWindow.loadURL(DEV_SERVER_ORIGIN)
    mainWindow.webContents.openDevTools()
  } else {
    mainWindow.loadURL(rendererFileUrl)
  }
}

app.whenReady().then(() => {
  registerIpcHandlers()
  createWindow()

  app.on('activate', () => {
    if (BrowserWindow.getAllWindows().length === 0) {
      createWindow()
    }
  })
})

app.on('window-all-closed', () => {
  if (process.platform !== 'darwin') {
    app.quit()
  }
})
