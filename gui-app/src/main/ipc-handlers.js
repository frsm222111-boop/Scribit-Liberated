const { ipcMain, dialog, shell, app } = require('electron')
const crypto = require('crypto')
const fs = require('fs').promises
const net = require('net')
const os = require('os')
const path = require('path')
const { uploadAllFirmware, uploadFirmware } = require('./espota-runner')
const { convertSvgToGcode } = require('./python-runner')
const axios = require('axios')

// Device settings storage (synced from renderer localStorage)
let deviceSettings = {
  ipAddress: '192.168.240.1',
  otaPort: 3232,
  apiPort: 8888
}

// Track files explicitly approved by main-process actions (file picker, bundled samples, generated gcode)
const approvedReadPaths = new Set()
const tempDirsToClean = new Set()
const MAX_READ_FILE_BYTES = 10 * 1024 * 1024 // 10 MB

const ALLOWED_EXTERNAL_HOSTS = new Set([
  'www.unbrickit.com',
  'unbrickit.com',
  'ko-fi.com',
  'github.com'
])

const deviceHttp = axios.create({
  maxRedirects: 0,
  proxy: false,
  maxContentLength: 2 * 1024 * 1024,
  maxBodyLength: 10 * 1024 * 1024
})

function isPrivateOrLinkLocalIPv4(ip) {
  if (typeof ip !== 'string' || !net.isIPv4(ip)) {
    return false
  }
  const parts = ip.split('.').map(Number)
  if (parts.some((n) => !Number.isInteger(n) || n < 0 || n > 255)) {
    return false
  }
  const [a, b, c, d] = parts
  // Block cloud instance metadata endpoint explicitly
  if (a === 169 && b === 254 && c === 169 && d === 254) {
    return false
  }
  if (a === 10) return true
  if (a === 172 && b >= 16 && b <= 31) return true
  if (a === 192 && b === 168) return true
  if (a === 169 && b === 254) return true
  return false
}

function isValidPort(port) {
  const num = Number(port)
  return Number.isInteger(num) && num >= 1 && num <= 65535
}

function buildDeviceUrl(pathname) {
  if (!isPrivateOrLinkLocalIPv4(deviceSettings.ipAddress) || !isValidPort(deviceSettings.apiPort)) {
    throw new Error('Invalid device IP address or API port')
  }
  return new URL(pathname, `http://${deviceSettings.ipAddress}:${deviceSettings.apiPort}`).toString()
}

function sanitizeUploadOptionsForLog(options) {
  if (!options || typeof options !== 'object') return {}
  const { password, ...rest } = options
  return { ...rest, password: password ? '[REDACTED]' : '' }
}

async function cleanupTempDirs() {
  for (const dir of tempDirsToClean) {
    try {
      await fs.rm(dir, { recursive: true, force: true })
    } catch {
      // ignore cleanup failures on shutdown
    }
  }
  tempDirsToClean.clear()
}

app.on('before-quit', () => {
  cleanupTempDirs()
})

/**
 * Register all IPC handlers
 */
