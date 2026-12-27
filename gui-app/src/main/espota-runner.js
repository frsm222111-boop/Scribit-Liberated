const { spawn } = require('child_process')
const net = require('net')
const path = require('path')
const { app } = require('electron')

const ALLOWED_FIRMWARE_FILES = new Set([
  'ScribitESP.ino.bin',
  'MK4duo.ino.bin'
])
const MAX_OUTPUT_BYTES = 1024 * 1024 // 1 MB
const OTA_TIMEOUT_MS = 180 * 1000 // 3 minutes

/**
 * Get path to bundled Python scripts
 */
function getPythonPath() {
  if (app.isPackaged) {
    return path.join(process.resourcesPath, 'python')
  }
  return path.join(__dirname, '../../resources/python')
}

/**
 * Get path to bundled firmware files
 */
function getFirmwarePath() {
  if (app.isPackaged) {
    return path.join(process.resourcesPath, 'firmware')
  }
  return path.join(__dirname, '../../resources/firmware')
}

/**
 * Get bundled Python executable path
 * @returns {string} Path to Python executable
 */
function getPythonCommand() {
  const runtimePath = getPythonRuntimePath()
  const pythonExe = process.platform === 'win32' ? 'python.exe' : 'python'
  return path.join(runtimePath, 'bin', pythonExe)
}

/**
 * Get path to bundled Python runtime
 */
function getPythonRuntimePath() {
  if (app.isPackaged) {
    return path.join(process.resourcesPath, 'python', 'runtime')
  }
  return path.join(__dirname, '../../resources/python/runtime')
}

function isValidPort(port) {
  const num = Number(port)
  return Number.isInteger(num) && num >= 1 && num <= 65535
}

function redactArgsForLog(args) {
  const redacted = []
  for (let i = 0; i < args.length; i++) {
    redacted.push(args[i])
    if (args[i] === '-a' && i + 1 < args.length) {
      redacted.push('[REDACTED]')
      i++
    }
  }
  return redacted
}

/**
 * Upload firmware via OTA (espota.py)
 */
async function uploadFirmware(options, onProgress) {
  return new Promise((resolve, reject) => {
    if (!options || typeof options.firmwareFile !== 'string' || !ALLOWED_FIRMWARE_FILES.has(options.firmwareFile)) {
      return resolve({ success: false, output: '', error: 'Disallowed firmware filename' })
    }
    if (typeof options.espIp !== 'string' || !net.isIPv4(options.espIp)) {
      return resolve({ success: false, output: '', error: 'Invalid ESP IPv4 address' })
    }
    const espPort = options.espPort !== undefined ? Number(options.espPort) : 3232
    if (!isValidPort(espPort)) {
      return resolve({ success: false, output: '', error: 'Invalid ESP OTA port' })
    }
    if (options.hostIp && (typeof options.hostIp !== 'string' || !net.isIPv4(options.hostIp))) {
      return resolve({ success: false, output: '', error: 'Invalid host IPv4 address' })
    }
    if (options.hostPort !== undefined && !isValidPort(options.hostPort)) {
      return resolve({ success: false, output: '', error: 'Invalid host OTA port' })
    }

    const pythonPath = getPythonPath()
    const firmwarePath = path.resolve(getFirmwarePath())
    const espotaPath = path.join(pythonPath, 'espota.py')
    const firmwareFilePath = path.resolve(firmwarePath, options.firmwareFile)
    if (!firmwareFilePath.startsWith(firmwarePath + path.sep)) {
      return resolve({ success: false, output: '', error: 'Invalid firmware file path' })
    }
    const python = getPythonCommand()

    // Build command arguments
    const args = [
      espotaPath,
      '-i', options.espIp,
      '-p', espPort.toString(),
      '-f', firmwareFilePath
    ]

    if (options.hostIp) {
      args.push('-I', options.hostIp)
    }
    if (options.hostPort) {
      args.push('-P', Number(options.hostPort).toString())
    }
    if (options.password) {
      args.push('-a', String(options.password))
    }
    if (options.companion) {
      args.push('-c')
    }
    if (options.spiffs) {
      args.push('-s')
    }

    console.log('Executing:', python, redactArgsForLog(args).join(' '))
    const child = spawn(python, args)
    let output = ''
    let errorOutput = ''
    let timedOut = false

    const timer = setTimeout(() => {
      timedOut = true
      child.kill()
    }, OTA_TIMEOUT_MS)

    child.stdout.on('data', (data) => {
      const text = data.toString()
      if (output.length < MAX_OUTPUT_BYTES) {
        output += text.slice(0, MAX_OUTPUT_BYTES - output.length)
      }
      if (onProgress) {
        onProgress({ type: 'stdout', data: text })
      }
    })

    child.stderr.on('data', (data) => {
      const text = data.toString()
      if (errorOutput.length < MAX_OUTPUT_BYTES) {
        errorOutput += text.slice(0, MAX_OUTPUT_BYTES - errorOutput.length)
      }
      if (onProgress) {
        onProgress({ type: 'stderr', data: text })
      }
    })

    child.on('close', (code) => {
      clearTimeout(timer)
      if (timedOut) {
        return resolve({
          success: false,
          output,
          error: 'Firmware upload timed out'
        })
      }
      if (code === 0) {
        resolve({ success: true, output })
      } else {
        resolve({
          success: false,
          output,
          error: errorOutput || `Process exited with code ${code}`
        })
      }
    })

    child.on('error', (err) => {
      clearTimeout(timer)
      reject(new Error(`Failed to start Python: ${err.message}`))
    })
  })
}

