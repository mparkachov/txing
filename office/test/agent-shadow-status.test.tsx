import { describe, expect, test } from 'bun:test'
import { renderToStaticMarkup } from 'react-dom/server'
import tbotDeviceAdapter from '../../devices/tbot/web/tbot-adapter'
import virtualQuadAdapter from '../../devices/virtual-quad/web/virtual-quad-adapter'
import { readAgentStatus } from '../src/agent-shadow-status'
import { readAgentConversationRun } from '../src/agent-conversation'
import { AgentChat } from '../src/AgentChat'
import CapabilityStack from '../src/CapabilityStack'

const now = 1_700_000_000_000
const reported = {
  lifecycle: { state: 'running', verifiedAt: now / 1000 - 60 },
  activation: { id: 'quad-1', startedAt: now / 1000 - 140, deadline: now / 1000 + 120 },
  run: { id: 'run-1', readinessProfile: 'live-mcp' },
  runtime: {
    runId: 'run-1',
    sampledAt: now / 1000,
    chat: {
      available: true, verifiedAt: now / 1000 - 30, live: { state: 'connected', videoConnected: false },
      model: { id: 'gpt-6.3-astra', state: 'verified' }, mcp: { state: 'verified' },
    },
    mavlink: { state: 'connected' },
    video: { state: 'connected' },
    control: { state: 'observing' },
  },
}
const read = (patch: Partial<typeof reported> = {}, sessionId: string | null = 'quad-1') =>
  readAgentStatus({ state: { reported: { ...reported, ...patch } } }, now, sessionId).label

