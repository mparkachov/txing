import { describe, expect, test } from 'bun:test'
import { SessionEventTracker } from '../src/session-event-tracker'
import type { AppNotificationInput } from '../src/app-notifications'
import type { ConversationState } from '../src/agent-conversation'
import { conversationEvents } from '../src/agent-conversation-events'
import { VideoConnectionEvents } from '../src/video-connection-events'
import { inventoryTransitions, navigationDeadlineMessage, recordDeviceTransitions } from '../src/device-transition-events'
import type { RobotState } from '../src/shadow-api'
import { capabilityState } from '../src/capability-state'
import { recordMavlinkTransitions, type MavlinkTransitionInput } from '../src/mavlink-transition-events'

const ready: ConversationState = {
  phase: 'ready', detail: '', turns: [], telemetry: true,
  parameterQueries: { supported: true, enabled: false, pending: false, status: 'disabled', detail: '' },
}

describe('Session Log transition tracking', () => {
  test('records transitions and recoveries once while retaining repeated incidents', () => {
    const entries: AppNotificationInput[] = []
    const tbot = new SessionEventTracker('tbot', (entry) => entries.push(entry))
    tbot.transition('video', 'connecting', 'Video connecting', 'neutral', true)
    tbot.transition('video', 'connecting', 'Video connecting', 'neutral', true)
    tbot.event('video-timeout', 'Video connection timed out', 'error')
    tbot.transition('video', 'live', 'Video live', 'success')
    tbot.transition('video', 'connecting', 'Video connecting')
    tbot.event('video-timeout', 'Video connection timed out', 'error')
    const quad = new SessionEventTracker('quad', (entry) => entries.push(entry))
    quad.transition('video', 'live', 'Video live', 'success', true)
    expect(entries.map(({ objectId, message }) => [objectId, message])).toEqual([
      ['tbot', 'Video connecting'], ['tbot', 'Video connection timed out'], ['tbot', 'Video live'],
      ['tbot', 'Video connecting'], ['tbot', 'Video connection timed out'], ['quad', 'Video live'],
    ])
  })

  test('reports chat, grant and failed-turn categories without recording conversation content', () => {
    const connected = conversationEvents(null, ready)
    expect(connected.map((entry) => entry.message)).toEqual(['Agent chat connected'])
    const enabled: ConversationState = { ...ready, parameterQueries: {
      ...ready.parameterQueries, enabled: true, status: 'lease_busy',
    } }
    expect(conversationEvents(ready, enabled).map((entry) => entry.message)).toEqual([
      'Agent parameter queries enabled', 'Agent parameter queries · control lease busy',
    ])
    const failed: ConversationState = { ...enabled, turns: [{ id: 1, text: 'private prompt', status: 'failed',
      failure: 'The agent could not verify the evidence for this reply. Check the device state before repeating any command.', reply: 'private answer' }] }
    const entries = conversationEvents(enabled, failed)
    expect(entries.map((entry) => entry.message)).toEqual(['Agent reply failed · evidence unavailable'])
    expect(conversationEvents(failed, failed)).toEqual([])
    expect(JSON.stringify(entries)).not.toContain('private')
    const again = { ...failed, turns: [...failed.turns, { ...failed.turns[0], id: 2 }] }
    expect(conversationEvents(failed, again)).toHaveLength(1)
  })

  test('reports a stalled video attempt once and cancels its timer on recovery or close', () => {
    const entries: AppNotificationInput[] = []
    const tracker = new SessionEventTracker('tbot', (entry) => entries.push(entry))
    const timers = new Map<number, () => void>()
    let nextTimer = 0
    const video = new VideoConnectionEvents(
      (...args) => tracker.transition(...args), (...args) => tracker.event(...args),
      (callback, delay) => { expect(delay).toBe(30_000); timers.set(++nextTimer, callback); return nextTimer },
      (timer) => { if (timer !== undefined) timers.delete(timer) },
    )
    video.observe('connecting')
    video.observe('connecting')
    expect(timers.size).toBe(1)
    timers.get(1)?.()
    timers.delete(1)
    video.observe('streaming')
    video.observe('connecting')
    expect(timers.size).toBe(1)
    video.close()
    expect(timers.size).toBe(0)
    expect(entries.map((entry) => entry.message)).toEqual([
      'Board video connecting', 'Board video still connecting after 30 seconds', 'Board video live', 'Board video connecting',
    ])
  })

  test('tracks reported REDCON, connection, control and video state without logging telemetry', () => {
    const entries: AppNotificationInput[] = []
    const tracker = new SessionEventTracker('unit', (entry) => entries.push(entry))
    const record = (input: Parameters<typeof recordDeviceTransitions>[1]) =>
      recordDeviceTransitions((...args) => tracker.transition(...args), input)
    const robot: RobotState = {
      control: { activeRequired: true, activeTtlMs: 5_000, activeHeldByCaller: false,
        activeOwnerSessionId: null, activeExpiresAtMs: null, activeEpoch: null, activeControl: null },
      motion: { leftSpeed: 123, rightSpeed: 456, sequence: 10 },
      video: { available: true, ready: true, status: 'ready', viewerConnected: true, lastError: null },
    }
    record({ redcon: 1, shadowConnection: 'connected', mcpTransport: 'webrtc-datachannel', robotState: robot })
    record({ redcon: 1, shadowConnection: 'connected', mcpTransport: 'webrtc-datachannel', robotState: robot })
    expect(entries).toEqual([])
    record({ redcon: 3, shadowConnection: 'error', mcpTransport: null,
      robotState: { ...robot, control: { ...robot.control, activeHeldByCaller: true },
        video: { ...robot.video, status: 'error', lastError: 'private detail' } } })
    expect(entries.map((entry) => entry.message)).toEqual([
      'REDCON 3', 'Device connection unavailable', 'MCP transport unavailable', 'MCP control held by this session', 'Board video status error',
    ])
    expect(JSON.stringify(entries)).not.toContain('private detail')
    expect(JSON.stringify(entries)).not.toContain('123')
    record({ redcon: 1, shadowConnection: 'connected', mcpTransport: 'webrtc-datachannel', robotState: robot })
    expect(entries.slice(-5).map((entry) => entry.message)).toEqual([
      'REDCON 1', 'Device connection connected', 'MCP transport webrtc-datachannel', 'MCP control has no active owner', 'Board video status ready',
    ])
  })

  test('records board, MCU and battery availability changes without recording battery values', () => {
    const entries: AppNotificationInput[] = []
    const tracker = new SessionEventTracker('unit', (entry) => entries.push(entry))
    const telemetry = { reportedBatteryMv: 3927, reportedBoardPower: true, reportedBoardOnline: true,
      reportedMcuPower: true, reportedMcuOnline: true }
    recordDeviceTransitions((...args) => tracker.transition(...args), { redcon: 1, shadowConnection: 'connected', telemetry })
    recordDeviceTransitions((...args) => tracker.transition(...args), { redcon: 1, shadowConnection: 'connected',
      telemetry: { ...telemetry, reportedBatteryMv: null, reportedBoardOnline: false, reportedMcuPower: false } })
    expect(entries.map((entry) => entry.message)).toEqual([
      'Board network offline', 'MCU power off', 'Battery telemetry unavailable',
    ])
    expect(JSON.stringify(entries)).not.toContain('3927')
  })

  test('uses the badge state for capability loss, recovery and simulator readiness expiry', () => {
    const projection = (video: boolean, simulation: boolean) => ({ state: { reported: {
      payload: { metrics: { capability: { video, simulation } } },
    } } })
    const video = capabilityState('video', projection(true, true), true, undefined, false, true, null)
    expect(video).toMatchObject({ active: true, label: 'active', state: 'available', message: 'video available' })
    expect(capabilityState('video', projection(false, true), true, undefined, false, true, null))
      .toMatchObject({ active: false, label: 'inactive', state: 'inactive', message: 'video inactive' })
    expect(capabilityState('video', projection(true, true), false, undefined, false, true, null))
      .toMatchObject({ active: false, label: 'inactive', state: 'unavailable', message: 'video status unavailable' })
    expect(capabilityState('simulation', projection(true, true), true, undefined, false, false, 1_000))
      .toMatchObject({ active: false, label: 'inactive', message: 'simulation readiness expired' })
    expect(capabilityState('agent', projection(true, true), true,
      { active: false, label: 'unavailable', reason: 'agent verification expired' }, false, true, null))
      .toMatchObject({ active: false, label: 'unavailable', message: 'agent unavailable · agent verification expired' })
    const agentProjection = { state: { reported: { payload: { metrics: { capability: { agent: true } } } } } }
    expect(capabilityState('agent', agentProjection, true,
      { active: true, label: 'running', expiresAtMs: 100, activationDeadlineMs: 200 }, false, true, null, 100))
      .toMatchObject({ active: false, label: 'unavailable', message: 'agent unavailable · agent verification expired' })
  })

  test('distinguishes a countdown deadline from expiry of its supporting verification', () => {
    expect(navigationDeadlineMessage('Agent time remaining', 200, 150)).toBe('Agent time remaining verification expired')
    expect(navigationDeadlineMessage('Agent time remaining', 200, 200)).toBe('Agent time remaining deadline reached')
    expect(navigationDeadlineMessage('Agent time remaining', 200)).toBe('Agent time remaining deadline reached')
  })

  test('attributes inventory changes to the observed thing and ignores ordering and duplicates', () => {
    expect(inventoryTransitions(['tbot', 'quad'], ['quad', 'tbot', 'quad'])).toEqual([])
    expect(inventoryTransitions(['tbot', 'quad'], ['tbot', 'unit']).map(({ objectId, message }) => [objectId, message]))
      .toEqual([['unit', 'Thing added to displayed inventory'], ['quad', 'Thing removed from displayed inventory']])
  })

  test('distinguishes the agent from another controller without logging MAVLink actor names', () => {
    const entries: AppNotificationInput[] = []
    const tracker = new SessionEventTracker('quad', (entry) => entries.push(entry))
    for (const owner of [null, 'MCP qualification', 'agent-parameter-query', 'private owner', null]) {
      recordMavlinkTransitions((...args) => tracker.transition(...args), {
        linkStatus: 'live', held: false, owner, gamepadStatus: 'Gamepad connected',
      })
    }
    expect(entries.map((entry) => entry.message)).toEqual([
      'MAVLink control held by Agent',
      'MAVLink control held by another controller',
      'MAVLink control has no active owner',
    ])
  })

  test('records MAVLink timeout and recovery without claiming control was released on an unknown link', () => {
    const entries: AppNotificationInput[] = []
    const tracker = new SessionEventTracker('quad', (entry) => entries.push(entry))
    const record = (input: MavlinkTransitionInput) => recordMavlinkTransitions((...args) => tracker.transition(...args), input)
    const live: MavlinkTransitionInput = { linkStatus: 'live', held: true, owner: 'private owner',
      armed: true, mode: 'Stabilize', gamepadStatus: 'Gamepad connected' }
    record(live)
    record({ ...live, linkStatus: 'reconnecting', linkDetail: 'No telemetry received', held: false,
      armed: null, mode: null, gamepadStatus: 'Press a button on the controller to connect' })
    expect(entries.map((entry) => entry.message)).toEqual([
      'MAVLink connecting or reconnecting', 'MAVLink telemetry timed out', 'MAVLink control unavailable',
      'Vehicle armed state unavailable', 'Vehicle mode unavailable', 'Gamepad disconnected',
    ])
    expect(JSON.stringify(entries)).not.toContain('private owner')
    record({ ...live, held: false, owner: null, armed: false })
    expect(entries.slice(-6).map((entry) => entry.message)).toEqual([
      'MAVLink live', 'MAVLink timeout no longer reported', 'MAVLink control has no active owner',
      'Vehicle disarmed', 'Vehicle mode Stabilize', 'Gamepad connected',
    ])
  })
})
