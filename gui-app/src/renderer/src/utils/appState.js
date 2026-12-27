// Simple state management for app setup status
const STORAGE_KEY = 'scribit-app-state'

function readState() {
  try {
    const raw = localStorage.getItem(STORAGE_KEY)
    if (!raw) return {}
    const parsed = JSON.parse(raw)
    return parsed && typeof parsed === 'object' ? parsed : {}
  } catch {
    return {}
  }
}

function writeState(next) {
  localStorage.setItem(STORAGE_KEY, JSON.stringify(next))
}

export function isSetupComplete() {
  return Boolean(readState().setupComplete)
}

export function getDeviceId() {
  return readState().deviceId || null
}

export function setDeviceId(deviceId) {
  writeState({ ...readState(), deviceId })
}

export function markSetupComplete() {
  writeState({ ...readState(), setupComplete: true })
}

export function resetSetup() {
  localStorage.removeItem(STORAGE_KEY)
}

export function getFirmwareVersion() {
  return readState().firmwareVersion || null
}

export function setFirmwareVersion(version) {
  writeState({ ...readState(), firmwareVersion: version })
}

export function getSvgOptions() {
  return readState().svgOptions || null
}

export function setSvgOptions(options) {
  writeState({ ...readState(), svgOptions: options })
}

export function getDeviceSettings() {
  return readState().deviceSettings || {
    ipAddress: '192.168.240.1',
    otaPort: 3232,
    apiPort: 8888
  }
}

export function setDeviceSettings(settings) {
  writeState({ ...readState(), deviceSettings: settings })
}

export function getDonationDialogState() {
  return readState().donationDialog || {
    showCount: 0,
    dontShowAgain: false
  }
}

export function incrementDonationShowCount() {
  const currentState = readState()
  const donationDialog = currentState.donationDialog || { showCount: 0, dontShowAgain: false }
  writeState({
    ...currentState,
    donationDialog: {
      ...donationDialog,
      showCount: donationDialog.showCount + 1
    }
  })
}

export function setDonationDontShowAgain() {
  const currentState = readState()
  const donationDialog = currentState.donationDialog || { showCount: 0, dontShowAgain: false }
  writeState({
    ...currentState,
    donationDialog: {
      ...donationDialog,
      dontShowAgain: true
    }
  })
}