describe('virtual quad agent shadow status', () => {
  test('hosted availability requires fresh same-run proof, independent of Live video', () => {
    const time = now / 1000
    const verified = {
      available: true, verifiedAt: time - 40, live: { state: 'connected', videoConnected: false },
      model: { id: 'gpt-6-luna', state: 'verified' }, mcp: { state: 'verified' },
    }
    const liveShadow = (chat: unknown, runtime = {}) => ({ state: { reported: {
      ...reported, activation: { ...reported.activation, startedAt: time - 90 },
      run: { id: 'run-1', readinessProfile: 'live-mcp' },
      runtime: { ...reported.runtime, sampledAt: time, chat, ...runtime },
    } } })
    const hosted = (chat: unknown, runtime = {}, offset = 0) =>
      readAgentStatus(liveShadow(chat, runtime), now + offset, 'quad-1')
    const discover = (chat: unknown) => readAgentConversationRun(liveShadow(chat), 'quad', now, 'quad-1')
    expect(discover(undefined)).toBeNull()
    expect(discover(verified)).toMatchObject({ runId: 'run-1', requireLive: true })
    expect(hosted(verified)).toMatchObject({ active: true, liveVideoConnected: false, expiresAtMs: now + 15000 })
    expect(hosted({ ...verified, live: { state: 'connected', videoConnected: true } }))
      .toMatchObject({ active: true, liveVideoConnected: true })
    expect(hosted(verified, { runId: 'old' }).active).toBe(false)
    expect(hosted(verified, {}, 15000).active).toBe(false)
    for (const chat of [undefined, { ...verified, available: false }, { ...verified, verifiedAt: time + 1 },
      { ...verified, mcp: { state: 'granted' } }, { ...verified, live: { state: 'connecting' } },
      { ...verified, model: { state: 'verified', id: 'unexpected' } }]) expect(hosted(chat).active).toBe(false)
  })

  test('reports a verified running agent for the current simulator session and run', () => {
    expect(read()).toBe('running')
    expect(read({}, 'quad-2')).toBe('unavailable')
    expect(read({}, null)).toBe('unavailable')
    expect(read({ run: { ...reported.run, id: '' } })).toBe('unavailable')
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
    const shortDeadline = { state: { reported: { ...reported, activation: { id: 'quad-1', startedAt: now / 1000 - 140, deadline: now / 1000 + 1 } } } }
    const capped = readAgentStatus(shortDeadline, now, 'quad-1')
    expect(capped.active).toBe(true)
    if (capped.active) expect(capped.expiresAtMs).toBe(now + 1_000)
    expect(readAgentStatus(shortDeadline, now + 1_000, 'quad-1').label).toBe('expired')
  })

  test('distinguishes stopped, stopping and replacement startup', () => {
    expect(read({ lifecycle: { ...reported.lifecycle, state: 'stopped' } })).toBe('stopped')
    expect(read({ lifecycle: { ...reported.lifecycle, state: 'stopping' } })).toBe('stopping')
    expect(read({ lifecycle: { ...reported.lifecycle, state: 'stopping' } }, 'quad-2')).toBe('unavailable')
    expect(read({ lifecycle: { ...reported.lifecycle, state: 'starting' } })).toBe('starting')
  })

  test('only current startup checks are a transition and they leave chat unavailable', () => {
    for (const reason of ['mcp', 'live', 'verifying', 'configuration', 'service', 'mcp_failed', 'verification_failed']) {
      const chat = { ...reported.runtime.chat, available: false, reason }
      const shadow = { state: { reported: { ...reported, runtime: { ...reported.runtime, chat } } } }
      const status = readAgentStatus(shadow, now, 'quad-1')
      const waiting = ['mcp', 'live', 'verifying'].includes(reason)
      expect(status.active).toBe(false)
      expect(!status.active && status.transitionUntilMs).toBe(waiting ? now + 15_000 : undefined)
      expect(readAgentConversationRun(shadow, 'quad', now, 'quad-1')).toBeNull()
      expect(readAgentStatus(shadow, now + 15_000, 'quad-1')).not.toHaveProperty('transitionUntilMs')
    }
  })

  test('a fresh service sample with MCP still starting keeps the badge yellow and chat closed', () => {
    const startup = {
      available: false, reason: 'service', live: { state: 'disconnected' },
      mcp: { state: 'starting' }, model: { id: 'gpt-6.3-astra', state: 'pending' },
    }
    const shadow = (chat: unknown) => ({ state: { reported: {
      ...reported, runtime: { ...reported.runtime, chat },
    } } })
    for (const id of ['quad-1', undefined]) {
      const sample = shadow(startup)
      expect(readAgentStatus(sample, now, id)).toMatchObject({
        active: false, reason: 'starting conversation service', transitionUntilMs: now + 15_000,
      })
      expect(readAgentConversationRun(sample, 'bot', now, id)).toBeNull()
      expect(readAgentStatus(sample, now + 15_000, id)).not.toHaveProperty('transitionUntilMs')
    }
    expect(readAgentStatus(shadow(startup), now, 'other')).not.toHaveProperty('transitionUntilMs')
    for (const change of [
      { mcp: { state: 'granted' } }, { mcp: { state: 'failed' } }, { model: { state: 'failed' } },
      { reason: 'configuration' }, { reason: 'verification_failed' }, { reason: 'mcp_failed' },
    ]) {
      const status = readAgentStatus(shadow({ ...startup, ...change }), now)
      expect(status.active).toBe(false)
      expect(!status.active && status.transitionUntilMs).toBeUndefined()
    }
  })

  test('explains unavailable verification without changing the badge state', () => {
    const status = (patch: Partial<typeof reported> = {}, sessionId: string | null = 'quad-1') =>
      readAgentStatus({ state: { reported: { ...reported, ...patch } } }, now, sessionId)
    expect(status({}, 'quad-2')).toEqual({ active: false, label: 'unavailable',
      reason: 'agent activation does not match the device session' })
    expect(status({}, null)).toEqual({ active: false, label: 'unavailable', reason: 'device session unverified' })
    expect(status({ run: { ...reported.run, id: '' } })).toEqual({ active: false, label: 'unavailable', reason: 'agent run missing' })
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
      simulationShutdown: { stopped: false, lastSessionId: null },
      agentStatus: {
        active: true, label: 'running', activationDeadlineMs: now + 120_000, expiresAtMs: now + 15_000, liveVideoConnected: false,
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
    expect(markup).toContain('catalog-status-capability-transition" role="img" aria-label="agent: stopping"')
    expect(markup).toContain('catalog-status-capability-active" title="video: active"')
  })

  test('MAVLink availability follows Sparkplug while the agent is starting', () => {
    const markup = renderToStaticMarkup(<CapabilityStack
      thingName="quad-1"
      label="Virtual quad"
      capabilities={['mavlink', 'agent']}
      sparkplugShadow={{ state: { reported: { payload: { metrics: { capability: { mavlink: true, agent: true } } } } } }}
      sparkplugShadowStatus="ready"
      agentStatus={{ active: false, label: 'starting' }}
    />)
    expect(markup).toContain('catalog-status-capability-active" title="mavlink: active"')
    expect(markup).toContain('catalog-status-capability-transition" role="img" aria-label="agent: starting"')
  })

  test('waiting for verification is yellow only while the sample and eligibility are current', () => {
    const render = (agent: boolean, until: number) => renderToStaticMarkup(
      <CapabilityStack thingName="bot" label="bot" capabilities={['agent']}
        sparkplugShadow={{ state: { reported: { payload: { metrics: { capability: { agent } } } } } }}
        sparkplugShadowStatus="ready" agentStatus={{ active: false, label: 'unavailable',
          reason: 'verifying status', transitionUntilMs: until }} />,
    )
    expect(render(true, Date.now() + 10_000)).toContain('catalog-status-capability-transition" role="img" aria-label="agent: verifying status"')
    expect(render(false, Date.now() + 10_000)).toContain('catalog-status-capability-inactive')
    expect(render(true, Date.now())).toContain('catalog-status-capability-inactive')
  })
})

test('a running lifecycle alone never exposes a chat or a green badge', () => {
  const { runtime, ...withoutRuntime } = reported
  for (const sample of [
    undefined,
    { ...runtime, mavlink: { state: 'connecting' } },
    { ...runtime, chat: undefined },
    { ...runtime, sampledAt: now / 1000 - 75, runId: 'previous-run' },
  ]) {
    const shadow = { state: { reported: { ...withoutRuntime, runtime: sample } } }
    expect(readAgentStatus(shadow, now).active).toBe(false)
    expect(readAgentConversationRun(shadow, 'tbot-test', now)).toBeNull()
  }
  const legacy = { state: { reported: { ...reported, run: { id: 'run-1' } } } }
  expect(readAgentStatus(legacy, now).active).toBe(false)
  expect(readAgentConversationRun(legacy, 'tbot-test', now)).toBeNull()
  expect(readAgentStatus(undefined, now).active).toBe(false)
})

test('TBot badges, chat and timeout follow the verified running agent with video off', () => {
  const nowMs = Date.now()
  const sample = { ...reported,
    activation: { id: 'tbot-activation', startedAt: Math.floor(nowMs / 1000) - 60, deadline: Math.floor(nowMs / 1000) + 120 },
    lifecycle: { state: 'running', verifiedAt: Math.floor(nowMs / 1000) },
    runtime: { ...reported.runtime, sampledAt: Math.floor(nowMs / 1000),
      chat: { ...reported.runtime.chat, verifiedAt: Math.floor(nowMs / 1000) },
      video: { state: 'disconnected' } },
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
    expect(badge(catalog)).toContain('catalog-status-capability-inactive" role="img" aria-label="agent: unavailable"')
    expect(badge(catalog, ready)).toContain('catalog-status-capability-active" role="img" aria-label="agent: running"')
    expect(badge(catalog, ready)).toContain('catalog-status-capability-inactive" title="video: inactive"')
    expect(badge(catalog, expiredVerification))
      .toContain('catalog-status-capability-inactive" role="img" aria-label="agent: unavailable"')
    expect(badge(catalog, ready, false)).toContain('catalog-status-capability-inactive" role="img" aria-label="agent: unavailable"')
  }

  const chat = (agentStatus: typeof ready, eligible = true, sparkplugReady = true) => renderToStaticMarkup(
    <AgentChat agentStatus={agentStatus} sparkplugShadow={projection(eligible)} sparkplugReady={sparkplugReady}
      discoveredRun={{ thingId: 'tbot', runId: 'run-1', deadlineMs: nowMs + 60_000 }}
      tokens={async () => { throw new Error('Rendering the static panel must not request credentials') }} />,
  )
  const hosted = chat({ ...ready, liveVideoConnected: true })
  expect(hosted).toContain('aria-label="GPT-Live receiving video"')
  expect(hosted.indexOf('Message to the agent')).toBeLessThan(hosted.indexOf('GPT-Live receiving video'))
  expect(hosted.indexOf('GPT-Live receiving video')).toBeLessThan(hosted.indexOf('Send message'))
  expect(hosted).not.toContain('<select')
  expect(hosted).not.toContain('Connecting…')
  const markup = chat(ready)
  expect(markup).toContain('class="card agent-chat-panel" aria-label="Agent chat"')
  expect(markup).toContain('GPT-Live video unavailable')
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
    validUntilMs: Math.min(sample.activation.deadline * 1_000, sample.runtime.sampledAt * 1_000 + 15_000),
  })
  expect(tbotDeviceAdapter.readNavigationTimeout?.({ sparkplug: projection(false), agentStatus: ready })).toBeNull()
  expect(tbotDeviceAdapter.readNavigationTimeout?.({
    sparkplug: projection(true),
    agentStatus: readAgentStatus(shadow, sample.activation.deadline * 1_000),
  })).toBeNull()
})
