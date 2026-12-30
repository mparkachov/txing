import { evidenceUnavailableMessage, type ConversationState } from './agent-conversation'
import type { LiveConversation } from './agent-live'

export type ConversationLogEvent = { topic: string; state: string; message: string; once?: boolean; error?: boolean }

const videoEvents = {
  paused: 'GPT-Live video paused',
  waiting: 'Waiting for simulator video',
  sending: 'Simulator sending video to GPT-Live · reception unconfirmed',
  sampling: 'GPT-Live video reception confirmed · preparing view',
  ready: 'GPT-Live video ready for questions',
}
const outcomes = {
  succeeded: 'delegation succeeded', failed: 'delegation failed', interrupted: 'request interrupted',
  model_rejected: 'configured model rejected', tool_failed: 'MCP call failed', unverified: 'reply unverified',
}

function liveEvents(previous: LiveConversation | undefined, current: LiveConversation): ConversationLogEvent[] {
  const events: ConversationLogEvent[] = []
  const add = (topic: string, message: string, error = false) =>
    events.push({ topic: 'agent-live-' + topic, state: message, message, once: true, error })
  const old = previous?.sample, next = current.sample
  if (!next) {
    if (old) add('expired', 'Agent status expired · GPT-Live reception unknown', true)
    return events
  }
  if (next.unavailable && !old?.unavailable) add('service', 'Agent chat unavailable', true)
  if (old?.unavailable && !next.unavailable) add('service', 'Agent chat restored')
  if (old?.telemetry !== next.telemetry) add('telemetry', next.telemetry ? 'Agent telemetry live' : 'Agent waiting for telemetry')
  if (old?.mcp !== next.mcp) add('mcp', next.mcp ? 'MAVLink MCP ready' : 'MAVLink MCP unavailable')
  if (old?.session !== next.session) add('session', next.session ? 'GPT-Live connected' : 'GPT-Live session unavailable')
  if (next.session && old?.sideband !== next.sideband && (old?.session || !next.sideband))
    add('sideband', next.sideband ? 'GPT-Live control connection restored' : 'GPT-Live control reconnecting')
  if (old?.video !== next.video) add('video', videoEvents[next.video])
  const last = next.last
  if (last && old?.last?.turn !== last.turn) {
    const age = Math.floor(last.ageMs / 1000)
    add('result', [last.model, outcomes[last.outcome], age > 0 ? age + ' s ago' : ''].filter(Boolean).join(' · '),
      last.outcome !== 'succeeded')
  } else if (!old && !last) add('result', 'No Office questions yet')
  return events
}

// Only fixed categories are logged; prompts, replies, evidence and tokens never are.
export function conversationEvents(previous: ConversationState | null, current: ConversationState): ConversationLogEvent[] {
  const events: ConversationLogEvent[] = []
  if (current.live) events.push(...liveEvents(previous?.live, current.live))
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
    const category = turn.failure === evidenceUnavailableMessage ? 'evidence unavailable'
      : turn.failure === 'The model service is unavailable. Try again.' ? 'model service unavailable'
        : turn.failure === 'The model returned an invalid reply. Try again.' ? 'invalid model reply'
          : turn.failure === 'This reply was interrupted or expired. Try again.' ? 'interrupted or expired' : 'unavailable'
    events.push({ topic: 'agent-reply-failed', state: category, message: `Agent reply failed · ${category}`, once: true, error: true })
  }
  return events
}
