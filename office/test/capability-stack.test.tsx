import { describe, expect, test } from 'bun:test'
import { renderToStaticMarkup } from 'react-dom/server'
import { readFileSync } from 'node:fs'
import CapabilityStack from '../src/CapabilityStack'
import { parseCapabilitiesSet } from '../src/catalog-api'
import { listDeviceWebAdapters } from '../src/device-registry'
import type { ShutdownStatus } from '../src/agent-shutdown'

function expectBadgeDescriptions(markup: string, expected: string[]) {
  const labels = Array.from(markup.matchAll(/role="img" aria-label="([^"]+)"/g), match => match[1])
  const titles = Array.from(markup.matchAll(/title="([^"]+)"/g), match => match[1])
  expect(labels).toEqual(expected)
  expect(titles).toEqual(expected)
}

describe('capability stack', () => {
  test('Agent shutdown uses the same short tooltip and accessible name in both views', () => {
    const projection = { state: { reported: { payload: { metrics: {
      redcon: 4, capability: { agent: false, video: false },
    } } } } }
    const render = (shutdown: ShutdownStatus, header: boolean) => renderToStaticMarkup(
      <CapabilityStack thingName="bot" label="bot" capabilities={['agent', 'video']}
        className={header ? 'navigation-capabilities' : undefined}
        sparkplugShadow={header ? { namedShadows: { sparkplug: projection } } : projection}
        sparkplugShadowStatus="ready" shutdown={shutdown} agentStatus={{ active: false, label: 'stopped' }} />,
    )
    for (const header of [false, true]) {
      for (const [state, label, tone] of [
        ['pending', 'Shutting down', 'transition'], ['pending', 'Agent terminating', 'transition'],
        ['delayed', 'Shutdown delayed', 'transition'], ['unverified', 'Shutdown unverified', 'inactive'],
        ['verified', 'Agent terminated at 12:00', 'inactive'],
        ['verified', 'No agent launched', 'inactive'],
      ] as const) {
        const html = render({ state, label }, header)
        const status = tone === 'transition' ? 'stopping' : 'inactive'
        expectBadgeDescriptions(html, ['video: inactive', `agent: ${status}`])
        expect(html).toContain(`catalog-status-capability-${tone}" title="agent: ${status}"`)
        expect(html).not.toContain(label)
        expect(html.replace(/<[^>]*>/g, '')).toBe('videoagent')
      }
    }
  })

  test('a transition applies only to its capability and expires without changing availability', () => {
    const now = Date.now()
    const render = (expiresAtMs: number, messageType = 'DDATA') => renderToStaticMarkup(
      <CapabilityStack thingName="bot" label="bot" capabilities={['video', 'power', 'mcp']}
        sparkplugShadowStatus="ready" sparkplugShadow={{ state: { reported: {
          topic: { messageType }, payload: { metrics: { capability: { video: true, power: true, mcp: false } } },
        } } }} transitions={{ video: { label: 'stopping', expiresAtMs }, mcp: { label: 'starting', expiresAtMs } }} />,
    )
    const moving = render(now + 10_000)
    expect(moving).toContain('catalog-status-capability-transition" title="video: stopping"')
    expect(moving).toContain('catalog-status-capability-transition" title="mcp: starting"')
    expect(moving).toContain('catalog-status-capability-active" title="power: active"')
    const expired = render(now)
    expect(expired).toContain('catalog-status-capability-active" title="video: active"')
    expect(expired).toContain('catalog-status-capability-inactive" title="mcp: inactive"')
    expect(render(now + 10_000, 'DDEATH')).not.toContain('catalog-status-capability-transition')
  })

  test('renders visible active and inactive capability status chips', () => {
    const markup = renderToStaticMarkup(
      <CapabilityStack
        thingName="bot"
        label="bot"
        capabilities={['sparkplug', 'ble', 'power', 'board', 'mcp', 'video']}
        sparkplugShadow={{
          state: {
            reported: {
              payload: {
                metrics: {
                  capability: {
                    sparkplug: true,
                    ble: true,
                    power: false,
                  },
                },
              },
            },
          },
        }}
        sparkplugShadowStatus="ready"
      />,
    )

    expect(markup).toContain('aria-label="Capability status for bot"')
    expect(markup).toMatch(
      /title="video: inactive"[\s\S]*title="mcp: inactive"[\s\S]*title="board: inactive"[\s\S]*title="power: inactive"[\s\S]*title="ble: active"/,
    )
    expect(markup).not.toContain('title="sparkplug: active"')
    expect(markup).toContain('catalog-status-capability-active')
    expect(markup).toContain('catalog-status-capability-inactive')
  })

  test('supports navigation-specific layout class without changing status rules', () => {
    const markup = renderToStaticMarkup(
      <CapabilityStack
        thingName="raspi"
        label="raspi"
        capabilities={['sparkplug', 'ble']}
        sparkplugShadow={null}
        sparkplugShadowStatus="loading"
        className="navigation-capabilities"
      />,
    )

    expect(markup).toContain('catalog-status-capabilities navigation-capabilities')
    expect(markup).not.toContain('title="sparkplug: inactive"')
    expect(markup).toContain('title="ble: inactive"')
  })

  test('renders Thread as active from the Sparkplug projection for power-si', () => {
    const markup = renderToStaticMarkup(
      <CapabilityStack
        thingName="power-si-001"
        label="Power SI"
        capabilities={['sparkplug', 'thread', 'power']}
        sparkplugShadow={{
          state: {
            reported: {
              payload: {
                metrics: {
                  capability: {
                    sparkplug: true,
                    thread: true,
                    power: false,
                  },
                },
              },
            },
          },
        }}
        sparkplugShadowStatus="ready"
      />,
    )

    expect(markup).toContain('title="thread: active"')
    expect(markup).toContain('title="power: inactive"')
    expect(markup).not.toContain('title="sparkplug: active"')
  })

  test('omits the capability row for a thing that only declares Sparkplug', () => {
    const markup = renderToStaticMarkup(
      <CapabilityStack
        thingName="raspi"
        label="raspi"
        capabilities={['sparkplug']}
        sparkplugShadow={null}
        sparkplugShadowStatus="loading"
      />,
    )

    expect(markup).toBe('')
  })

  test('requires both the reported simulation bit and matching unexpired health', () => {
    const now = Date.now()
    const renderBadge = (simulation: boolean, simulationExpiresAtMs: number | null) => renderToStaticMarkup(
      <CapabilityStack thingName="virtual-quad" label="Virtual quad" capabilities={['simulation']}
        sparkplugShadow={{ state: { reported: { payload: { metrics: { capability: { simulation } } } } } }}
        sparkplugShadowStatus="ready" simulationExpiresAtMs={simulationExpiresAtMs} />,
    )
    expect(renderBadge(true, now + 60_000)).toContain('title="simulation: active"')
    expect(renderBadge(false, now + 60_000)).toContain('title="simulation: inactive"')
    expect(renderBadge(true, now)).toContain('title="simulation: inactive"')
    expect(renderBadge(true, null)).toContain('title="simulation: inactive"')
  })

  for (const { type } of listDeviceWebAdapters()) {
    test(`${type} shows matching capability tooltips and accessible names in the catalog and header`, () => {
      const manifest = Bun.TOML.parse(readFileSync(
        new URL(`../../devices/${type}/manifest.toml`, import.meta.url), 'utf8',
      )) as { capabilities: string[] }
      const capabilities = parseCapabilitiesSet(manifest.capabilities.join(','))
      const availability = capabilities.map((name, index) => [name, index % 2 === 0] as const)
      const sparkplug = { state: { reported: { payload: { metrics: {
        redcon: 2, capability: Object.fromEntries(availability),
      } } } } }
      const expiresAtMs = Date.now() + 60_000
      const common = { thingName: type, label: type, capabilities, sparkplugShadowStatus: 'ready',
        simulationExpiresAtMs: expiresAtMs,
        agentStatus: { active: true, label: 'running', expiresAtMs, activationDeadlineMs: expiresAtMs } } as const
      const catalog = renderToStaticMarkup(<CapabilityStack {...common} sparkplugShadow={sparkplug} />)
      const device = renderToStaticMarkup(<CapabilityStack {...common}
        sparkplugShadow={{ namedShadows: { sparkplug } }} className="navigation-capabilities" />)
      const expected = availability.filter(([name]) => name !== 'sparkplug').reverse()
        .map(([name, active]) => `${name}: ${active ? 'active' : 'inactive'}`)
      expectBadgeDescriptions(catalog, expected)
      expectBadgeDescriptions(device, expected)
    })
  }
})
