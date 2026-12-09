import { useEffect, useRef, useState, type ReactElement } from 'react'
import { useAgentCapabilityActive, type AgentCapabilityStatus } from './agent-shadow-status'
import type { ShadowName } from './shadow-protocol'
import { useSessionEvents } from './session-events'
import { capabilityState } from './capability-state'

export type CapabilityStackStatus = 'loading' | 'ready' | 'error'

type CapabilityStackProps = {
  thingName: string
  label: string
  capabilities: readonly ShadowName[]
  sparkplugShadow: unknown | null
  sparkplugShadowStatus: CapabilityStackStatus
  agentStatus?: AgentCapabilityStatus
  simulationExpiresAtMs?: number | null
  className?: string
  logAgent?: boolean
}

function CapabilityStack({
  thingName,
  label,
  capabilities,
  sparkplugShadow,
  sparkplugShadowStatus,
  agentStatus,
  simulationExpiresAtMs,
  className,
  logAgent = true,
}: CapabilityStackProps): ReactElement | null {
  const [now, setNow] = useState(Date.now)
  const simulationFresh = simulationExpiresAtMs != null && now < simulationExpiresAtMs
  const agentActive = useAgentCapabilityActive(agentStatus, sparkplugShadow, sparkplugShadowStatus === 'ready')
  const { transition } = useSessionEvents()
  const previousCapabilities = useRef<readonly ShadowName[]>([])
  useEffect(() => {
    for (const removed of previousCapabilities.current) {
      if (!capabilities.includes(removed) && removed !== 'sparkplug' && (removed !== 'agent' || logAgent))
        transition(`capability:${removed}`, 'removed', `${removed} capability removed`)
    }
    previousCapabilities.current = capabilities
    for (const capability of capabilities) {
      if (capability === 'sparkplug' || (capability === 'agent' && !logAgent)) continue
      const state = capabilityState(capability, sparkplugShadow, sparkplugShadowStatus === 'ready',
        agentStatus, agentActive, simulationFresh, simulationExpiresAtMs)
      transition(`capability:${capability}`, state.logState, state.message, state.active ? 'success' : 'neutral')
    }
  }, [capabilities, sparkplugShadow, sparkplugShadowStatus, agentActive, agentStatus, simulationFresh, simulationExpiresAtMs, logAgent, transition])
  useEffect(() => {
    if (!simulationFresh) return
    const timer = window.setTimeout(() => setNow(Math.max(simulationExpiresAtMs, Date.now())), Math.max(0, simulationExpiresAtMs - Date.now()))
    return () => window.clearTimeout(timer)
  }, [simulationFresh, simulationExpiresAtMs])

  const visibleCapabilities = capabilities.filter((capability) => capability !== 'sparkplug')
  if (visibleCapabilities.length === 0) {
    return null
  }

  const classes = ['catalog-status-capabilities', className].filter(Boolean).join(' ')

  return (
    <span className={classes} aria-label={`Capability status for ${label}`}>
      {visibleCapabilities.reverse().map((capability) => {
        const { active: isActive, label: statusLabel } = capabilityState(capability, sparkplugShadow,
          sparkplugShadowStatus === 'ready', agentStatus, agentActive, simulationFresh, simulationExpiresAtMs)
        return (
          <span
            key={`${thingName}:${capability}`}
            className={`catalog-status-capability ${
              isActive
                ? 'catalog-status-capability-active'
                : 'catalog-status-capability-inactive'
            }`}
            title={`${capability}: ${statusLabel}`}
          >
            <span className="catalog-status-capability-dot" aria-hidden="true" />
            <span className="catalog-status-capability-label">{capability}</span>
          </span>
        )
      })}
    </span>
  )
}

export default CapabilityStack
