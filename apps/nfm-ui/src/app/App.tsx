import React from 'react'
import { BridgeProvider, useBridge, useSurface } from '../bridge/BridgeContext'
import { ThemeProvider, useTheme } from '../shared/theme/ThemeContext'
import { I18nProvider } from '../shared/i18n/I18nContext'
import { SettingsCenter } from '../features/settings/SettingsCenter'

const SettingsSurface: React.FC = () => {
  const bridge = useBridge()
  const surface = useSurface()
  const { resolvedTheme } = useTheme()
  const isDark = resolvedTheme === 'Dark'
  const bgStyle = isDark ? '#09090b' : '#ffffff'
  const initialTab =
    surface.route === 'history' || surface.route === 'capsule' || surface.route === 'taskbar'
      ? surface.route
      : 'general'

  return (
    <div
      style={{
        backgroundColor: bgStyle,
      }}
      className="flex h-full w-full flex-col overflow-hidden bg-white text-zinc-900 dark:bg-zinc-950 dark:text-zinc-100">
      <main className="min-h-0 flex-1 overflow-hidden">
        <SettingsCenter
          initialTab={initialTab}
          onBack={() => bridge.sendCommand('hideMonitor')}
          onStartDrag={() => bridge.sendCommand('startWindowDrag')}
        />
      </main>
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
