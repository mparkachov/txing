import type { AgentCapabilityStatus } from './agent-shadow-status'
import type { ShadowName } from './shadow-protocol'
import { extractSparkplugCapabilityAvailability } from './sparkplug-model'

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
  return { active, label, state, message, logState }
}
