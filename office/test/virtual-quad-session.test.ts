import { expect, test } from 'bun:test'
import quad from '../../devices/virtual-quad/web/virtual-quad-adapter'
import { readQuadMavlinkStatus, readQuadMediaAvailability } from '../../devices/virtual-quad/web/virtual-quad-media-status'
import { canStartVirtualQuad, readVirtualQuadCommandResult, readVirtualQuadLifecycleMessage } from '../../devices/virtual-quad/web/virtual-quad-redcon'
import {
  isVirtualQuadProjectionFresh,
  readVirtualQuadNavigationTimeout,
  readVirtualQuadSession,
  resolveVirtualQuadSnapshot,
  type QuadTarget,
} from '../../devices/virtual-quad/web/virtual-quad-session'

const target: QuadTarget = {
  kind: 'device', groupId: 'town-test', edgeNodeId: 'cloud-test', deviceId: 'virtual-quad-test',
}

const sparkplug = (timestamp: number, sessionId: string, messageType = 'DDATA') => ({
  state: { reported: {
    topic: { groupId: target.groupId, edgeNodeId: target.edgeNodeId, deviceId: target.deviceId, messageType },
    payload: { timestamp, metrics: { virtualQuad: { sessionId } } },
  } },
})

const simulation = (phase: string, sessionId: string | null) => ({
  state: { reported: {
    phase, sessionId, terminalRevision: 8, availabilityWatermarkMs: 1_000, availabilityExpiresAtMs: 16_000,
  } },
})

test('virtual quad readiness expires and fences older Sparkplug reports and sessions', () => {
  const current = readVirtualQuadSession(simulation('operational', 'new-session'))
  expect(isVirtualQuadProjectionFresh(target, current, sparkplug(1_000, 'new-session'), 15_999)).toBe(true)
  expect(isVirtualQuadProjectionFresh(target, current, sparkplug(1_000, 'new-session'), 16_000)).toBe(false)
  expect(isVirtualQuadProjectionFresh(target, current, sparkplug(999, 'new-session'), 15_999)).toBe(false)
  expect(isVirtualQuadProjectionFresh(target, current, sparkplug(1_001, 'old-session'), 15_999)).toBe(false)
  expect(isVirtualQuadProjectionFresh(target, current, sparkplug(1_001, 'new-session', 'DDEATH'), 15_999)).toBe(false)
  const stopping = readVirtualQuadSession(simulation('stopping', 'new-session'))
  expect(isVirtualQuadProjectionFresh(target, stopping, sparkplug(1_001, 'new-session'), 15_999)).toBe(false)
})

test('virtual quad session phase requires a matching reservation shape', () => {
  expect(readVirtualQuadSession(simulation('stopped', null))?.terminalRevision).toBe(8)
  expect(readVirtualQuadSession(simulation('stopped', 'new-session'))).toBeNull()
  expect(readVirtualQuadSession(simulation('starting', null))).toBeNull()
})

test('only the current simulator phase supplies a bounded transition, including outside live health', () => {
  for (const phase of ['starting', 'stopping']) {
    const report = simulation(phase, 'current').state.reported
    const transitions = (projection: unknown, now = 2_000, availabilityExpiresAtMs: number | null = null) =>
      quad.readCatalogStatus(target, { sparkplug: projection, simulation: { state: { reported: {
        ...report, startupDeadlineMs: 9_000, shutdownDeadlineMs: 8_000, availabilityExpiresAtMs,
      } } } }, now).capabilityTransitions
    const match = sparkplug(1_000, 'current')
    const expiresAtMs = phase === 'starting' ? 9_000 : 8_000
    expect(transitions(match)).toEqual({ simulation: { label: phase, expiresAtMs } })
    expect(transitions(match, expiresAtMs)).toBeUndefined()
    expect(transitions(match, 2_000, 2_000)).toBeUndefined()
    expect(transitions(sparkplug(999, 'current'))).toBeUndefined()
    expect(transitions(sparkplug(1_000, 'previous'))).toBeUndefined()
    expect(transitions(sparkplug(1_000, 'current', 'DDEATH'))).toBeUndefined()
  }
})

