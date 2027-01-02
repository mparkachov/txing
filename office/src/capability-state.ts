import type { AgentCapabilityStatus } from './agent-shadow-status'
import type { ShutdownStatus } from './agent-shutdown'
import type { ShadowName } from './shadow-protocol'
import { extractIsSparkplugUnavailable, extractSparkplugCapabilityAvailability } from './sparkplug-model'

export type CapabilityTransitions = Partial<Record<ShadowName, {
  label: string
  expiresAtMs: number
}>>

type CapabilityBadge = { tone: 'active' | 'inactive' } | { tone: 'transition'; label: string }

// A transition affects the badge only. Availability, command gates and the
// Session Log continue to use their own evidence even while the dot is yellow.
export function capabilityBadge(
  capability: ShadowName, state: ReturnType<typeof capabilityState>,
  transition: CapabilityTransitions[string], shutdown: ShutdownStatus['state'] | undefined, now: number,
): CapabilityBadge {
  // The simulator can start withdrawing capabilities before the Agent
  // shadow changes. Only a stop tied to this activation can span that gap.
  const stopping = transition?.label === 'stopping' && now < transition.expiresAtMs && state.reported !== null
  const agentShutdown = capability === 'agent' ? shutdown : undefined
  if (agentShutdown === 'verified') return { tone: 'inactive' }
  if (stopping || agentShutdown === 'pending' || agentShutdown === 'delayed')
    return { tone: 'transition', label: 'stopping' }
  if (agentShutdown === 'unverified') return { tone: 'inactive' }
  if (state.label === 'starting' || state.label === 'stopping') {
    const current = state.reported !== null && (state.label === 'stopping' || state.reported) &&
      (!transition || now < transition.expiresAtMs)
    return current ? { tone: 'transition', label: state.label } : { tone: 'inactive' }
  }
  if (transition && now < transition.expiresAtMs && state.reported !== null &&
      (capability !== 'agent' || state.reported)) return { tone: 'transition', label: transition.label }
  return { tone: state.active ? 'active' : 'inactive' }
}

export function capabilityState(capability: ShadowName, sparkplugShadow: unknown, sparkplugReady: boolean,
  agentStatus: AgentCapabilityStatus | undefined, agentActive: boolean,
  simulationFresh: boolean, simulationExpiresAtMs: number | null | undefined, now = Date.now()) {
  const observed = sparkplugReady
    ? extractSparkplugCapabilityAvailability(sparkplugShadow, capability) : null
  const active = capability === 'agent' ? agentActive : observed === true && (capability !== 'simulation' || simulationFresh)
  const label = capability === 'agent' ? (active ? 'running' : agentStatus?.active === false ? agentStatus.label : 'unavailable')
    : active ? 'active' : 'inactive'
  const state = active ? 'available' : capability === 'agent' ?
    (agentStatus?.active === false ? agentStatus.label : 'unavailable') : observed === false ? 'inactive' : 'unavailable'
  const activeAgentReason = capability === 'agent' && !active && agentStatus?.active === true
    ? !sparkplugReady ? 'device readiness unavailable' : observed === null ? 'device agent capability not reported'
      : observed === false ? 'device agent capability inactive'
      : now >= agentStatus.activationDeadlineMs ? 'agent activation expired'
        : now >= agentStatus.expiresAtMs ? 'agent verification expired' : 'agent status unavailable'
    : undefined
  const agentReason = activeAgentReason ?? (agentStatus?.active === false ? agentStatus.reason : undefined)
  const message = capability === 'agent' && !active && agentReason
    ? `agent ${state} · ${agentReason}`
    : capability === 'simulation' && observed === true && simulationExpiresAtMs != null && !simulationFresh
      ? 'simulation readiness expired' : state === 'unavailable' ? `${capability} status unavailable` : `${capability} ${state}`
  const logState = capability === 'agent' && !active ? `${state}:${agentReason ?? ''}` :
    message === 'simulation readiness expired' ? 'expired' : state
  const reported = extractIsSparkplugUnavailable(sparkplugShadow) ? null : observed
  return { active, label, state, message, logState, reported }
}