/**
 * Upload all firmware files (ESP32 and SAMD21)
 */
async function uploadAllFirmware(options, onProgress) {
  const results = []
  const espPort = options.espPort || 3232

  // 1. Upload ESP32 firmware (no special flags)
  if (onProgress) {
    onProgress({ type: 'info', data: '1/2 Uploading ESP32 firmware...\n' })
  }

  const esp32Result = await uploadFirmware({
    espIp: options.espIp,
    firmwareFile: 'ScribitESP.ino.bin',
    espPort,
    hostIp: options.hostIp,
    password: options.password
  }, onProgress)
  results.push({ file: 'ScribitESP.ino.bin', ...esp32Result })

  if (!esp32Result.success) {
    return {
      success: false,
      results,
      error: 'ESP32 firmware upload failed'
    }
  }

  // 2. Upload SAMD21 firmware (companion chip, use -c flag)
  if (onProgress) {
    onProgress({ type: 'info', data: '2/2 Uploading SAMD21 firmware (companion chip)...\n' })
  }

  const samdResult = await uploadFirmware({
    espIp: options.espIp,
    firmwareFile: 'MK4duo.ino.bin',
    espPort,
    companion: true,  // -c flag
    hostIp: options.hostIp,
    password: options.password
  }, onProgress)
  results.push({ file: 'MK4duo.ino.bin', ...samdResult })

  if (!samdResult.success) {
    return {
      success: false,
      results,
      error: 'SAMD21 firmware upload failed'
    }
  }

  // NOTE: A 3rd step used to live here that uploaded ScribitESP.ino.partitions.bin
  // with the SPIFFS flag (-s). That was a bug: espota's -s expects a SPIFFS
  // *filesystem image*, so it wrote the 3 KB partition table into the 5.5 MB SPIFFS
  // partition, leaving it unmountable. The firmware then auto-formatted SPIFFS empty
  // (SPIFFS.begin(true)), which is exactly why the web UI read back as 0 bytes.
  // The web UI is now embedded directly in the ESP32 firmware
  // (Firmware/ScribitESP/web_ui.h + tools/gen_web_ui.py), so no SPIFFS/partition
  // upload is needed. Step removed intentionally.

  return {
    success: true,
    results
  }
}

module.exports = {
  uploadFirmware,
  uploadAllFirmware,
  getPythonCommand,
  getPythonPath,
  getFirmwarePath
}
