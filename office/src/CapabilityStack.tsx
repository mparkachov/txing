import { useEffect, useRef, useState, type ReactElement } from 'react'
import { useAgentCapabilityActive, type AgentCapabilityStatus } from './agent-shadow-status'
import type { ShadowName } from './shadow-protocol'
import { useSessionEvents } from './session-events'
import type { ShutdownStatus } from './agent-shutdown'
import { capabilityBadge, capabilityState, type CapabilityTransitions } from './capability-state'

export type CapabilityStackStatus = 'loading' | 'ready' | 'error'

type CapabilityStackProps = {
  thingName: string
  label: string
  capabilities: readonly ShadowName[]
  sparkplugShadow: unknown | null
  sparkplugShadowStatus: CapabilityStackStatus
  agentStatus?: AgentCapabilityStatus
  shutdown?: ShutdownStatus
  transitions?: CapabilityTransitions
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
  shutdown,
  transitions,
  simulationExpiresAtMs,
  className,
  logAgent = true,
}: CapabilityStackProps): ReactElement | null {
  const [now, setNow] = useState(Date.now)
  const simulationFresh = simulationExpiresAtMs != null && now < simulationExpiresAtMs
  const agentActive = useAgentCapabilityActive(agentStatus, sparkplugShadow, sparkplugShadowStatus === 'ready')
  const agentWait = agentStatus?.active === false && agentStatus.transitionUntilMs
    ? { label: agentStatus.reason ?? agentStatus.label, expiresAtMs: agentStatus.transitionUntilMs } : undefined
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
  const nextExpiry = Math.min(...[
    simulationExpiresAtMs, agentWait?.expiresAtMs,
    ...Object.values(transitions ?? {}).map(item => item?.expiresAtMs),
  ].filter((at): at is number => at != null && at > now))
  useEffect(() => {
    if (!Number.isFinite(nextExpiry)) return
    const timer = window.setTimeout(() => setNow(Math.max(nextExpiry, Date.now())), Math.max(0, nextExpiry - Date.now()))
    return () => window.clearTimeout(timer)
  }, [nextExpiry])

  const visibleCapabilities = capabilities.filter((capability) => capability !== 'sparkplug')
  if (visibleCapabilities.length === 0) {
    return null
  }

  const classes = ['catalog-status-capabilities', className].filter(Boolean).join(' ')

  return (
    <span className={classes} aria-label={`Capability status for ${label}`}>
      {visibleCapabilities.reverse().map((capability) => {
        const state = capabilityState(capability, sparkplugShadow,
          sparkplugShadowStatus === 'ready', agentStatus, agentActive, simulationFresh, simulationExpiresAtMs)
        const progress = transitions?.[capability] ?? (capability === 'agent' ? agentWait : undefined)
        const badge = capabilityBadge(capability, state, progress, shutdown, now)
        const description = `${capability}: ${badge.label}`
        return (
          <span
            key={`${thingName}:${capability}`}
            className={`catalog-status-capability catalog-status-capability-${badge.tone}`}
            title={capability === 'agent' ? undefined : description}
            role="img"
            aria-label={description}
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
