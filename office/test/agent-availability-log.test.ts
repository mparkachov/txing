import { describe, expect, test } from 'bun:test'
import { agentAvailabilityTransition, agentUnavailableReason, type AgentAvailability, type AgentShadowReadStatus } from '../src/agent-availability-log'
import type { AgentCapabilityStatus } from '../src/agent-shadow-status'

const now = 1_700_000_000_000
const running: AgentCapabilityStatus = { active: true, label: 'running', activationDeadlineMs: now + 60_000, expiresAtMs: now + 5_000 }
const unavailable: AgentCapabilityStatus = { active: false, label: 'unavailable' }
const projection = (agent: boolean) => ({ state: { reported: { payload: { metrics: { capability: { agent } } } } } })
const state = (active: boolean, thingId = 'tbot'): AgentAvailability => ({ thingId, active })
const transition = (previous: AgentAvailability | null, current: AgentAvailability, options: {
  status?: AgentCapabilityStatus; shadow?: AgentShadowReadStatus; eligible?: boolean; ready?: boolean; at?: number
} = {}) => agentAvailabilityTransition(previous, current, options.status ?? running, options.shadow ?? 'ready',
  projection(options.eligible ?? true), options.ready ?? true, options.at ?? now)

describe('agent availability session log', () => {
  test('records each loss and recovery for the selected device, without logging stable states or a new selection', () => {
    expect(transition(null, state(true))).toBeNull()
    expect(transition(state(true), state(true))).toBeNull()
    expect(transition(state(false), state(false))).toBeNull()
    expect(transition(state(true, 'tbot'), state(false, 'quad'))).toBeNull()
    const loss = transition(state(true), state(false), { status: unavailable })
    const recovery = transition(state(false), state(true))
    expect(loss).toEqual({ tone: 'neutral', message: 'Agent unavailable · agent status unavailable',
      dedupeKey: 'agent-availability:unavailable', objectId: 'tbot' })
    expect(recovery).toEqual({ tone: 'success', message: 'Agent available',
      dedupeKey: 'agent-availability:available', objectId: 'tbot' })
    expect(transition(state(true), state(false), { status: unavailable })).toEqual(loss)
  })

  test('distinguishes known shadow, device eligibility and agent lifecycle causes', () => {
    expect(transition(state(true), state(false), { status: unavailable, shadow: 'error' })?.message)
      .toBe('Agent unavailable · agent shadow read failed')
    expect(transition(state(true), state(false), { shadow: 'missing' })?.message)
      .toBe('Agent unavailable · agent shadow missing')
    expect(transition(state(true), state(false), { ready: false })?.message)
      .toBe('Agent unavailable · device readiness unavailable')
    expect(transition(state(true), state(false), { eligible: false })?.message)
      .toBe('Agent unavailable · device agent capability inactive')
    expect(agentUnavailableReason(running, 'ready', {}, true, now)).toBe('device agent capability not reported')
    expect(transition(state(true), state(false), { status: { active: false, label: 'stopped' } })?.message)
      .toBe('Agent unavailable · agent stopped')
    expect(transition(state(true), state(false), { status: { active: false, label: 'unavailable', reason: 'agent verification expired' } })?.message)
      .toBe('Agent unavailable · agent verification expired')
    expect(transition(state(true), state(false), { at: now + 5_000 })?.message)
      .toBe('Agent unavailable · agent verification expired')
    expect(transition(state(true), state(false), { at: now + 60_000 })?.message)
      .toBe('Agent unavailable · agent activation expired')
  })

  test('records a changed reason while the badge remains unavailable', () => {
    expect(transition({ ...state(false), reason: 'agent shadow read failed' },
      { ...state(false), reason: 'agent stopped' })?.message).toBe('Agent unavailable · agent stopped')
    expect(transition({ ...state(false), reason: 'agent stopped' },
      { ...state(false), reason: 'agent stopped' })).toBeNull()
  })
})
