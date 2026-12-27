const { execFileSync } = require('child_process')
const path = require('path')

exports.default = async function(context) {
  // Only sign on macOS
  if (process.platform !== 'darwin') {
    console.log('Skipping code signing (not on macOS)')
    return
  }

  const appPath = path.join(context.appOutDir, `${context.packager.appInfo.productFilename}.app`)

  console.log('Performing ad-hoc code signing...')
  console.log(`Signing: ${appPath}`)

  try {
    execFileSync('codesign', ['--force', '--deep', '--sign', '-', appPath], { stdio: 'inherit' })
    console.log('✓ Successfully signed')
  } catch (error) {
    console.error('✗ Code signing failed:', error.message)
    throw error
  }
}
