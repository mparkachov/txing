import { describe, expect, test } from 'bun:test'
import { renderToStaticMarkup } from 'react-dom/server'
import tbotDeviceAdapter from '../../devices/tbot/web/tbot-adapter'
import virtualQuadAdapter from '../../devices/virtual-quad/web/virtual-quad-adapter'
import { readAgentStatus } from '../src/agent-shadow-status'
import { AgentChat } from '../src/AgentChat'
import CapabilityStack from '../src/CapabilityStack'

const now = 1_700_000_000_000
const reported = {
  lifecycle: { state: 'running', verifiedAt: now / 1000 - 60 },
  activation: { id: 'quad-1', deadline: now / 1000 + 120 },
  run: { id: 'run-1' },
  runtime: {
    runId: 'run-1',
    sampledAt: now / 1000 - 60,
    mavlink: { state: 'connected' },
    video: { state: 'connected' },
    control: { state: 'observing' },
  },
}
const read = (patch: Partial<typeof reported> = {}, sessionId: string | null = 'quad-1') =>
  readAgentStatus({ state: { reported: { ...reported, ...patch } } }, now, sessionId).label

describe('virtual quad agent shadow status', () => {
  test('reports a verified running agent for the current simulator session and run', () => {
    expect(read()).toBe('running')
    expect(read({}, 'quad-2')).toBe('unavailable')
    expect(read({}, null)).toBe('unavailable')
    expect(read({ run: { id: '' } })).toBe('unavailable')
    expect(read({ lifecycle: { ...reported.lifecycle, verifiedAt: now / 1000 - 83 } })).toBe('running')
    expect(read({ lifecycle: { ...reported.lifecycle, verifiedAt: now / 1000 - 135 } })).toBe('unavailable')
    expect(read({ lifecycle: { ...reported.lifecycle, verifiedAt: now / 1000 + 1 } })).toBe('unavailable')
    expect(read({ activation: { ...reported.activation, deadline: now / 1000 } })).toBe('expired')
  })

  test('expires verification at exactly 135 seconds while retaining the activation deadline', () => {
    const lifecycle = { ...reported.lifecycle, verifiedAt: now / 1000 - 134 }
    const shadow = { state: { reported: { ...reported, lifecycle } } }
    const before = readAgentStatus(shadow, now + 999, 'quad-1')
    expect(before.active).toBe(true)
    if (before.active) expect(before.expiresAtMs).toBe(now + 1_000)
    expect(readAgentStatus(shadow, now + 1_000, 'quad-1')).toEqual({
      active: false, label: 'unavailable', reason: 'agent verification expired',
    })
    const shortDeadline = { state: { reported: { ...reported, activation: { id: 'quad-1', deadline: now / 1000 + 1 } } } }
    const capped = readAgentStatus(shortDeadline, now, 'quad-1')
    expect(capped.active).toBe(true)
    if (capped.active) expect(capped.expiresAtMs).toBe(now + 1_000)
    expect(readAgentStatus(shortDeadline, now + 1_000, 'quad-1').label).toBe('expired')
  })

  test('distinguishes stopped, stopping and replacement startup', () => {
    expect(read({ lifecycle: { ...reported.lifecycle, state: 'stopped' } })).toBe('stopped')
    expect(read({ lifecycle: { ...reported.lifecycle, state: 'stopping' } })).toBe('stopping')
    expect(read({ lifecycle: { ...reported.lifecycle, state: 'starting' } })).toBe('starting')
  })

  test('explains unavailable verification without changing the badge state', () => {
    const status = (patch: Partial<typeof reported> = {}, sessionId: string | null = 'quad-1') =>
      readAgentStatus({ state: { reported: { ...reported, ...patch } } }, now, sessionId)
    expect(status({}, 'quad-2')).toEqual({ active: false, label: 'unavailable',
      reason: 'agent activation does not match the device session' })
    expect(status({ run: { id: '' } })).toEqual({ active: false, label: 'unavailable', reason: 'agent run missing' })
    expect(status({ lifecycle: { ...reported.lifecycle, verifiedAt: now / 1000 - 135 } })).toEqual({
      active: false, label: 'unavailable', reason: 'agent verification expired',
    })
    expect(status({ lifecycle: { ...reported.lifecycle, verifiedAt: now / 1000 + 1 } })).toEqual({
      active: false, label: 'unavailable', reason: 'agent verification time is in the future',
    })
  })

  test('fences catalog readiness and observer status against the same session as the live view', () => {
    const target = { kind: 'device', groupId: 'town-test', edgeNodeId: 'cloud-test', deviceId: 'virtual-quad-test' } as const
    const simulation = { state: { reported: {
      phase: 'operational', sessionId: 'quad-1', terminalRevision: 1,
      availabilityWatermarkMs: now - 1_000, availabilityExpiresAtMs: now + 5_000,
    } } }
    const sparkplug = (sessionId: string, redcon = 1, timestamp = now) => ({
      state: { reported: {
        topic: { ...target, messageType: 'DDATA' },
        payload: { timestamp, metrics: { redcon, virtualQuad: { sessionId }, capability: { mavlink: true, video: redcon === 1 } } },
      } },
    })
    const status = (projection: unknown, at = now) =>
      virtualQuadAdapter.readCatalogStatus(target, { simulation, sparkplug: projection, agent: { state: { reported } } }, at)

    expect(status(sparkplug('quad-1'))).toEqual({
      redcon: 1,
      agentStatus: {
        active: true, label: 'running', activationDeadlineMs: now + 120_000, expiresAtMs: now + 75_000,
      },
      simulationExpiresAtMs: now + 5_000,
    })
    const degraded = status(sparkplug('quad-1', 2))
    expect(degraded.redcon).toBe(2)
    expect(degraded.agentStatus?.active).toBe(true)
    for (const stale of [
      status(sparkplug('previous-session')),
      status(sparkplug('quad-1', 1, now - 1_001)),
      status(sparkplug('quad-1'), now + 5_000),
    ]) {
      expect(stale.redcon).toBe(3)
      expect(stale.agentStatus?.active).toBe(false)
      expect(stale.simulationExpiresAtMs).toBeNull()
    }
  })

  test('uses the observer state for the agent dot while retaining other capability projections', () => {
    const markup = renderToStaticMarkup(<CapabilityStack
      thingName="quad-1"
      label="Virtual quad"
      capabilities={['agent', 'video']}
      sparkplugShadow={{ state: { reported: { payload: { metrics: { capability: { agent: true, video: true } } } } } }}
      sparkplugShadowStatus="ready"
      agentStatus={{ active: false, label: 'stopping' }}
    />)
    expect(markup).toContain('catalog-status-capability-inactive" title="agent: stopping"')
    expect(markup).toContain('catalog-status-capability-active" title="video: active"')
  })

  test('MAVLink availability follows Sparkplug while the agent is starting', () => {
    const markup = renderToStaticMarkup(<CapabilityStack
      thingName="quad-1"
      label="Virtual quad"
      capabilities={['mavlink', 'agent']}
      sparkplugShadow={{ state: { reported: { payload: { metrics: { capability: { mavlink: true } } } } } }}
      sparkplugShadowStatus="ready"
      agentStatus={{ active: false, label: 'starting' }}
    />)
    expect(markup).toContain('catalog-status-capability-active" title="mavlink: active"')
  })
})

