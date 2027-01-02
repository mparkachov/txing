import { expect, test } from 'bun:test'
import { renderToStaticMarkup } from 'react-dom/server'
import quad from '../../devices/virtual-quad/web/virtual-quad-adapter'
import { displayRedcon, readShutdown, type ShutdownStatus } from '../src/agent-shutdown'
import { recordDeviceTransitions } from '../src/device-transition-events'
import CapabilityStack from '../src/CapabilityStack'
import SparkplugPanel from '../src/SparkplugPanel'

const now = 110_000
const sparkplug = { version: 12, state: { reported: {
  topic: { messageType: 'DDATA' }, projection: { observedAt: 101_000 },
  payload: { timestamp: 100_501, metrics: { redcon: 4, capability: { agent: false } } },
} } }
const controller = {
  sourceTimestampMs: 100_501, projectionVersion: 12, observed: true, active: false,
  inactiveObservedAt: 101, lastRunId: 'run-2', unverifiedSince: 0,
}
const lastShutdown = {
  activationId: 'a', runId: 'run-2', microvmId: 'vm-2', reason: 'device_inactive',
  outcome: 'terminated', requestedAt: 101, terminatedAtMs: 103_125, verifiedAt: 104,
}
const stopped = {
  lifecycle: { state: 'stopped' }, controller, lastShutdown,
  activation: { id: 'a', startedAt: 10, deadline: 3010 },
}
const stopping = {
  ...stopped, lifecycle: { state: 'stopping' }, run: { id: 'run-2', microvmId: 'vm-2' },
  controller: { ...controller, runPhase: 'stopping', runActivationId: 'a', stopRequestedAt: 101 },
}
const shadow = (reported: unknown) => ({ state: { reported } })
const status = (reported: unknown, time = now) =>
  readShutdown(4, true, { namedShadows: { sparkplug } }, shadow(reported), time)!

test('sleep remains provisional after a request, becomes delayed, then verifies from AWS evidence', () => {
  const running = { ...stopped, lifecycle: { state: 'running' }, run: stopping.run }
  expect(status(running).label).toBe('Shutting down')
  expect(status(running, 221_000).state).toBe('delayed')
  expect(status(stopping, 220_999).label).toBe('Agent terminating')
  expect(status(stopping, 221_000).state).toBe('delayed')
  const previous = { ...stopped, controller: { ...controller, projectionVersion: 11, sourceTimestampMs: 99_000 } }
  expect(status(previous, 102_000).state).toBe('pending')
  expect(status(previous).state).toBe('unverified')
  expect(status(stopped).state).toBe('verified')
  expect(status(stopped).label).toContain('1970-01-01T00:01:43.125Z')
  expect(status(stopped, now + 86_400_000).state).toBe('verified')
  expect(status({ ...stopped, lastShutdown: { ...lastShutdown, terminatedAtMs: undefined } }).label)
    .toBe('Agent termination verified')
})

test('missing, conflicting or stale evidence cannot finish a replacement or a later sleep', () => {
  for (const invalid of [
    null, { lifecycle: stopped.lifecycle }, { ...stopped, lastShutdown: null },
    { ...stopped, activation: { ...stopped.activation, id: 'b' } },
    { ...stopped, lastError: 'unverified' }, { ...stopped, endpoint: 'leftover' },
    { ...stopped, runtime: {} }, { ...stopping, run: { id: 'run-2' } },
    ...[{ lastRunId: 'replacement' }, { unverifiedSince: 103 }, { pendingCleanup: ['unknown'] },
      { launchRequest: 'unresolved' }, { runActivationId: 'a' }, { runPhase: 'reserved' },
      { projectionVersion: 11 }, { sourceTimestampMs: 100_500 }, { inactiveObservedAt: 120 },
      { active: true }, { observed: false }].map(change => ({ ...stopped, controller: { ...controller, ...change } })),
    ...[{ microvmId: null }, { outcome: 'terminating' }, { reason: 'hosting_cutoff' }, { verifiedAt: 111 },
      { verifiedAt: 100 }, { requestedAt: 105 }, { terminatedAtMs: 105_000 }, { terminatedAtMs: 990 }]
      .map(change => ({ ...stopped, lastShutdown: { ...lastShutdown, ...change } })),
  ]) expect(status(invalid).state).toBe('unverified')
  expect(readShutdown(4, true, null, shadow(stopped), now)?.state).toBe('unverified')
  expect(readShutdown(4, true, { ...sparkplug, version: 13 }, shadow(stopped), now)?.state).toBe('unverified')
})

test('verified inactivity without a launch and cutoff reconciliation are distinct from a terminal VM', () => {
  const noLaunch = { lifecycle: stopped.lifecycle, controller: { ...controller, lastRunId: null } }
  expect(status(noLaunch).label).toBe('No agent launched')
  expect(status({ ...noLaunch, activation: stopped.activation }).state).toBe('unverified')
  const absent = { activationId: 'a', runId: 'run-2', reason: 'hosting_cutoff',
    outcome: 'absence_verified', verifiedAt: 109 }
  expect(status({ ...stopped, lastShutdown: absent }).label).toBe('No remaining agent compute')
  expect(status({ ...stopped, lastShutdown: { ...absent, microvmId: 'vm-2' } }).state).toBe('unverified')
})