function cameraTransition(phase = 'operational') {
  const now = Date.now()
  const session = (video: boolean) => readVirtualQuadSession({ state: { reported: {
    ...simulation(video ? 'operational' : phase, 'current').state.reported,
    availabilityWatermarkMs: video ? now : now - 5_000,
    availabilityExpiresAtMs: now + 10_000,
    run: { simulation: true, mavlink: true, video },
  } } })!
  const projection = (video: boolean, capability = {}) => {
    const report = sparkplug(video ? now : now - 1_000, 'current').state.reported
    return { state: { reported: { ...report, payload: { ...report.payload, metrics: {
      ...report.payload.metrics, redcon: video ? 1 : 2,
      capability: { simulation: true, mavlink: true, agent: true, video, ...capability },
    } } } } }
  }
  const previous = { target, session: session(false), sparkplug: projection(false) }
  const lagging = { ...previous, session: session(true) }
  const ready = { ...lagging, sparkplug: projection(true) }
  return { previous, lagging, ready, projection }
}

test('a same-session startup stays yellow while the first heartbeat projection catches up', () => {
  const at = Date.now()
  const previous = sparkplug(at - 6_000, 'current').state.reported
  const initial = {
    ...previous.payload.metrics, redcon: 3, redconCommandId: 'current',
    redconCommandTarget: 1, redconCommandStatus: 'accepted',
    capability: { sparkplug: true, simulation: false, agent: false, mavlink: false, video: false },
  }
  const read = (change = {}, now = at) => quad.readCatalogStatus(target, {
    sparkplug: { state: { reported: { ...previous, payload: { ...previous.payload,
      metrics: { ...initial, ...change },
    } } } },
    simulation: { state: { reported: {
      phase: 'starting', sessionId: 'current', terminalRevision: 8, startupDeadlineMs: at + 80_000,
      availabilityWatermarkMs: at - 100, availabilityExpiresAtMs: at + 14_900,
      run: { simulation: true, mavlink: true, video: false },
    } } },
  }, now)
  expect(read().capabilityTransitions?.simulation?.label).toBe('starting')
  expect(read().simulationExpiresAtMs).toBeNull()
  expect(read().agentStatus?.active).toBe(false)
  expect(read().redcon).toBe(3)
  for (const change of [
    { redconCommandId: 'older' }, { redconCommandStatus: 'failed' },
    { virtualQuad: { sessionId: 'older' } }, { capability: { sparkplug: false } },
  ]) expect(read(change).capabilityTransitions).toBeUndefined()
  expect(read({}, at + 14_900).capabilityTransitions).toBeUndefined()
})

test('Stop can reach either shadow first without extending readiness or a previous session', () => {
  const at = Date.now()
  const read = (phase: string, isStop: boolean, ageMs: number, sessionId = 'current', messageType = 'DDATA') => {
    const report = sparkplug(at - ageMs, sessionId, messageType).state.reported
    const metrics = {
      ...report.payload.metrics, redcon: isStop ? 3 : 1,
      redconCommandStatus: isStop ? 'accepted' : 'succeeded',
      redconCommandTarget: isStop ? 4 : 1, redconCommandId: isStop ? 'stop' : sessionId,
      capability: { sparkplug: true, simulation: !isStop, mavlink: !isStop, video: !isStop, agent: !isStop },
    }
    return quad.readCatalogStatus(target, {
      sparkplug: { state: { reported: { ...report, payload: { ...report.payload, metrics } } } },
      simulation: { state: { reported: {
        phase, sessionId: 'current', terminalRevision: 8, shutdownDeadlineMs: at + 29_000,
        availabilityWatermarkMs: phase === 'stopping' ? at - 1_000 : at - 10_000,
        availabilityExpiresAtMs: phase === 'stopping' ? null : at + 5_000,
      } } },
    }, at)
  }
  for (const result of [read('operational', true, 500), read('stopping', false, 5_000)]) {
    expect(result.capabilityTransitions?.simulation?.label).toBe('stopping')
    expect(result.redcon).toBe(3)
    expect(result.agentStatus?.active).toBe(false)
  }
  for (const result of [
    read('operational', true, 500, 'previous'), read('stopping', false, 5_000, 'previous'),
    read('operational', true, 500, 'current', 'DDEATH'), read('stopping', false, 5_000, 'current', 'DDEATH'),
    read('operational', true, 30_000), read('stopping', false, 15_000), read('failed', true, 500),
  ]) expect(result.capabilityTransitions).toBeUndefined()
})

