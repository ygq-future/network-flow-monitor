import React, { createContext, useContext, useEffect, useState, useMemo } from 'react'
import { INativeBridge, defaultBridge, defaultMockConfigChanged } from './nativeBridge'
import { CollectorStatusDto, SurfaceChangedDto, AppConfigDto, ConfigChangedDto } from './bridgeTypes'

export interface BridgeContextValue {
  bridge: INativeBridge
  collectorStatus: CollectorStatusDto
  surface: SurfaceChangedDto
  config: AppConfigDto
}

const defaultStatus: CollectorStatusDto = {
  monotonicMs: 0,
  etwSessionActive: false,
  droppedPackets: 0,
  activePids: 0,
}

const defaultSurface: SurfaceChangedDto = {
  surface: 'settings',
  pinned: false,
  dockSide: 'right',
  route: 'general',
}
export const BridgeContext = createContext<BridgeContextValue | null>(null)

export interface BridgeProviderProps {
  children: React.ReactNode
  bridge?: INativeBridge
}

export const BridgeProvider: React.FC<BridgeProviderProps> = ({ children, bridge = defaultBridge }) => {
  const [collectorStatus, setCollectorStatus] = useState<CollectorStatusDto>(defaultStatus)
  const [surface, setSurface] = useState<SurfaceChangedDto>(defaultSurface)
  const [config, setConfig] = useState<AppConfigDto>(defaultMockConfigChanged.config)

  useEffect(() => {
    const unsubStatus = bridge.on<CollectorStatusDto>('collectorStatus', setCollectorStatus)
    const unsubSurface = bridge.on<SurfaceChangedDto>('surfaceChanged', setSurface)
    const unsubConfig = bridge.on<ConfigChangedDto>('configChanged', data => {
      setConfig(data.config)
    })
    bridge.sendCommand('requestConfig')

    return () => {
      unsubStatus()
      unsubSurface()
      unsubConfig()
    }
  }, [bridge])

  const value = useMemo(
    () => ({
      bridge,
      collectorStatus,
      surface,
      config,
    }),
    [bridge, collectorStatus, surface, config],
  )
  return <BridgeContext.Provider value={value}>{children}</BridgeContext.Provider>
}

export function useBridge(): INativeBridge {
  const context = useContext(BridgeContext)
  if (!context) {
    throw new Error('useBridge must be used within a BridgeProvider')
  }
  return context.bridge
}

export function useCollectorStatus(): CollectorStatusDto {
  const context = useContext(BridgeContext)
  if (!context) {
    throw new Error('useCollectorStatus must be used within a BridgeProvider')
  }
  return context.collectorStatus
}

export function useSurface(): SurfaceChangedDto {
  const context = useContext(BridgeContext)
  if (!context) throw new Error('useSurface must be used within a BridgeProvider')
  return context.surface
}

export function useAppConfig(): AppConfigDto {
  const context = useContext(BridgeContext)
  if (!context) {
    throw new Error('useAppConfig must be used within a BridgeProvider')
  }
  return context.config
}
