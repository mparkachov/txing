import type { ReactNode } from 'react'
import type { ConversationState } from './agent-conversation'

export function AgentDebugControls({ local, modeSwitch, view, connectionStatus, onParameterQueries }: {
  local: boolean
  modeSwitch?: ReactNode
  view: ConversationState | null
  connectionStatus: string
  onParameterQueries: (enabled: boolean) => void
}) {
  const queries = view?.parameterQueries
  const parameterStatus = !queries?.enabled ? 'Parameter queries are disabled.'
    : queries.status === 'telemetry_unavailable' ? 'No current MAVLink traffic.'
      : queries.status === 'ineligible_redcon' ? 'Parameter queries are unavailable at this REDCON. Telemetry remains available.'
        : queries.status === 'manual_busy' ? 'The control lease is in use. Telemetry remains available.'
          : queries.status === 'lease_busy' ? 'The last query found the control lease busy. Telemetry remains available.'
            : 'A free lease is requested only when a query needs it.'

  return (
    <div className="agent-debug-controls">
      <p>Agent: {local ? 'Local' : 'Cloud'}</p>
      {modeSwitch}
      {modeSwitch && <small>Switching agents starts a new conversation.</small>}
      <p role="status">{connectionStatus || 'Connected'}</p>
      {queries?.supported ? (
        <div className="agent-debug-parameter-queries">
          <label>
            <input type="checkbox" checked={queries.enabled}
              disabled={view?.phase !== 'ready' || queries.pending}
              onChange={(event) => onParameterQueries(event.target.checked)} />
            Enable parameter queries
          </label>
          <small>Uses an available control lease. Releasing it can stop or land the vehicle.</small>
          <small role="status">{parameterStatus}</small>
          {queries.pending && <small role="status">Updating setting…</small>}
          {queries.detail && <small role="status">{queries.detail}</small>}
        </div>
      ) : <small>{view?.phase === 'ready' ? 'This agent does not support parameter queries.' : 'Parameter queries are unavailable until chat connects.'}</small>}
    </div>
  )
}