test('initial video and recovery recheck a lagging projection before replacing the REDCON 2 view', async () => {
  for (const phase of ['starting', 'operational']) {
    const { previous, lagging, ready } = cameraTransition(phase)
    let rereads = 0
    expect(isVirtualQuadProjectionFresh(target, lagging.session, lagging.sparkplug, Date.now())).toBe(false)
    const next = await resolveVirtualQuadSnapshot(previous, lagging, async () => { rereads++; return ready })
    expect(rereads).toBe(1)
    expect(next.session?.sessionId).toBe(previous.session.sessionId)
    expect(isVirtualQuadProjectionFresh(target, next.session, next.sparkplug, Date.now())).toBe(true)
    expect(readQuadMediaAvailability(true, next.session?.phase, 1, next.sparkplug))
      .toEqual({ mavlink: true, video: true })
  }
})

test('video recheck never bridges expiry, stop, lost capabilities, different sessions or missing evidence', async () => {
  const { previous, lagging, ready, projection } = cameraTransition()
  const unexpected = async () => { throw new Error('unexpected second read') }
  for (const candidate of [
    ready, { ...lagging, session: null }, { ...lagging, sparkplug: null },
    { ...lagging, target: { ...target, deviceId: 'other' } },
    { ...lagging, sparkplug: sparkplug(Date.now(), 'current', 'DDEATH') },
    ...[{ agent: false }, { simulation: false }, { mavlink: false }, { video: true }, { sparkplug: false }]
      .map(change => ({ ...lagging, sparkplug: projection(false, change) })),
    ...[{ phase: 'stopping' as const }, { sessionId: 'other' }, { terminalRevision: 9 },
      { runMavlink: false }, { runVideo: false }, { availabilityExpiresAtMs: Date.now() }]
      .map(change => ({ ...lagging, session: { ...lagging.session, ...change } })),
  ]) expect(await resolveVirtualQuadSnapshot(previous, candidate, unexpected)).toBe(candidate)
  expect(await resolveVirtualQuadSnapshot(null, lagging, unexpected)).toBe(lagging)
  const expired = { ...previous, session: { ...previous.session, availabilityExpiresAtMs: Date.now() } }
  expect(await resolveVirtualQuadSnapshot(expired, lagging, unexpected)).toBe(lagging)
})

test('a late read, older watermark or persistent mismatch cannot revive the previous projection', async () => {
  const { previous, lagging, ready } = cameraTransition()
  const stopped = { ...lagging, session: readVirtualQuadSession(simulation('stopping', 'current')) }
  let release!: (value: typeof ready) => void
  const pending = new Promise<typeof ready>(resolve => { release = resolve })
  const results = await Promise.all([pending, previous, lagging, stopped].map(value =>
    resolveVirtualQuadSnapshot(previous, lagging, async () => value)))
  release(ready)
  expect(results[3]).toBe(stopped)
  for (const result of results) {
    expect(isVirtualQuadProjectionFresh(target, result.session, result.sparkplug, Date.now())).toBe(false)
  }
})

