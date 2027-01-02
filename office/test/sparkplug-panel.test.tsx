import { describe, expect, test } from 'bun:test'
import { renderToStaticMarkup } from 'react-dom/server'
import SparkplugPanel from '../src/SparkplugPanel'

describe('sparkplug panel', () => {
  test('renders a read-only strip without route-specific labels', () => {
    const markup = renderToStaticMarkup(
      <SparkplugPanel
        sparkplugRedcon={1}
        targetRedcon={null}
        isInteractive={false}
        isRedconCommandDisabled={false}
        isRedconSleepCommandDisabled={false}
        commandableRedconLevels={[1, 2, 3, 4]}
        onRedconSelect={() => {}}
      />,
    )

    expect(markup).toContain('class="sparkplug-strip"')
    expect(markup).toContain('data-sparkplug-mode="readonly"')
    expect(Array.from(markup.matchAll(/title="([^"]+)"/g), match => match[1])).toEqual([
      'REDCON 1 · Hot Rig · Red',
      'REDCON 2 · Ember Watch · Orange',
      'REDCON 3 · Torch-Up · Yellow',
      'REDCON 4 · Cold Camp · Green',
    ])
    expect(markup).not.toContain('>BOT<')
    expect(markup).not.toContain('>REDCON<')
    expect(markup).toContain('sparkplug-redcon-button')
    expect(markup).not.toContain('sparkplug-device-button')
    expect(markup).not.toContain('status-battery-shell')
    expect(markup).not.toContain('status-switch-track')
  })

  test('renders a read-only strip without manual detail affordances', () => {
    const markup = renderToStaticMarkup(
      <SparkplugPanel
        sparkplugRedcon={2}
        targetRedcon={null}
        isInteractive={false}
        isRedconCommandDisabled={false}
        isRedconSleepCommandDisabled={false}
        commandableRedconLevels={[1, 2, 3, 4]}
        onRedconSelect={() => {}}
      />,
    )

    expect(markup).toContain('data-sparkplug-mode="readonly"')
    expect(markup).not.toContain('sparkplug-device-button')
    expect(markup).not.toContain('Show device details')
    expect(markup).toContain('aria-label="REDCON 4 · Cold Camp · Green"')
    expect(markup).toMatch(/aria-label="REDCON 4 · Cold Camp · Green"[^>]*disabled/)
  })

  test('renders an interactive redcon control without route-specific affordances', () => {
    const markup = renderToStaticMarkup(
      <SparkplugPanel
        sparkplugRedcon={4}
        targetRedcon={null}
        isInteractive={true}
        isRedconCommandDisabled={false}
        isRedconSleepCommandDisabled={false}
        commandableRedconLevels={[1, 2, 3, 4]}
        onRedconSelect={() => {}}
      />,
    )

    expect(markup).toContain('data-sparkplug-mode="interactive"')
    expect(markup).toContain('aria-label="Set REDCON 1 · Hot Rig · Red"')
    expect(markup).toContain('aria-label="Set REDCON 4 · Cold Camp · Green"')
    expect(markup).toMatch(
      /aria-label="Set REDCON 1 · Hot Rig · Red"[\s\S]*aria-label="Set REDCON 2 · Ember Watch · Orange"[\s\S]*aria-label="Set REDCON 3 · Torch-Up · Yellow"[\s\S]*aria-label="Set REDCON 4 · Cold Camp · Green"/,
    )
    expect(markup).toContain('sparkplug-redcon-line')
    expect(markup).not.toContain('status-switch-track')
    expect(markup).not.toContain('status-battery-shell')
    expect(markup).not.toContain('>BOT<')
    expect(markup).not.toContain('>REDCON<')
    expect(markup).toMatch(
      /aria-label="Set REDCON 4 · Cold Camp · Green"[^>]*aria-pressed="true"(?![^>]*disabled)/,
    )
    expect(markup).not.toContain('Show bot device details')
    expect(markup).not.toContain('sparkplug-device-glyph-details')
  })

  test('renders current REDCON while only enabling commandable levels', () => {
    const markup = renderToStaticMarkup(
      <SparkplugPanel
        sparkplugRedcon={4}
        targetRedcon={null}
        isInteractive={true}
        isRedconCommandDisabled={false}
        isRedconSleepCommandDisabled={false}
        commandableRedconLevels={[4, 3]}
        onRedconSelect={() => {}}
      />,
    )

    expect(markup).toMatch(/aria-label="Set REDCON 3 · Torch-Up · Yellow"[^>]*(?!disabled)/)
    expect(markup).toMatch(/aria-label="REDCON 2 · Ember Watch · Orange"[^>]*disabled/)
    expect(markup).toMatch(/aria-label="REDCON 1 · Hot Rig · Red"[^>]*disabled/)
    expect(markup).toMatch(
      /aria-label="Set REDCON 4 · Cold Camp · Green"[^>]*aria-pressed="true"/,
    )
  })

  test('shows pending target styling for the generic current-thing panel', () => {
    const markup = renderToStaticMarkup(
      <SparkplugPanel
        sparkplugRedcon={1}
        targetRedcon={2}
        isInteractive={true}
        isRedconCommandDisabled={false}
        isRedconSleepCommandDisabled={false}
        commandableRedconLevels={[1, 2, 3, 4]}
        onRedconSelect={() => {}}
      />,
    )

    expect(markup).toContain('sparkplug-redcon-button-pending')
    expect(markup).toContain('sparkplug-redcon-target-arrow')
    expect(markup).not.toContain('sparkplug-device-button')
    expect(markup).not.toContain('Hide bot device details')
  })

  test('allows virtual quad REDCON 4 during a pending REDCON 1', () => {
    const markup = renderToStaticMarkup(<SparkplugPanel
      sparkplugRedcon={2}
      targetRedcon={1}
      isInteractive={true}
      isRedconCommandDisabled={true}
      isRedconSleepCommandDisabled={false}
      commandableRedconLevels={[1, 4]}
      onRedconSelect={() => {}}
    />)
    expect(markup).toMatch(/aria-label="Set REDCON 1[^"]*"[^>]*disabled/)
    expect(markup).toMatch(/aria-label="REDCON 2[^"]*"[^>]*aria-pressed="true"[^>]*disabled/)
    const stop = markup.match(/<button[^>]+aria-label="Set REDCON 4[^"]*"[^>]*>/)?.[0]
    expect(stop).toBeDefined()
    expect(stop).not.toContain('disabled')
  })
})
