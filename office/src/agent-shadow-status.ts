import { liveModels } from './agent-live'
import { useCallback, useSyncExternalStore } from 'react'
import { extractReportedState, extractSparkplugCapabilityAvailability } from './sparkplug-model'

const field = (value: unknown, key: string): unknown =>
  value !== null && typeof value === 'object' && key in value
    ? (value as Record<string, unknown>)[key]
    : undefined

// Follow-ups are rounded to the next minute, and EventBridge Scheduler can
// deliver within that minute. Allow 15 seconds for processing and polling too.
const verificationMaxAgeMs = 135_000

export type AgentCapabilityStatus =
  | { active: true; label: 'running'; activationDeadlineMs: number; expiresAtMs: number; liveVideoConnected?: boolean }
  | {
    active: false
    label: 'stopped' | 'stopping' | 'expired' | 'error' | 'unavailable' | 'starting'
    reason?: string
    transitionUntilMs?: number
  }

export function useAgentCapabilityActive(
  status: AgentCapabilityStatus | undefined, sparkplugShadow: unknown, sparkplugReady: boolean,
): boolean {
  const expiresAtMs = status?.active === true && sparkplugReady &&
    extractSparkplugCapabilityAvailability(sparkplugShadow, 'agent') === true
    ? status.expiresAtMs : null
  const subscribe = useCallback((onExpiry: () => void) => {
    if (expiresAtMs === null || expiresAtMs <= Date.now()) return () => {}
    const timer = window.setTimeout(onExpiry, expiresAtMs - Date.now())
    return () => window.clearTimeout(timer)
  }, [expiresAtMs])
  const isActive = () => expiresAtMs !== null && Date.now() < expiresAtMs
  return useSyncExternalStore(subscribe, isActive, isActive)
}