test('virtual quad publishes the deadline for the current phase', () => {
  const timeouts = [
    { phase: 'starting', sessionId: 'quad-1', deadlineMs: 90_000 },
    { phase: 'operational', sessionId: 'quad-1', deadlineMs: 720_000 },
    { phase: 'stopping', sessionId: 'quad-1', deadlineMs: 750_000 },
    { phase: 'stopped', sessionId: null, deadlineMs: null },
    { phase: 'failed', sessionId: null, deadlineMs: null },
  ]
  for (const { phase, sessionId, deadlineMs } of timeouts) {
    const snapshot = simulation(phase, sessionId)
    const session = readVirtualQuadSession({ state: { reported: {
      ...snapshot.state.reported, startupDeadlineMs: 90_000, flightDeadlineMs: 720_000, shutdownDeadlineMs: 750_000,
    } } })
    expect(readVirtualQuadNavigationTimeout(session)?.deadlineMs ?? null).toBe(deadlineMs)
  }
  expect(readVirtualQuadNavigationTimeout(readVirtualQuadSession(simulation('starting', 'quad-1')))).toBeNull()
})

test('virtual quad can start through Sparkplug while the simulator is inactive', () => {
  const projection = sparkplug(1_000, 'old-session')
  const report = projection.state.reported
  const stopped = {
    session: readVirtualQuadSession(simulation('stopped', null)),
    sparkplug: { state: { reported: {
      ...report,
      payload: { ...report.payload, metrics: { redcon: 4, capability: { sparkplug: true, simulation: false } } },
    } } },
  }
  expect(canStartVirtualQuad(target, stopped)).toBe(true)
  expect(canStartVirtualQuad(target, { ...stopped, session: readVirtualQuadSession(simulation('failed', null)) })).toBe(true)
  expect(canStartVirtualQuad(target, { ...stopped, session: readVirtualQuadSession(simulation('stopping', 'old-session')) })).toBe(false)
  expect(canStartVirtualQuad(target, { ...stopped, sparkplug: null })).toBe(false)
  expect(canStartVirtualQuad({ ...target, edgeNodeId: 'other-rig' }, stopped)).toBe(false)

  stopped.sparkplug.state.reported.payload.metrics.capability.sparkplug = false
  expect(canStartVirtualQuad(target, stopped)).toBe(false)
})

test('an invocation with a lost terminal event can be restarted only after its hard deadline', () => {
  const active = readVirtualQuadSession({ state: { reported: {
    phase: 'operational', sessionId: 'old-session', terminalRevision: 8,
    run: { hardDeadlineMs: 20_000 },
  } } })
  const view = { session: active, sparkplug: { state: { reported: {
    topic: { groupId: target.groupId, edgeNodeId: target.edgeNodeId, deviceId: target.deviceId, messageType: 'DDATA' },
    payload: { timestamp: 1_000, metrics: { redcon: 1, capability: { sparkplug: true } } },
  } } } }
  expect(canStartVirtualQuad(target, view, 19_999)).toBe(false)
  expect(canStartVirtualQuad(target, view, 20_000)).toBe(true)
})

test('Office can observe MAVLink at REDCON 2 before opening flight and camera at REDCON 1', () => {
  const projection = {
    state: { reported: { payload: { metrics: { capability: { mavlink: true, video: true } } } } },
  }
  expect(readQuadMediaAvailability(true, 'starting', 2, projection)).toEqual({ mavlink: true, video: false })
  expect(readQuadMediaAvailability(true, 'operational', 2, projection)).toEqual({ mavlink: true, video: false })
  expect(readQuadMediaAvailability(true, 'operational', 1, projection)).toEqual({ mavlink: true, video: true })
  expect(readQuadMediaAvailability(true, 'stopping', 2, projection)).toEqual({ mavlink: false, video: false })
  expect(readQuadMediaAvailability(false, 'operational', 1, projection)).toEqual({ mavlink: false, video: false })
})

