import { expect, test } from 'bun:test'
import { renderToStaticMarkup } from 'react-dom/server'
import { AgentVideoIcon } from '../src/AgentLiveStatus'
import { livePresentation, readLiveUpdate, type LiveConversation } from '../src/agent-live'
import type { ConversationState } from '../src/agent-conversation'
import { conversationEvents } from '../src/agent-conversation-events'

const initial: LiveConversation = { sequence: 0 }
const now = 100000
const status = (overrides = {}, previous = initial) => readLiveUpdate(previous, {
  seq: previous.sequence + 1, sentAtMs: now, session: true, sideband: true, telemetry: true, mcp: true,
  unavailable: false, video: 'ready', turn: 0, outcome: 'none', ...overrides,
}, now)
test('camera icon is independent of permission to send and never relies on sender counts', () => {
  const render = (live: LiveConversation) =>
    renderToStaticMarkup(<AgentVideoIcon connected={livePresentation(live, false, now).video} />)
  const ready = status()
  expect(render(ready)).toContain('aria-label="GPT-Live receiving video"')
  expect(render(ready)).not.toContain('select')
  for (const video of ['paused', 'waiting', 'sending', 'sampling']) {
    const current = status({ video })
    expect(render(current)).toContain('aria-label="GPT-Live video unavailable"')
    expect(livePresentation(current, false, now)).toMatchObject({ canSend: true, telemetryOnly: true })
  }
  expect(livePresentation(ready, true, now)).toMatchObject({ video: true, canSend: false })
  expect(livePresentation(ready, false, now + 3000)).toMatchObject({ video: false, canSend: false })
  expect(livePresentation(status({ mcp: false }), false, now)).toMatchObject({ video: true, canSend: false })
})

test('Session Log reports transitions and outcomes once without copying chat or provider data', () => {
  const state = (live: LiveConversation): ConversationState => ({
    live, telemetry: true, phase: 'ready', detail: '', turns: [{ id: 1, text: 'private', status: 'answered', reply: 'private' }],
    parameterQueries: { enabled: false, supported: false, pending: false, status: 'disabled', detail: '' },
  })
  const ready = status()
  const first = conversationEvents(state(initial), state(ready))
  expect(JSON.stringify(first)).toContain('No Office questions yet')
  const lost = status({ mcp: false, unavailable: true }, ready)
  expect(conversationEvents(state(ready), state(lost)).map(entry => entry.message))
    .toEqual(['Agent chat unavailable', 'MAVLink MCP unavailable'])
  expect(conversationEvents(state(lost), state(status({}, lost))).map(entry => entry.message))
    .toEqual(['Agent chat restored', 'MAVLink MCP ready'])
  const recent = { turn: 1, model: 'gpt-6-luna', ageMs: 12500, outcome: 'tool_failed', diagnostic: 'private' }
  const failed = status(recent, ready)
  const log = conversationEvents(state(ready), state(failed))
  expect(log.map(entry => entry.message)).toEqual(['gpt-6-luna · MCP call failed · 12 s ago'])
  expect(JSON.stringify(log)).not.toContain('private')
  expect(conversationEvents(state(failed), state(status({ ...recent, ageMs: 13500 }, failed)))).toEqual([])
  const invalid = status({ ...recent, model: 'private' }, failed)
  expect(invalid.sample).toBeUndefined()
  expect(JSON.stringify(conversationEvents(state(failed), state(invalid)))).not.toContain('private')
})
