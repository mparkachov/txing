import type { ConversationState } from './agent-conversation'

export type ConversationLogEvent = { topic: string; state: string; message: string; once?: boolean; error?: boolean }

// Only fixed categories are logged; prompts, replies, evidence and tokens never are.
export function conversationEvents(previous: ConversationState | null, current: ConversationState): ConversationLogEvent[] {
  const events: ConversationLogEvent[] = []
  if (!previous || previous.phase !== current.phase) {
    let message = { connecting: 'Agent chat connecting', ready: 'Agent chat connected',
      busy: 'Agent chat busy', ended: 'Agent chat ended' }[current.phase]
    if (current.phase === 'ended') {
      const reason = current.detail === 'Agent run ended.' ? 'agent run ended'
        : current.detail === 'The agent run changed. Reconnect to chat.' ? 'agent run changed'
          : current.detail === 'Office authentication failed. Sign in again to chat.' || current.detail === 'Sign in again to chat.'
            ? 'authentication unavailable' : current.detail === 'The agent did not reply. Reconnect to chat.'
              ? 'reply timed out' : current.detail === 'The parameter query setting was not confirmed.'
                ? 'parameter setting timed out' : ''
      if (reason) message += ` · ${reason}`
    }
    events.push({ topic: 'agent-chat', state: current.phase, message })
  }
  if (previous?.phase === 'ready' && current.phase === 'ready') {
    if (previous.parameterQueries.enabled !== current.parameterQueries.enabled) {
      const enabled = current.parameterQueries.enabled
      events.push({ topic: 'agent-parameter-permission', state: enabled ? 'enabled' : 'disabled',
        message: enabled ? 'Agent parameter queries enabled' : 'Agent parameter queries disabled', once: true })
    }
    if (current.parameterQueries.detail && current.parameterQueries.detail !== previous.parameterQueries.detail)
      events.push({ topic: 'agent-parameter-setting', state: 'not-applied', message: 'Agent parameter query setting not applied', once: true, error: true })
    if (current.parameterQueries.enabled && previous.parameterQueries.status !== current.parameterQueries.status) {
      const labels = { disabled: 'disabled', ready: 'ready', telemetry_unavailable: 'MAVLink unavailable',
        ineligible_redcon: 'REDCON ineligible', manual_busy: 'manual control busy', lease_busy: 'control lease busy', unknown: 'unknown' }
      const status = current.parameterQueries.status
      events.push({ topic: 'agent-parameter-status', state: status, message: `Agent parameter queries · ${labels[status]}` })
    }
  }
  for (const turn of current.turns) {
    if (turn.status !== 'failed' || previous?.turns.some((old) => old.id === turn.id && old.status === 'failed')) continue
    const category = turn.failure === 'The agent could not verify the evidence for this reply. Try again.' ? 'evidence unavailable'
      : turn.failure === 'The model service is unavailable. Try again.' ? 'model service unavailable'
        : turn.failure === 'The model returned an invalid reply. Try again.' ? 'invalid model reply'
          : turn.failure === 'This reply was interrupted or expired. Try again.' ? 'interrupted or expired' : 'unavailable'
    events.push({ topic: 'agent-reply-failed', state: category, message: `Agent reply failed · ${category}`, once: true, error: true })
  }
  return events
}