export function readAgentStatus(shadow: unknown, nowMs: number, sessionId?: string | null): AgentCapabilityStatus {
  const reported = extractReportedState(shadow)
  const lifecycle = field(reported?.lifecycle, 'state')
  if (lifecycle === 'stopped' || lifecycle === 'expired' || lifecycle === 'error') {
    return { active: false, label: lifecycle }
  }
  const activationId = field(reported?.activation, 'id')
  if (lifecycle === 'stopping' && (sessionId === undefined || (sessionId !== null && activationId === sessionId)))
    return { active: false, label: lifecycle }
  if (!reported) return { active: false, label: 'unavailable', reason: 'agent shadow unavailable' }
  if (typeof activationId !== 'string' || !activationId)
    return { active: false, label: 'unavailable', reason: 'agent activation missing' }
  if (sessionId === null)
    return { active: false, label: 'unavailable', reason: 'device session unverified' }
  if (sessionId !== undefined && activationId !== sessionId)
    return { active: false, label: 'unavailable', reason: 'agent activation does not match the device session' }
  const deadline = field(reported.activation, 'deadline')
  if (typeof deadline !== 'number' || !Number.isSafeInteger(deadline))
    return { active: false, label: 'unavailable', reason: 'agent activation deadline missing or invalid' }
  const activationDeadlineMs = deadline * 1_000
  if (activationDeadlineMs <= nowMs) return { active: false, label: 'expired' }
  if (lifecycle === 'starting') return { active: false, label: 'starting', transitionUntilMs: activationDeadlineMs }
  if (lifecycle !== 'running') return { active: false, label: 'unavailable', reason: 'agent lifecycle unavailable' }

  const runId = field(reported.run, 'id')
  const verifiedAt = field(reported.lifecycle, 'verifiedAt')
  if (typeof runId !== 'string' || !runId)
    return { active: false, label: 'unavailable', reason: 'agent run missing' }
  if (typeof verifiedAt !== 'number' || !Number.isSafeInteger(verifiedAt) || verifiedAt <= 0)
    return { active: false, label: 'unavailable', reason: 'agent verification time missing or invalid' }
  const age = nowMs - verifiedAt * 1000
  if (age < 0) return { active: false, label: 'unavailable', reason: 'agent verification time is in the future' }
  if (age >= verificationMaxAgeMs) return { active: false, label: 'unavailable', reason: 'agent verification expired' }
  let expiresAtMs = Math.min(activationDeadlineMs, verifiedAt * 1_000 + verificationMaxAgeMs)
  const profile = field(reported.run, 'readinessProfile')
  const chat = field(reported.runtime, 'chat')
  const sampledAt = field(reported.runtime, 'sampledAt')
  const proof = field(chat, 'verifiedAt')
  const model = field(chat, 'model')
  const knownModel = liveModels.some((id) => id === field(model, 'id'))
  const mcpState = field(field(chat, 'mcp'), 'state')
  const live = field(chat, 'live')
  if (profile !== 'live-mcp' || field(reported.runtime, 'runId') !== runId ||
      typeof sampledAt !== 'number' || !Number.isSafeInteger(sampledAt) || sampledAt * 1000 > nowMs ||
      nowMs >= sampledAt * 1000 + 15_000) {
    return { active: false, label: 'unavailable', reason: 'agent chat verification missing or expired' }
  }
  expiresAtMs = Math.min(expiresAtMs, sampledAt * 1000 + 15_000)
  const startedAt = field(reported.activation, 'startedAt')
  if (field(chat, 'available') !== true || field(live, 'state') !== 'connected' ||
      field(field(reported.runtime, 'mavlink'), 'state') !== 'connected' ||
      mcpState !== 'verified' || field(model, 'state') !== 'verified' || !knownModel ||
      typeof proof !== 'number' || !Number.isSafeInteger(proof) || proof <= 0 || proof > sampledAt ||
      typeof startedAt !== 'number' || !Number.isSafeInteger(startedAt) || proof < startedAt) {
    const reasons = new Map([
      ['configuration', 'delegation model unavailable'], ['service', 'conversation service unavailable'],
      ['mcp', 'waiting for MCP'], ['live', 'waiting for GPT-Live'], ['verifying', 'verifying status'],
      ['mcp_failed', 'MCP status check failed'], ['verification_failed', 'status verification failed'],
    ])
    const reason = field(chat, 'reason')
    // The first sample can arrive before the conversation endpoint is serving.
    // A service error alone says nothing about whether setup is progressing.
    const serviceStarting = reason === 'service' && mcpState === 'starting' &&
      knownModel && field(model, 'state') === 'pending' && field(chat, 'available') === false
    if (serviceStarting) return {
      active: false, label: 'unavailable', reason: 'starting conversation service', transitionUntilMs: expiresAtMs,
    }
    const waiting = field(chat, 'available') === false &&
      (reason === 'mcp' || reason === 'live' || reason === 'verifying')
    return { active: false, label: 'unavailable',
      transitionUntilMs: waiting ? expiresAtMs : undefined,
      reason: (typeof reason === 'string' && reasons.get(reason)) || 'agent chat unverified' }
  }
  return { active: true, label: 'running', activationDeadlineMs, expiresAtMs,
    liveVideoConnected: field(live, 'videoConnected') === true }
}

// The simulator can still be stopping after the controller clears the run.
// Only the matching activation participates in that transition.
export function agentMatchesShutdown(shadow: unknown, sessionId: string): boolean {
  const reported = extractReportedState(shadow)
  if (!reported || reported.lastError != null || field(reported.activation, 'id') !== sessionId) return false
  const state = field(reported.lifecycle, 'state')
  if (state === 'stopped') {
    const runId = field(reported.lastShutdown, 'runId')
    return field(reported.lastShutdown, 'activationId') === sessionId &&
      typeof runId === 'string' && runId !== '' && runId === field(reported.controller, 'lastRunId')
  }
  return (state === 'starting' || state === 'running' || state === 'stopping') &&
    field(reported.controller, 'runActivationId') === sessionId
}
