import { describe, it, expect, vi } from 'vitest'
import { render, screen, fireEvent, act, waitFor } from '@testing-library/react'
import { SettingsCenter } from '../features/settings/SettingsCenter'
import { BridgeProvider } from '../bridge/BridgeContext'
import { MockBridge } from '../bridge/nativeBridge'
import { ThemeProvider } from '../shared/theme/ThemeContext'
import { I18nProvider } from '../shared/i18n/I18nContext'
import React from 'react'

function renderWithProviders(ui: React.ReactElement, bridge: MockBridge) {
  return render(
    <BridgeProvider bridge={bridge}>
      <ThemeProvider>
        <I18nProvider>{ui}</I18nProvider>
      </ThemeProvider>
    </BridgeProvider>,
  )
}

describe('SettingsCenter', () => {
  it('renders 4 tabs including Taskbar Monitor and Traffic History and default general section', () => {
    const bridge = new MockBridge(false)
    renderWithProviders(<SettingsCenter />, bridge)

    expect(screen.getByText('Settings')).toBeInTheDocument()
    expect(screen.getByRole('button', { name: /General/i })).toBeInTheDocument()
    expect(screen.getByRole('button', { name: /^Capsule$/i })).toBeInTheDocument()
    expect(screen.getByRole('button', { name: /Taskbar Monitor/i })).toBeInTheDocument()
    expect(screen.getByRole('button', { name: /Traffic History/i })).toBeInTheDocument()
    expect(screen.queryByRole('button', { name: /Collector & Logs/i })).not.toBeInTheDocument()
    expect(screen.getByText('Launch at Windows startup')).toBeInTheDocument()
    expect(screen.queryByText('Show Taskbar Speed')).not.toBeInTheDocument()
    expect(screen.queryByText('Speed Unit')).not.toBeInTheDocument()
    expect(screen.getByText('Application Theme')).toBeInTheDocument()
    expect(screen.getByText('Language')).toBeInTheDocument()
    expect(screen.getByText('Top N Applications')).toBeInTheDocument()
    expect(screen.queryByText('Ranking Sliding Window')).not.toBeInTheDocument()
    expect(screen.queryByText('Display Refresh Interval')).not.toBeInTheDocument()
    expect(screen.getByText('Version & Online Update')).toBeInTheDocument()
    expect(screen.getByRole('button', { name: /Check for Updates/i })).toBeInTheDocument()
  })

  it('switches tabs to Capsule and Traffic History', () => {
    const bridge = new MockBridge(false)
    renderWithProviders(<SettingsCenter />, bridge)

    // 1. Capsule tab
    fireEvent.click(screen.getByRole('button', { name: /^Capsule$/i }))
    expect(screen.getByText('Capsule Width')).toBeInTheDocument()
    expect(screen.getByText('Capsule Height')).toBeInTheDocument()
    expect(screen.getByText('End Rounding')).toBeInTheDocument()
    expect(screen.getByText('Logarithmic Rate Response')).toBeInTheDocument()
    expect(screen.getByText('Hover Expand Delay')).toBeInTheDocument()
    expect(screen.getByText('Dismiss Delay')).toBeInTheDocument()
    expect(screen.getByText('Capsule Rate Colors')).toBeInTheDocument()
    expect(screen.getByText('Lock & Click-Through on Full Screen')).toBeInTheDocument()
    expect(screen.getByText('Hide Capsule on Full Screen')).toBeInTheDocument()
    // 2. Traffic History tab
    fireEvent.click(screen.getByRole('button', { name: /Traffic History/i }))
    expect(screen.getByText('Period')).toBeInTheDocument()
  })

  it('syncs active tab changes to host via setSettingsRoute', () => {
    const bridge = new MockBridge(false)
    const spySend = vi.spyOn(bridge, 'sendCommand')
    renderWithProviders(<SettingsCenter />, bridge)

    spySend.mockClear()
    fireEvent.click(screen.getByRole('button', { name: /^General$/i }))
    expect(spySend).not.toHaveBeenCalledWith('setSettingsRoute', expect.anything())

    fireEvent.click(screen.getByRole('button', { name: /Traffic History/i }))
    expect(spySend).toHaveBeenCalledWith('setSettingsRoute', { route: 'history' })

    fireEvent.click(screen.getByRole('button', { name: /^Capsule$/i }))
    expect(spySend).toHaveBeenCalledWith('setSettingsRoute', { route: 'capsule' })
  })
  it('triggers updateSetting on control changes', () => {
    const bridge = new MockBridge(false)
    const spySend = vi.spyOn(bridge, 'sendCommand')
    renderWithProviders(<SettingsCenter />, bridge)

    // Toggle launch at startup
    const startupToggle = screen.getByRole('switch', { name: /Launch at Windows startup/i })
    fireEvent.click(startupToggle)
    expect(spySend).toHaveBeenCalledWith('updateSetting', {
      key: 'startup.ui_at_login',
      value: true,
    })

    // Switch to Taskbar Monitor tab and toggle taskbar speed & hardware metrics
    fireEvent.click(screen.getByRole('button', { name: /Taskbar Monitor/i }))
    const taskbarSpeedToggle = screen.getByRole('switch', { name: /Show Taskbar Speed/i })
    fireEvent.click(taskbarSpeedToggle)
    expect(spySend).toHaveBeenCalledWith('updateSetting', {
      key: 'display.show_taskbar_speed',
      value: true,
    })
    const cpuUsageToggle = screen.getByRole('switch', { name: /Show CPU Usage/i })
    fireEvent.click(cpuUsageToggle)
    expect(spySend).toHaveBeenCalledWith('updateSetting', {
      key: 'display.show_taskbar_cpu_usage',
      value: true,
    })
    const gpuMemToggle = screen.getByRole('switch', { name: /Show GPU Memory/i })
    fireEvent.click(gpuMemToggle)
    expect(spySend).toHaveBeenCalledWith('updateSetting', {
      key: 'display.show_taskbar_gpu_memory',
      value: true,
    })
    // Switch to capsule tab and change width
    fireEvent.click(screen.getByRole('button', { name: /^Capsule$/i }))
    const widthSlider = screen.getByRole('slider', { name: 'Capsule Width' })
    fireEvent.change(widthSlider, { target: { value: '14' } })
    expect(spySend).toHaveBeenCalledWith('updateSetting', {
      key: 'floating.capsule_width_dip',
      value: 14,
    })

    // Toggle fullscreen hide capsule
    const hideFullscreenToggle = screen.getByRole('switch', { name: /Hide Capsule on Full Screen/i })
    fireEvent.click(hideFullscreenToggle)
    expect(spySend).toHaveBeenCalledWith('updateSetting', {
      key: 'floating.hide_capsule_when_fullscreen',
      value: true,
    })

    // Toggle capsule rate response from logarithmic to linear
    const rateMappingToggle = screen.getByRole('switch', { name: /Logarithmic Rate Response/i })
    fireEvent.click(rateMappingToggle)
    expect(spySend).toHaveBeenCalledWith('updateSetting', {
      key: 'floating.capsule_rate_mapping',
      value: 'linear',
    })
  })

  it('toggles taskbar monitor master switch and disables item switches when off', async () => {
    const bridge = new MockBridge(false)
    const spySend = vi.spyOn(bridge, 'sendCommand')
    renderWithProviders(<SettingsCenter />, bridge)

    fireEvent.click(screen.getByRole('button', { name: /Taskbar Monitor/i }))

    const masterToggle = screen.getByRole('switch', { name: /Show Taskbar Monitor/i })
    expect(masterToggle).toHaveAttribute('aria-checked', 'true')
    expect(screen.getByRole('switch', { name: /Show Taskbar Speed/i })).not.toBeDisabled()

    fireEvent.click(masterToggle)
    expect(spySend).toHaveBeenCalledWith('updateSetting', {
      key: 'display.show_taskbar_monitor',
      value: false,
    })

    await waitFor(() =>
      expect(screen.getByRole('switch', { name: /Show Taskbar Monitor/i })).toHaveAttribute('aria-checked', 'false'),
    )
    expect(screen.getByRole('switch', { name: /Show Taskbar Speed/i })).toBeDisabled()
    expect(screen.getByRole('switch', { name: /Show GPU Memory/i })).toBeDisabled()
  })

  it('normalizes legacy collector tab to general', () => {
    const bridge = new MockBridge(false)
    renderWithProviders(<SettingsCenter initialTab="collector" />, bridge)
    expect(screen.getByText('Launch at Windows startup')).toBeInTheDocument()
  })
  it('handles checkForUpdate and downloadAndApplyUpdate in General tab', () => {
    const bridge = new MockBridge(false)
    const spySend = vi.spyOn(bridge, 'sendCommand')
    renderWithProviders(<SettingsCenter initialTab="general" />, bridge)

    const checkBtn = screen.getByRole('button', { name: /Check for Updates/i })
    fireEvent.click(checkBtn)
    expect(spySend).toHaveBeenCalledWith('checkForUpdate')

    act(() => {
      bridge.emit('updateStatus', {
        state: 'UpdateAvailable',
        currentVersion: '0.1.0',
        latestVersion: '0.2.0',
        downloadProgressPercent: 0,
        errorMessage: '',
      })
    })

    expect(screen.getByText(/Update Available: v0.2.0/i)).toBeInTheDocument()
    const applyBtn = screen.getByRole('button', { name: /Update & Restart/i })
    fireEvent.click(applyBtn)
    expect(spySend).toHaveBeenCalledWith('downloadAndApplyUpdate')
  })
  it('manages excluded programs via manual input and connected apps fuzzy search', () => {
    const bridge = new MockBridge(false)
    const spy = vi.spyOn(bridge, 'sendCommand')
    renderWithProviders(<SettingsCenter />, bridge)

    const manageBtn = screen.getByRole('button', { name: /Manage Exclusions/i })
    fireEvent.click(manageBtn)

    expect(spy).toHaveBeenCalledWith('requestConnectedApplications')

    act(() => {
      bridge.emit('connectedApplications', {
        applications: [
          {
            id: 'app-mihomo',
            executablePath: 'C:\\Proxy\\mihomo-multi.exe',
            executableName: 'mihomo-multi.exe',
            displayName: 'mihomo-multi.exe',
            iconKey: 'mihomo',
            totalDownloadBytes: 50000,
            totalUploadBytes: 50000,
          },
          {
            id: 'app-edge',
            executablePath: 'C:\\Edge\\msedge.exe',
            executableName: 'msedge.exe',
            displayName: 'Microsoft Edge',
            iconKey: 'msedge',
            totalDownloadBytes: 25000,
            totalUploadBytes: 12000,
          },
        ],
      })
    })

    expect(screen.getByText('mihomo-multi.exe')).toBeInTheDocument()

    const addBtn = screen.getByRole('button', { name: /^Add$/i })
    expect(addBtn).toBeDisabled()

    // Clicking a connected app row selects it without immediately adding
    fireEvent.click(screen.getByText('mihomo-multi.exe'))
    expect(spy).not.toHaveBeenCalledWith('updateSetting', expect.anything())
    expect(addBtn).not.toBeDisabled()

    // Unified input filters connected apps and clears selection while typing
    const searchInput = screen.getByPlaceholderText(/Search connected apps or enter process name/i)
    fireEvent.change(searchInput, { target: { value: 'mihomo' } })
    expect(screen.getByText('mihomo-multi.exe')).toBeInTheDocument()
    expect(screen.queryByText('Microsoft Edge')).not.toBeInTheDocument()
    fireEvent.change(searchInput, { target: { value: '' } })
    expect(addBtn).toBeDisabled()

    // Select connected app row, then click Add button to commit
    fireEvent.click(screen.getByText('mihomo-multi.exe'))
    expect(addBtn).not.toBeDisabled()
    fireEvent.click(addBtn)

    expect(spy).toHaveBeenCalledWith('updateSetting', {
      key: 'ranking.excluded_programs',
      value: ['mihomo-multi.exe'],
    })
    // Refresh button triggers requestConnectedApplications
    const refreshBtn = screen.getByRole('button', { name: /Refresh/i })
    fireEvent.click(refreshBtn)
    expect(spy).toHaveBeenCalledWith('requestConnectedApplications')

    // Switching tabs or re-opening settings collapses the exclusion panel by default
    fireEvent.click(screen.getByRole('button', { name: /^Capsule$/i }))
    fireEvent.click(screen.getByRole('button', { name: /^General$/i }))
    expect(screen.queryByPlaceholderText(/Search connected apps or enter process name/i)).not.toBeInTheDocument()

    fireEvent.click(screen.getByRole('button', { name: /Manage Exclusions/i }))
    expect(screen.getByPlaceholderText(/Search connected apps or enter process name/i)).toBeInTheDocument()
    act(() => {
      bridge.emit('surfaceChanged', {
        surface: 'settings',
        pinned: false,
        dockSide: 'right',
        autoHidden: false,
        route: 'general',
      })
    })
    expect(screen.queryByPlaceholderText(/Search connected apps or enter process name/i)).not.toBeInTheDocument()
  })

  it('supports multi-level progressive traffic history drill-down, period granularity, search, sorting and scale toggle', () => {
    const bridge = new MockBridge(false)
    renderWithProviders(<SettingsCenter initialTab="history" />, bridge)

    act(() => {
      bridge.emit('trafficHistoryUpdated', {
        schemaVersion: 1,
        days: [
          {
            date: '2026-10-20',
            totalDownloadBytes: 2097152,
            totalUploadBytes: 1048576,
            applications: [
              {
                appId: 'executable:c:\\edge\\msedge.exe',
                executablePath: 'C:\\Edge\\msedge.exe',
                executableName: 'msedge.exe',
                displayName: 'Microsoft Edge',
                iconKey: '',
                downloadBytes: 1572864,
                uploadBytes: 524288,
              },
              {
                appId: 'executable:c:\\code\\code.exe',
                executablePath: 'C:\\Code\\Code.exe',
                executableName: 'Code.exe',
                displayName: 'Visual Studio Code',
                iconKey: '',
                downloadBytes: 524288,
                uploadBytes: 524288,
              },
            ],
          },
          {
            date: '2026-09-15',
            totalDownloadBytes: 1048576,
            totalUploadBytes: 524288,
            applications: [
              {
                appId: 'executable:c:\\edge\\msedge.exe',
                executablePath: 'C:\\Edge\\msedge.exe',
                executableName: 'msedge.exe',
                displayName: 'Microsoft Edge',
                iconKey: '',
                downloadBytes: 1048576,
                uploadBytes: 524288,
              },
            ],
          },
        ],
      })
    })

    // Default is By Time + Day granularity: shows 26/10/20 and 26/09/15
    expect(screen.getByText('26/10/20')).toBeInTheDocument()
    expect(screen.getByText('26/09/15')).toBeInTheDocument()

    // Switch granularity to Month -> shows 26/10 and 26/09
    fireEvent.click(screen.getByRole('button', { name: 'Mo' }))
    expect(screen.getByText('26/10')).toBeInTheDocument()
    expect(screen.getByText('26/09')).toBeInTheDocument()

    // Switch granularity to Quarter -> shows 26 Q4 and 26 Q3
    fireEvent.click(screen.getByRole('button', { name: 'Qtr' }))
    expect(screen.getByText('26 Q4')).toBeInTheDocument()
    expect(screen.getByText('26 Q3')).toBeInTheDocument()

    // Switch granularity to Year -> shows 26
    fireEvent.click(screen.getByRole('button', { name: 'Yr' }))
    expect(screen.getByText('26')).toBeInTheDocument()

    // Switch back to Day and drill down into 26/10/20 -> shows Microsoft Edge and Visual Studio Code
    fireEvent.click(screen.getByRole('button', { name: 'Day' }))
    fireEvent.click(screen.getByText('26/10/20'))
    expect(screen.getByText('Microsoft Edge')).toBeInTheDocument()
    expect(screen.getByText('Visual Studio Code')).toBeInTheDocument()

    // Drill down further into Microsoft Edge -> shows its period breakdown across days
    fireEvent.click(screen.getByText('Microsoft Edge'))
    expect(screen.getAllByText('26/10/20').length).toBeGreaterThanOrEqual(2)
    expect(screen.getByText('26/09/15')).toBeInTheDocument()
    // Switch root dimension to By Application
    fireEvent.click(screen.getByRole('button', { name: /By App/i }))
    expect(screen.getByText('Microsoft Edge')).toBeInTheDocument()
    expect(screen.getByText('Visual Studio Code')).toBeInTheDocument()

    // Fuzzy search filter
    const filterInput = screen.getByPlaceholderText(/Filter by date, app, or executable/i)
    fireEvent.change(filterInput, { target: { value: 'studio' } })
    expect(screen.getByText('Visual Studio Code')).toBeInTheDocument()
    expect(screen.queryByText('Microsoft Edge')).not.toBeInTheDocument()

    // Clear search and test scale toggle (Log <-> Linear) and column sorting
    fireEvent.change(filterInput, { target: { value: '' } })
    fireEvent.click(screen.getByRole('button', { name: 'Lin' }))
    fireEvent.click(screen.getByRole('button', { name: 'Log' }))
    fireEvent.click(screen.getByRole('button', { name: /↓ Download/i }))
  })

  it('sorts By App leaderboard by total bytes descending by default even after drill-back and aggregates .bak entries', () => {
    const bridge = new MockBridge(false)
    renderWithProviders(<SettingsCenter initialTab="history" />, bridge)

    act(() => {
      bridge.emit('trafficHistoryUpdated', {
        schemaVersion: 1,
        days: [
          {
            date: '2026-11-19',
            totalDownloadBytes: 600000,
            totalUploadBytes: 400000,
            applications: [
              {
                appId: 'exe:alpha.exe',
                executablePath: 'C:\\Apps\\alpha.exe',
                executableName: 'alpha.exe',
                displayName: 'Alpha App',
                iconKey: '',
                downloadBytes: 100000,
                uploadBytes: 100000,
              },
              {
                appId: 'exe:omp.exe.1795051255894.91312.0.bak',
                executablePath: 'D:\\Users\\sheepyu\\.bun\\bin\\omp.exe.1795051255894.91312.0.bak',
                executableName: 'omp.exe.1795051255894.91312.0.bak',
                displayName: 'omp.exe',
                iconKey: '',
                downloadBytes: 300000,
                uploadBytes: 200000,
              },
              {
                appId: 'exe:omp.exe',
                executablePath: 'D:\\Users\\sheepyu\\.bun\\bin\\omp.exe',
                executableName: 'omp.exe',
                displayName: 'omp.exe',
                iconKey: '',
                downloadBytes: 200000,
                uploadBytes: 100000,
              },
            ],
          },
          {
            date: '2026-11-10',
            totalDownloadBytes: 500000,
            totalUploadBytes: 500000,
            applications: [
              {
                appId: 'exe:zebra.exe',
                executablePath: 'C:\\Apps\\zebra.exe',
                executableName: 'zebra.exe',
                displayName: 'Zebra App',
                iconKey: '',
                downloadBytes: 500000,
                uploadBytes: 500000,
              },
            ],
          },
        ],
      })
    })

    // Switch to By App leaderboard -> Zebra App (1,000,000) > aggregated omp.exe (800,000) > Alpha App (200,000)
    fireEvent.click(screen.getByRole('button', { name: /By App/i }))
    expect(screen.queryByText(/\.bak/i)).not.toBeInTheDocument()

    const getRowOrder = () =>
      Array.from(document.querySelectorAll('[title*="Click to inspect period breakdown"]')).map(
        el => el.textContent ?? '',
      )
    const initialRows = getRowOrder()
    expect(initialRows.length).toBe(3)
    expect(initialRows[0]).toContain('Zebra App')
    expect(initialRows[1]).toContain('omp.exe')
    expect(initialRows[2]).toContain('Alpha App')
    // Aggregated omp.exe only appeared on 2026-11-19 (1 distinct day, not 2)
    expect(initialRows[1]).toContain('1')

    // Drill into omp.exe (switches view to period breakdown sorted by date desc), then navigate Back via breadcrumb
    fireEvent.click(screen.getByText('omp.exe'))
    expect(screen.getByText('26/11/19')).toBeInTheDocument()
    fireEvent.click(screen.getByTitle('Back'))

    // Back on By App leaderboard: must restore default sort (total bytes descending), not alphabetical desc
    const rowsAfterBack = getRowOrder()
    expect(rowsAfterBack[0]).toContain('Zebra App')
    expect(rowsAfterBack[1]).toContain('omp.exe')
    expect(rowsAfterBack[2]).toContain('Alpha App')
  })
  it('handles close button navigation', () => {
    const bridge = new MockBridge(false)
    const handleBack = vi.fn()
    renderWithProviders(<SettingsCenter onBack={handleBack} />, bridge)

    const closeBtn = screen.getByRole('button', { name: 'Close' })
    fireEvent.click(closeBtn)
    expect(handleBack).toHaveBeenCalledTimes(1)
  })

  it('avoids transient scrollbar flash during tab resize and enables overflow-y-auto only when clamped', () => {
    const originalResizeObserver = globalThis.ResizeObserver
    const originalInnerHeight = window.innerHeight
    let resizeCallback: ResizeObserverCallback | null = null
    const observedElements: Element[] = []
    class MockResizeObserver implements ResizeObserver {
      constructor(cb: ResizeObserverCallback) {
        resizeCallback = cb
      }
      observe(target: Element) {
        observedElements.push(target)
      }
      unobserve() {}
      disconnect() {}
    }
    globalThis.ResizeObserver = MockResizeObserver as unknown as typeof ResizeObserver

    try {
      vi.useFakeTimers()
      const bridge = new MockBridge(false)
      const spySend = vi.spyOn(bridge, 'sendCommand')
      const { container } = renderWithProviders(<SettingsCenter initialTab="taskbar" />, bridge)
      act(() => {
        vi.advanceTimersByTime(50)
      })

      const header = container.querySelector('header') as HTMLElement
      const scrollWrapper = header.nextElementSibling as HTMLElement
      const contentEl = scrollWrapper.firstElementChild as HTMLElement

      // When content fits within 640 DIP, keep overflow-y-hidden even if current viewport is mid-animation
      expect(scrollWrapper.className).toContain('overflow-y-hidden')
      expect(scrollWrapper.className).not.toContain('overflow-y-auto')
      expect(contentEl.className).toContain('shrink-0')
      expect(observedElements).toContain(header)
      expect(observedElements).toContain(contentEl)

      const headerHeight = 36
      let contentHeight = 339.875
      vi.spyOn(header, 'getBoundingClientRect').mockImplementation(
        () =>
          ({
            height: headerHeight,
            width: 520,
            top: 0,
            left: 0,
            bottom: headerHeight,
            right: 520,
            x: 0,
            y: 0,
            toJSON: () => ({}),
          }) as DOMRect,
      )
      vi.spyOn(contentEl, 'getBoundingClientRect').mockImplementation(
        () =>
          ({
            height: contentHeight,
            width: 520,
            top: 36,
            left: 0,
            bottom: 36 + contentHeight,
            right: 520,
            x: 0,
            y: 36,
            toJSON: () => ({}),
          }) as DOMRect,
      )
      Object.defineProperty(contentEl, 'scrollHeight', {
        configurable: true,
        get: () => Math.round(contentHeight),
      })

      // Height-only window resize events during animation must not spam resizeSettingsWindow or flash scrollbars
      Object.defineProperty(window, 'innerHeight', { configurable: true, value: 300 })
      spySend.mockClear()
      act(() => {
        resizeCallback?.([], {} as ResizeObserver)
      })
      expect(spySend).toHaveBeenCalledWith('resizeSettingsWindow', { heightDip: 376 })
      expect(scrollWrapper.className).toContain('overflow-y-hidden')

      spySend.mockClear()
      act(() => {
        window.dispatchEvent(new Event('resize'))
      })
      expect(spySend).not.toHaveBeenCalled()

      // If viewport settles smaller than desired height (monitor work-area clamp), enable scrolling after settle
      act(() => {
        vi.advanceTimersByTime(300)
      })
      expect(scrollWrapper.className).toContain('overflow-y-auto')
      // Reset viewport height and grow content past 640 DIP -> clamps at 640 and keeps overflow-y-auto
      Object.defineProperty(window, 'innerHeight', { configurable: true, value: 768 })
      contentHeight = 720
      spySend.mockClear()
      act(() => {
        resizeCallback?.([], {} as ResizeObserver)
      })
      expect(spySend).toHaveBeenCalledWith('resizeSettingsWindow', { heightDip: 640 })
      expect(scrollWrapper.className).toContain('overflow-y-auto')

      // Shrinking back within 640 DIP immediately disables scrollbar again to prevent transient reflow
      contentHeight = 296
      spySend.mockClear()
      act(() => {
        resizeCallback?.([], {} as ResizeObserver)
      })
      expect(spySend).toHaveBeenCalledWith('resizeSettingsWindow', { heightDip: 332 })
      expect(scrollWrapper.className).toContain('overflow-y-hidden')
    } finally {
      vi.useRealTimers()
      Object.defineProperty(window, 'innerHeight', { configurable: true, value: originalInnerHeight })
      globalThis.ResizeObserver = originalResizeObserver
    }
  })
})
