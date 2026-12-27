const { spawn } = require('child_process')
const path = require('path')
const { app } = require('electron')

const MAX_OUTPUT_BYTES = 1024 * 1024 // 1 MB
const CONVERT_TIMEOUT_MS = 60 * 1000 // 60 seconds

/**
 * Get path to bundled Python scripts
 */
function getScriptsPath() {
  if (app.isPackaged) {
    return path.join(process.resourcesPath, 'scripts')
  }
  return path.join(__dirname, '../../resources/scripts')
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

function validateFiniteInRange(val, min, max, label) {
  const num = Number(val)
  if (!Number.isFinite(num) || num < min || num > max) {
    throw new Error(`Invalid ${label}: must be between ${min} and ${max}`)
  }
  return num
}

/**
 * Run SVG to G-code converter
 */
async function convertSvgToGcode(options, onProgress) {
  return new Promise((resolve, reject) => {
    let anchorDistance, leftLength, rightLength
    let scale, offsetX, offsetY
    try {
      if (!options || typeof options.inputSvg !== 'string' || typeof options.outputGcode !== 'string') {
        throw new Error('Missing inputSvg or outputGcode path')
      }
      anchorDistance = validateFiniteInRange(options.anchorDistance, 50, 20000, 'anchorDistance')
      leftLength = validateFiniteInRange(options.leftLength, 50, 20000, 'leftLength')
      rightLength = validateFiniteInRange(options.rightLength, 50, 20000, 'rightLength')
      if (options.scale !== undefined && options.scale !== null && options.scale !== '') {
        scale = validateFiniteInRange(options.scale, 0.01, 100, 'scale')
      }
      if (options.offsetX !== undefined && options.offsetX !== null && options.offsetX !== '') {
        offsetX = validateFiniteInRange(options.offsetX, -10000, 10000, 'offsetX')
      }
      if (options.offsetY !== undefined && options.offsetY !== null && options.offsetY !== '') {
        offsetY = validateFiniteInRange(options.offsetY, -10000, 10000, 'offsetY')
      }
    } catch (err) {
      return resolve({ success: false, output: '', error: err.message })
    }

    const scriptsPath = getScriptsPath()
    const scriptPath = path.join(scriptsPath, 'scribit_svg_to_gcode.py')
    const python = getPythonCommand()

    // Build command arguments; place '--' before positional inputSvg to block flag injection
    const args = [
      scriptPath,
      '-a', anchorDistance.toString(),
      '-l', leftLength.toString(),
      '-r', rightLength.toString(),
      '-o', options.outputGcode
    ]

    if (scale !== undefined) {
      args.push('-s', scale.toString())
    }
    if (offsetX !== undefined) {
      args.push('--offset-x', offsetX.toString())
    }
    if (offsetY !== undefined) {
      args.push('--offset-y', offsetY.toString())
    }
    if (options.noOptimize) {
      args.push('--no-optimize')
    }
    args.push('--', options.inputSvg)

    const child = spawn(python, args)
    let output = ''
    let errorOutput = ''
    let timedOut = false

    const timer = setTimeout(() => {
      timedOut = true
      child.kill()
    }, CONVERT_TIMEOUT_MS)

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
          error: 'SVG conversion timed out'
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

module.exports = {
  convertSvgToGcode,
  getPythonCommand,
  getScriptsPath
}
