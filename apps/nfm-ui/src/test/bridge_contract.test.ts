import { describe, it, expect } from 'vitest'
import { createWebCommand, CollectorStatusDto, UpdateStatusDto, ConfigChangedDto } from '../bridge/bridgeTypes'
import { MockBridge, NativeBridge } from '../bridge/nativeBridge'

describe('Bridge contract', () => {
  it('creates direction-valid WebCommand envelope', () => {
    const cmdJson = createWebCommand('updateSetting', { key: 'appearance.theme', value: 'dark' }, 'cmd_test_1')
    const parsed = JSON.parse(cmdJson)
    expect(parsed.type).toBe('updateSetting')
    expect(parsed.version).toBe(1)
    expect(parsed.commandId).toBe('cmd_test_1')
    expect(parsed.payload).toEqual({ key: 'appearance.theme', value: 'dark' })
  })

  it('MockBridge correctly emits and receives typed events', () => {
    const bridge = new MockBridge(false)
    let statusReceived = false

    bridge.on<CollectorStatusDto>('collectorStatus', data => {
      statusReceived = true
      expect(data.etwSessionActive).toBe(true)
      expect(data.activePids).toBe(18)
    })

    bridge.emit('collectorStatus', {
      monotonicMs: 5000,
      etwSessionActive: true,
      droppedPackets: 0,
      activePids: 18,
    })

    expect(statusReceived).toBe(true)
    bridge.destroy()
  })

  it('deserializes native CollectorStatus and ConfigChanged envelopes matching C++ bridge schema', () => {
    const bridge = new NativeBridge()

    let receivedStatus: CollectorStatusDto | null = null
    let receivedConfig: ConfigChangedDto | null = null

    bridge.on<CollectorStatusDto>('collectorStatus', data => {
      receivedStatus = data
    })

    bridge.on<ConfigChangedDto>('configChanged', data => {
      receivedConfig = data
    })

    const nativeStatusJson = JSON.stringify({
      type: 'collectorStatus',
      version: 1,
      payload: {
        monotonicMs: 83928471,
        etwSessionActive: true,
        droppedPackets: 0,
        activePids: 42,
      },
    })

    const parsedStatus = JSON.parse(nativeStatusJson)
    bridge.emit(parsedStatus.type, parsedStatus.payload)

    expect(receivedStatus).toEqual({
      monotonicMs: 83928471,
      etwSessionActive: true,
      droppedPackets: 0,
      activePids: 42,
    })
    expect(receivedConfig).toBeNull()

    bridge.destroy()
  })

  it('creates update commands and deserializes updateStatus events', () => {
    const cmdJson = createWebCommand('checkForUpdate', undefined, 'cmd_upd_1')
    const parsed = JSON.parse(cmdJson)
    expect(parsed.type).toBe('checkForUpdate')
    expect(parsed.version).toBe(1)

    const bridge = new NativeBridge()
    let receivedUpdate: UpdateStatusDto | null = null
    bridge.on<UpdateStatusDto>('updateStatus', data => {
      receivedUpdate = data
    })
    bridge.emit('updateStatus', {
      state: 'UpdateAvailable',
      currentVersion: '0.1.0',
      latestVersion: '0.2.0',
      downloadProgressPercent: 50,
      errorMessage: '',
    })
    expect(receivedUpdate).toEqual({
      state: 'UpdateAvailable',
      currentVersion: '0.1.0',
      latestVersion: '0.2.0',
      downloadProgressPercent: 50,
      errorMessage: '',
    })
    bridge.destroy()
  })
})
