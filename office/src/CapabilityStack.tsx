import { useEffect, useMemo, useRef, useState, type ReactElement } from 'react'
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
  const sparkplugReady = sparkplugShadowStatus === 'ready'
  const agentActive = useAgentCapabilityActive(agentStatus, sparkplugShadow, sparkplugReady)
  const agentWait = agentStatus?.active === false && agentStatus.transitionUntilMs
    ? { label: agentStatus.reason ?? agentStatus.label, expiresAtMs: agentStatus.transitionUntilMs } : undefined
  const { transition } = useSessionEvents()
  const visibleCapabilities = useMemo(() => capabilities
    .filter(capability => capability !== 'sparkplug')
    .map(capability => ({
      capability,
      state: capabilityState(capability, sparkplugShadow, sparkplugReady,
        agentStatus, agentActive, simulationFresh, simulationExpiresAtMs),
    })), [capabilities, sparkplugShadow, sparkplugReady, agentStatus, agentActive, simulationFresh, simulationExpiresAtMs])
  const previousCapabilities = useRef<readonly ShadowName[]>([])
  useEffect(() => {
    for (const removed of previousCapabilities.current) {
      if (!capabilities.includes(removed) && removed !== 'sparkplug' && (removed !== 'agent' || logAgent))
        transition(`capability:${removed}`, 'removed', `${removed} capability removed`)
    }
    previousCapabilities.current = capabilities
    for (const { capability, state } of visibleCapabilities) {
      if (capability === 'agent' && !logAgent) continue
      transition(`capability:${capability}`, state.logState, state.message, state.active ? 'success' : 'neutral')
    }
  }, [capabilities, visibleCapabilities, logAgent, transition])
  const nextExpiry = Math.min(...[
    simulationExpiresAtMs, agentWait?.expiresAtMs,
    ...Object.values(transitions ?? {}).map(item => item?.expiresAtMs),
  ].filter((at): at is number => at != null && at > now))
  useEffect(() => {
    if (!Number.isFinite(nextExpiry)) return
    const timer = window.setTimeout(() => setNow(Math.max(nextExpiry, Date.now())), Math.max(0, nextExpiry - Date.now()))
    return () => window.clearTimeout(timer)
  }, [nextExpiry])

  if (visibleCapabilities.length === 0) {
    return null
  }

  const classes = ['catalog-status-capabilities', className].filter(Boolean).join(' ')

  return (
    <span className={classes} aria-label={`Capability status for ${label}`}>
      {visibleCapabilities.slice().reverse().map(({ capability, state }) => {
        const progress = transitions?.[capability] ?? (capability === 'agent' ? agentWait : undefined)
        const badge = capabilityBadge(capability, state, progress, shutdown?.state, now)
        const description = `${capability}: ${badge.tone === 'transition' ? badge.label : badge.tone}`
        return (
          <span
            key={`${thingName}:${capability}`}
            className={`catalog-status-capability catalog-status-capability-${badge.tone}`}
            title={description}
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
