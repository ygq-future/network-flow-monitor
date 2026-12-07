import React from 'react'
import { BridgeProvider, useBridge, useHasSurface, useSurface } from '../bridge/BridgeContext'
import { ThemeProvider, useTheme } from '../shared/theme/ThemeContext'
import { I18nProvider } from '../shared/i18n/I18nContext'
import { LegacySettingsTab, normalizeSettingsTab, SettingsCenter } from '../features/settings/SettingsCenter'

const SettingsSurface: React.FC = () => {
  const bridge = useBridge()
  const surface = useSurface()
  const hasSurface = useHasSurface()
  const { resolvedTheme } = useTheme()
  const isDark = resolvedTheme === 'Dark'
  const bgStyle = isDark ? '#09090b' : '#ffffff'
  const initialTab = normalizeSettingsTab((surface.route ?? 'general') as LegacySettingsTab)
  return (
    <div
      style={{
        backgroundColor: bgStyle,
      }}
      className="flex h-full w-full flex-col overflow-hidden bg-white text-zinc-900 dark:bg-zinc-950 dark:text-zinc-100">
      {hasSurface && (
        <main className="min-h-0 flex-1 overflow-hidden">
          <SettingsCenter
            initialTab={initialTab}
            onBack={() => bridge.sendCommand('hideMonitor')}
            onStartDrag={() => bridge.sendCommand('startWindowDrag')}
          />
        </main>
      )}
    </div>
  )
}

export const ProductSurface: React.FC = () => {
  const surface = useSurface()
  if (surface.surface === 'tray') return null
  return <SettingsSurface />
}

export const App: React.FC = () => (
  <BridgeProvider>
    <ThemeProvider>
      <I18nProvider>
        <ProductSurface />
      </I18nProvider>
    </ThemeProvider>
  </BridgeProvider>
)