test('a verified running lifecycle is independent of the runtime media sample', () => {
  const { runtime, ...withoutRuntime } = reported
  expect(readAgentStatus({ state: { reported: withoutRuntime } }, now).active).toBe(true)
  for (const sample of [
    { ...runtime, mavlink: { state: 'connecting' } },
    { ...runtime, video: { state: 'disconnected' } },
    { ...runtime, sampledAt: now / 1000 - 75, runId: 'previous-run' },
  ]) {
    expect(readAgentStatus({ state: { reported: { ...withoutRuntime, runtime: sample } } }, now).active).toBe(true)
  }
  expect(readAgentStatus({ state: { reported: { ...reported, lifecycle: { state: 'running' } } } }, now).active)
    .toBe(false)
  expect(readAgentStatus(undefined, now).active).toBe(false)
})

test('TBot badges, chat and timeout follow the verified running agent with video off', () => {
  const nowMs = Date.now()
  const sample = { ...reported,
    activation: { id: 'tbot-activation', deadline: Math.floor(nowMs / 1000) + 120 },
    lifecycle: { state: 'running', verifiedAt: Math.floor(nowMs / 1000) },
    runtime: { ...reported.runtime, video: { state: 'disconnected' } },
  }
  const shadow = { state: { reported: sample } }
  const ready = readAgentStatus(shadow, nowMs)
  const projection = (agent: boolean) => ({
    state: { reported: { payload: { metrics: { redcon: 2, capability: { agent, video: false } } } } },
  })
  const expiredVerification = { ...ready, expiresAtMs: nowMs }
  const badge = (catalog: boolean, agentStatus?: typeof ready, eligible = true) => renderToStaticMarkup(
    <CapabilityStack thingName="tbot" label="TBot" capabilities={['sparkplug', 'agent', 'video']}
      sparkplugShadow={catalog ? projection(eligible) : { namedShadows: { sparkplug: projection(eligible) } }}
      sparkplugShadowStatus="ready" agentStatus={agentStatus} />,
  )
  for (const catalog of [true, false]) {
    expect(badge(catalog)).toContain('catalog-status-capability-inactive" title="agent: unavailable"')
    expect(badge(catalog, ready)).toContain('catalog-status-capability-active" title="agent: running"')
    expect(badge(catalog, ready)).toContain('catalog-status-capability-inactive" title="video: inactive"')
    expect(badge(catalog, expiredVerification))
      .toContain('catalog-status-capability-inactive" title="agent: unavailable"')
    expect(badge(catalog, ready, false)).toContain('catalog-status-capability-inactive" title="agent: unavailable"')
  }

  const chat = (agentStatus: typeof ready, eligible = true, sparkplugReady = true) => renderToStaticMarkup(
    <AgentChat agentStatus={agentStatus} sparkplugShadow={projection(eligible)} sparkplugReady={sparkplugReady}
      discoveredRun={{ thingId: 'tbot', runId: 'run-1', deadlineMs: nowMs + 60_000 }}
      tokens={async () => { throw new Error('Rendering the static panel must not request credentials') }} />,
  )
  const markup = chat(ready)
  expect(markup).toContain('class="card agent-chat-panel" aria-label="Agent chat"')
  expect(markup).toContain('Connecting…')
  expect(markup).not.toContain('<h2')
  expect(markup).not.toContain('>Connect</button>')
  expect(markup).not.toContain('Enable parameter queries')
  expect(markup).not.toContain('Use local agent')
  expect(markup).toContain('<input type="text" aria-label="Message to the agent"')
  expect(markup).toContain('type="submit" class="agent-chat-send" aria-label="Send message"')
  expect(chat({ active: false, label: 'starting' })).toBe('')
  expect(chat(expiredVerification)).toBe('')
  expect(chat(ready, false)).toBe('')
  expect(chat(ready, true, false)).toBe('')

  const timeout = tbotDeviceAdapter.readNavigationTimeout?.({ sparkplug: projection(true), agentStatus: ready })
  expect(timeout).toEqual({
    label: 'Agent time remaining',
    deadlineMs: sample.activation.deadline * 1_000,
    validUntilMs: Math.min(sample.activation.deadline * 1_000, sample.lifecycle.verifiedAt * 1_000 + 135_000),
  })
  expect(tbotDeviceAdapter.readNavigationTimeout?.({ sparkplug: projection(false), agentStatus: ready })).toBeNull()
  expect(tbotDeviceAdapter.readNavigationTimeout?.({
    sparkplug: projection(true),
    agentStatus: readAgentStatus(shadow, sample.activation.deadline * 1_000),
  })).toBeNull()
})