test('the browser MAVLink status requires a fresh heartbeat', () => {
  expect(readQuadMavlinkStatus(null, null)).toBe('connecting')
  expect(readQuadMavlinkStatus({ connected: true, heartbeat: false }, null)).toBe('waiting for heartbeat')
  expect(readQuadMavlinkStatus({ connected: true, heartbeat: true }, null)).toBe('live')
  expect(readQuadMavlinkStatus(null, 'peer failed')).toBe('reconnecting')
})

test('virtual quad REDCON transitions await the correlated session and reported posture', () => {
  const receipt = (redcon: number, requestId: string, status: string) => ({
    state: { reported: { payload: { metrics: {
      redcon, redconCommandId: requestId, redconCommandTarget: 1, redconCommandStatus: status,
    } } } },
  })
  const operational = readVirtualQuadSession(simulation('operational', 'new-session'))
  const start = { redcon: 1, requestId: 'start', terminalRevision: 8 } as const
  const ready = { session: operational, sparkplug: receipt(1, 'start', 'succeeded'), fresh: true, now: 1_000 }
  expect(readVirtualQuadCommandResult(start, ready)?.status).toBe('succeeded')
  expect(readVirtualQuadCommandResult(start, { ...ready, fresh: false })).toBeNull()
  expect(readVirtualQuadCommandResult(start, { ...ready, sparkplug: receipt(1, 'other', 'succeeded') })).toBeNull()
  expect(readVirtualQuadCommandResult(start, { ...ready, sparkplug: receipt(3, 'start', 'accepted') })).toBeNull()
  expect(readVirtualQuadCommandResult(start, { ...ready, sparkplug: receipt(4, 'start', 'failed') })?.status).toBe('failed')

  const stop = { redcon: 4, requestId: 'stop', sessionId: 'new-session' } as const
  const terminal = simulation('stopped', null)
  const stopped = readVirtualQuadSession({ state: { reported: {
    ...terminal.state.reported, lastSessionId: 'new-session',
  } } })
  expect(readVirtualQuadCommandResult(stop, { ...ready, session: stopped })).toBeNull()
  expect(readVirtualQuadCommandResult(stop, { ...ready, session: stopped, sparkplug: receipt(4, 'stop', 'succeeded') })?.status)
    .toBe('succeeded')
  expect(readVirtualQuadCommandResult({ ...stop, sessionId: 'old-session' }, {
    ...ready, session: stopped, sparkplug: receipt(4, 'stop', 'succeeded'),
  })).toBeNull()
})

test('virtual quad worker expiry becomes a standard error notification', () => {
  const terminal = simulation('failed', null)
  const failed = readVirtualQuadSession({ state: { reported: {
    ...terminal.state.reported, lastOutcome: 'failed', lastReason: 'worker health expired',
  } } })
  expect(readVirtualQuadLifecycleMessage(failed)).toEqual({
    tone: 'error', message: 'Session failed · worker health expired', dedupeKey: 'virtual-quad:8:failed',
  })
  expect(readVirtualQuadLifecycleMessage(readVirtualQuadSession(simulation('stopped', null)))).toBeNull()
  const ready = readVirtualQuadSession(simulation('operational', 'new-session'))
  expect(readVirtualQuadLifecycleMessage(ready, false)?.message).toBe('Simulator readiness unavailable')
  expect(readVirtualQuadLifecycleMessage(ready, true)?.message).toBe('Simulator running')
})

test('virtual quad only announces a stop for a session observed on the open page', () => {
  const terminal = simulation('stopped', null)
  const stopped = readVirtualQuadSession({ state: { reported: {
    ...terminal.state.reported, lastSessionId: 'finished-session', lastOutcome: 'stopped',
  } } })

  expect(readVirtualQuadLifecycleMessage(stopped)).toBeNull()
  expect(readVirtualQuadLifecycleMessage(stopped, true, 'other-session')).toBeNull()
  expect(readVirtualQuadLifecycleMessage(stopped, false, 'finished-session')?.message).toBe('Simulator stopped')
})