test('quad requires terminal simulation evidence for the same session and projection', () => {
  const projected = sparkplug.state.reported
  const target = { kind: 'device', groupId: 'town', edgeNodeId: 'cloud', deviceId: 'quad' } as const
  const metrics = { redcon: 4, capability: { agent: false, simulation: false }, virtualQuad: { sessionId: 'a' } }
  const projection = { version: 12, ...shadow({ ...projected, topic: { ...target, messageType: 'DDATA' },
    payload: { ...projected.payload, metrics } }) }
  const result = (simulation: unknown) => {
    const agent = shadow(stopped)
    const view = quad.readCatalogStatus(target, { sparkplug: projection, agent, simulation }, now)
    return readShutdown(view.redcon, true, projection, agent, now, view.simulationShutdown)
  }
  const terminal = { phase: 'stopped', terminalRevision: 3, lastSessionId: 'a' }
  expect(result(shadow(terminal))?.state).toBe('verified')
  expect(readShutdown(4, true, projection, shadow(stopped), now, null)?.state).toBe('unverified')
  for (const invalid of [null, { ...terminal, run: {} }, { ...terminal, lastSessionId: 'older' },
    { ...terminal, phase: 'stopping', sessionId: 'a' }, { ...terminal, phase: 'failed' }])
    expect(result(shadow(invalid))?.state).toBe('unverified')
  expect(readShutdown(4, true, projection, shadow(stopped), now,
    { stopped: true, lastSessionId: 'newer' })?.state).toBe('unverified')
})

test('quad shutdown stays yellow across agent termination and the final device report', () => {
  const at = Date.now()
  const target = { kind: 'device', groupId: 'town', edgeNodeId: 'cloud', deviceId: 'quad' } as const
  const simulation = shadow({ phase: 'stopping', terminalRevision: 3, sessionId: 'a',
    availabilityWatermarkMs: at - 5_000, shutdownDeadlineMs: at + 25_000 })
  const projection = { version: 11, ...shadow({ topic: { ...target, messageType: 'DDATA' },
    payload: { timestamp: at - 5_000, metrics: { redcon: 3, virtualQuad: { sessionId: 'a' },
      redconCommandStatus: 'accepted', redconCommandTarget: 4, redconCommandId: 'stop-a',
      capability: { agent: false, simulation: false, video: false, sparkplug: true } } },
  }) }
  const badges = (agent: unknown, sim = simulation) => {
    const view = quad.readCatalogStatus(target, { simulation: sim, sparkplug: projection, agent }, at)
    expect(view.agentStatus?.active).toBe(false)
    expect(view.simulationExpiresAtMs).toBeNull()
    return renderToStaticMarkup(<CapabilityStack thingName="quad" label="quad"
      capabilities={['simulation', 'agent', 'video']} sparkplugShadow={projection}
      sparkplugShadowStatus="ready" agentStatus={view.agentStatus} transitions={view.capabilityTransitions} />)
  }
  for (const agent of [
    { ...stopping, lifecycle: { state: 'running' } }, stopping, stopped,
  ]) {
    const html = badges(shadow(agent))
    expect(html).toContain('capability-transition" role="img" aria-label="agent: stopping"')
    expect(html).toContain('capability-transition" title="simulation: stopping"')
    expect(html).toContain('capability-inactive" title="video: inactive"')
  }
  const terminal = shadow({ phase: 'stopped', terminalRevision: 4, lastSessionId: 'a',
    availabilityWatermarkMs: at })
  expect(badges(shadow(stopped), terminal)).toContain('capability-transition" role="img" aria-label="agent: stopping"')
  for (const agent of [undefined, { ...stopped, activation: { id: 'old' } },
    { ...stopped, lastShutdown: { ...lastShutdown, runId: 'previous' } },
    { ...stopping, controller: { ...stopping.controller, runActivationId: 'old' } },
    { ...stopping, activation: { id: 'old' } }, { ...stopped, lifecycle: { state: 'error' } }]) {
    expect(badges(shadow(agent))).not.toContain('capability-transition" role="img" aria-label="agent:')
  }
})

test('only verified shutdown highlights 4 and records it, while wake remains available', () => {
  const render = (shutdown?: ShutdownStatus) => renderToStaticMarkup(
    <SparkplugPanel sparkplugRedcon={4} shutdown={shutdown} targetRedcon={null} isInteractive
      isRedconCommandDisabled={false} isRedconSleepCommandDisabled={true}
      commandableRedconLevels={[1, 4]} onRedconSelect={() => {}} />,
  )
  const messages: string[] = []
  for (const shutdown of [status(stopping), status(stopping, 221_000), status(null), status(stopped)]) {
    const html = render(shutdown)
    const confirmed = shutdown.state === 'verified'
    expect(displayRedcon(4, shutdown)).toBe(confirmed ? 4 : null)
    expect(html.includes('aria-pressed="true"')).toBe(confirmed)
    expect(html).toContain('title="REDCON 4 · Cold Camp · Green"')
    expect(html).toContain('aria-label="Set REDCON 4 · Cold Camp · Green"')
    expect(html).not.toContain(shutdown.label)
    expect(html).not.toContain('shutdown-status')
    expect(html.match(/<button[^>]*aria-label="Set REDCON 1[^>]*>/)?.[0]).not.toContain('disabled')
    recordDeviceTransitions((_, __, message) => { messages.push(message) }, { redcon: 4, shutdown })
    expect(messages.at(-1)).toBe(confirmed ? `REDCON 4 · ${shutdown.label}` : shutdown.label)
  }
  expect(readShutdown(4, false, sparkplug, null, now)).toBeUndefined()
  expect(render()).toContain('aria-pressed="true"')
  for (const level of [null, 1, 2, 3]) expect(readShutdown(level, true, sparkplug, shadow(stopped), now)).toBeUndefined()
})