function registerIpcHandlers() {
  // Get device settings
  ipcMain.handle('get-device-settings', async () => {
    return { ...deviceSettings }
  })

  // Set device settings (strictly validate keys, IPv4 range, and ports)
  ipcMain.handle('set-device-settings', async (event, settings) => {
    if (!settings || typeof settings !== 'object') {
      return { success: false, error: 'Invalid settings object' }
    }

    const nextSettings = { ...deviceSettings }

    if (settings.ipAddress !== undefined) {
      const ip = String(settings.ipAddress).trim()
      if (!isPrivateOrLinkLocalIPv4(ip)) {
        return { success: false, error: 'IP address must be a valid private/link-local IPv4 address' }
      }
      nextSettings.ipAddress = ip
    }
    if (settings.otaPort !== undefined) {
      if (!isValidPort(settings.otaPort)) {
        return { success: false, error: 'Invalid OTA port' }
      }
      nextSettings.otaPort = Number(settings.otaPort)
    }
    if (settings.apiPort !== undefined) {
      if (!isValidPort(settings.apiPort)) {
        return { success: false, error: 'Invalid API port' }
      }
      nextSettings.apiPort = Number(settings.apiPort)
    }

    deviceSettings = nextSettings
    return { success: true }
  })

  // Check if device is reachable
  // Any HTTP response (including 404) means we're connected
  ipcMain.handle('check-device-connection', async () => {
    try {
      await deviceHttp.get(buildDeviceUrl('/'), {
        timeout: 2000,
        validateStatus: () => true // Accept any HTTP status code
      })
      return { success: true, connected: true }
    } catch (error) {
      // Network error (timeout, connection refused, etc.)
      return { success: true, connected: false }
    }
  })

  // Firmware upload handler (all files)
  ipcMain.handle('upload-firmware', async (event, options = {}) => {
    console.log('IPC: upload-firmware called with options:', sanitizeUploadOptionsForLog(options))
    try {
      const espIp = options.espIp || deviceSettings.ipAddress
      if (!isPrivateOrLinkLocalIPv4(espIp)) {
        return { success: false, error: 'Invalid target device IP address' }
      }
      const result = await uploadAllFirmware(
        {
          espIp,
          espPort: deviceSettings.otaPort,
          hostIp: options.hostIp,
          password: options.password
        },
        (progress) => {
          event.sender.send('firmware-upload-progress', progress)
        }
      )
      console.log('Upload completed:', { success: result.success })
      return result
    } catch (error) {
      console.error('Upload error:', error.message)
      return {
        success: false,
        error: error.message
      }
    }
  })

  // Single firmware file upload handler
  ipcMain.handle('upload-single-firmware', async (event, options = {}) => {
    console.log('IPC: upload-single-firmware called with options:', sanitizeUploadOptionsForLog(options))
    try {
      const espIp = options.espIp || deviceSettings.ipAddress
      if (!isPrivateOrLinkLocalIPv4(espIp)) {
        return { success: false, error: 'Invalid target device IP address' }
      }
      const result = await uploadFirmware(
        {
          espIp,
          firmwareFile: options.firmwareFile,
          espPort: deviceSettings.otaPort,
          companion: Boolean(options.companion),
          spiffs: Boolean(options.spiffs),
          hostIp: options.hostIp,
          password: options.password
        },
        (progress) => {
          event.sender.send('firmware-upload-progress', progress)
        }
      )
      console.log('Upload completed:', { success: result.success })
      return result
    } catch (error) {
      console.error('Upload error:', error.message)
      return {
        success: false,
        error: error.message
      }
    }
  })

  // Send WiFi credentials to trigger OTA mode
  ipcMain.handle('send-wifi-credentials', async (event, credentials = {}) => {
    try {
      const response = await deviceHttp.post(buildDeviceUrl('/'), {
        ssid: String(credentials.ssid || ''),
        password: String(credentials.password || '')
      }, {
        headers: { 'Content-Type': 'application/json' },
        timeout: 10000
      })
      return { success: true, data: response.data }
    } catch (error) {
      return {
        success: false,
        error: error.message
      }
    }
  })

  // Get device status
  ipcMain.handle('get-device-status', async () => {
    try {
      const response = await deviceHttp.get(buildDeviceUrl('/status'), {
        timeout: 5000
      })
      return { success: true, data: response.data }
    } catch (error) {
      return {
        success: false,
        error: error.message
      }
    }
  })

  // Send G-code to device
  ipcMain.handle('send-gcode', async (event, gcode) => {
    try {
      if (typeof gcode !== 'string') {
        return { success: false, error: 'G-code payload must be a string' }
      }
      const response = await deviceHttp.post(buildDeviceUrl('/upload'), gcode, {
        headers: { 'Content-Type': 'text/plain' },
        timeout: 30000
      })
      return { success: true, data: response.data }
    } catch (error) {
      return {
        success: false,
        error: error.message
      }
    }
  })

  // Pause drawing
  ipcMain.handle('pause-drawing', async () => {
    try {
      const response = await deviceHttp.post(buildDeviceUrl('/pause'), {}, {
        timeout: 5000
      })
      return { success: true, data: response.data }
    } catch (error) {
      return {
        success: false,
        error: error.message
      }
    }
  })

  // Resume drawing
  ipcMain.handle('resume-drawing', async () => {
    try {
      const response = await deviceHttp.post(buildDeviceUrl('/resume'), {}, {
        timeout: 5000
      })
      return { success: true, data: response.data }
    } catch (error) {
      return {
        success: false,
        error: error.message
      }
    }
  })

  // SVG to G-code conversion
  ipcMain.handle('convert-svg', async (event, options = {}) => {
    let tempDir = null
    try {
      if (typeof options.inputSvg !== 'string' || !approvedReadPaths.has(path.resolve(options.inputSvg))) {
        return {
          success: false,
          error: 'Input SVG must be selected via the file picker or bundled samples'
        }
      }

      // Create private per-invocation temporary directory with unpredictable filename
      tempDir = await fs.mkdtemp(path.join(os.tmpdir(), 'unbrickit-'))
      try {
        await fs.chmod(tempDir, 0o700)
      } catch {
        // chmod mode bits may be ignored on Windows
      }
      tempDirsToClean.add(tempDir)
      const outputPath = path.join(tempDir, `${crypto.randomUUID()}.gcode`)

      const result = await convertSvgToGcode(
        {
          inputSvg: path.resolve(options.inputSvg),
          outputGcode: outputPath,
          anchorDistance: options.anchorDistance,
          leftLength: options.leftLength,
          rightLength: options.rightLength,
          scale: options.scale,
          offsetX: options.offsetX,
          offsetY: options.offsetY,
          noOptimize: Boolean(options.noOptimize)
        },
        (progress) => {
          event.sender.send('svg-convert-progress', progress)
        }
      )

      if (result.success) {
        try {
          await fs.access(outputPath)
          approvedReadPaths.add(path.resolve(outputPath))
          return { ...result, outputPath }
        } catch {
          return {
            success: false,
            error: 'G-code file was not created'
          }
        }
      }

      return result
    } catch (error) {
      return {
        success: false,
        error: error.message
      }
    }
  })

  // File picker
  ipcMain.handle('select-file', async (event, options = {}) => {
    const result = await dialog.showOpenDialog({
      properties: ['openFile'],
      filters: Array.isArray(options.filters) ? options.filters : []
    })

    if (result.canceled || !result.filePaths.length) {
      return { canceled: true }
    }

    const selectedPath = path.resolve(result.filePaths[0])
    approvedReadPaths.add(selectedPath)

    return {
      canceled: false,
      filePath: selectedPath
    }
  })

  // Read file (restricted strictly to paths previously approved by main-process IPC)
  ipcMain.handle('read-file', async (event, filePath) => {
    try {
      if (typeof filePath !== 'string' || !filePath) {
        return { success: false, error: 'Invalid file path' }
      }
      const resolved = path.resolve(filePath)
      if (!approvedReadPaths.has(resolved)) {
        return { success: false, error: 'Access denied: file was not selected through the application' }
      }
      const stat = await fs.lstat(resolved)
      if (!stat.isFile()) {
        return { success: false, error: 'Target path is not a regular file' }
      }
      if (stat.size > MAX_READ_FILE_BYTES) {
        return { success: false, error: 'File exceeds maximum allowed size (10 MB)' }
      }
      const content = await fs.readFile(resolved, 'utf-8')
      return { success: true, content }
    } catch (error) {
      return {
        success: false,
        error: error.message
      }
    }
  })

  // List sample SVG files
  ipcMain.handle('list-samples', async () => {
    try {
      const isDev = !app.isPackaged
      const basePath = isDev ? app.getAppPath() : process.resourcesPath
      const samplesDir = path.resolve(basePath, 'samples')

      const files = await fs.readdir(samplesDir)
      const svgFiles = files.filter((file) => file.toLowerCase().endsWith('.svg'))

      const samples = svgFiles.map((file) => {
        const fullPath = path.resolve(samplesDir, file)
        approvedReadPaths.add(fullPath)
        return {
          name: file.replace(/\.svg$/i, ''),
          filename: file,
          path: fullPath
        }
      })

      return { success: true, samples }
    } catch (error) {
      console.error('Error listing samples:', error.message)
      return {
        success: true,
        samples: [] // Empty array if samples folder doesn't exist or has no files
      }
    }
  })

  // Open external URL (restricted to allowlisted https hosts and mailto)
  ipcMain.handle('open-external', async (event, rawUrl) => {
    if (typeof rawUrl !== 'string') {
      return { success: false, error: 'Invalid URL' }
    }
    let parsed
    try {
      parsed = new URL(rawUrl)
    } catch {
      return { success: false, error: 'Malformed URL' }
    }

    if (parsed.protocol === 'https:' && ALLOWED_EXTERNAL_HOSTS.has(parsed.hostname)) {
      await shell.openExternal(parsed.toString())
      return { success: true }
    }
    if (parsed.protocol === 'mailto:' && parsed.pathname === 'hello@unbrickit.com') {
      await shell.openExternal(parsed.toString())
      return { success: true }
    }

    return { success: false, error: 'Blocked disallowed external URL' }
  })
}

module.exports = { registerIpcHandlers }
