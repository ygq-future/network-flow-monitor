import { act, render, screen } from '@testing-library/react'
import { describe, expect, it } from 'vitest'
import { ProductSurface } from '../app/App'
import { BridgeProvider } from '../bridge/BridgeContext'
import { MockBridge } from '../bridge/nativeBridge'
import { I18nProvider } from '../shared/i18n/I18nContext'
import { ThemeProvider } from '../shared/theme/ThemeContext'

function renderSurface(bridge: MockBridge) {
  return render(
    <BridgeProvider bridge={bridge}>
      <ThemeProvider>
        <I18nProvider>
          <ProductSurface />
        </I18nProvider>
      </ThemeProvider>
    </BridgeProvider>,
  )
}

describe('ProductSurface', () => {
  it('renders SettingsCenter by default and honors route transitions from the native host', () => {
    const bridge = new MockBridge(false)
    renderSurface(bridge)
    expect(screen.getAllByText('General').length).toBeGreaterThan(0)

    act(() =>
      bridge.emit('surfaceChanged', { surface: 'settings', pinned: false, dockSide: 'right', route: 'history' }),
    )
    expect(screen.getAllByText('Traffic History').length).toBeGreaterThan(0)

    act(() => bridge.emit('surfaceChanged', { surface: 'tray', pinned: false, dockSide: 'right' }))
    expect(screen.queryByText('General')).not.toBeInTheDocument()
  })
})
