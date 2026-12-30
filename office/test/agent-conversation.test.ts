import { expect, spyOn, test } from 'bun:test'
import { AgentConversationSession, readAgentConversationRun, type ConversationState } from '../src/agent-conversation'

const shadow = (state: string, deadline = 100) => ({
  state: { reported: { lifecycle: { state, verifiedAt: 97 },
    activation: { id: 'activation', startedAt: 90, deadline }, run: { id: 'run', readinessProfile: 'live-mcp' },
    runtime: { runId: 'run', sampledAt: 99, mavlink: { state: 'connected' }, chat: {
      available: true, verifiedAt: 98, live: { state: 'connected', videoConnected: false },
      model: { id: 'gpt-6.3-astra', state: 'verified' }, mcp: { state: 'verified' },
    } } } },
})

test('discovers a running TBot without camera state and requires a matching quad activation', () => {
  expect(readAgentConversationRun(shadow('running'), 'tbot-1', 99_999))
    .toEqual({ thingId: 'tbot-1', runId: 'run', deadlineMs: 100_000, requireLive: true })
  expect(readAgentConversationRun(shadow('running'), 'virtual-quad-1', 99_999, 'activation')?.runId).toBe('run')
  expect(readAgentConversationRun(shadow('running'), 'virtual-quad-1', 99_999, 'previous')).toBeNull()
  expect(readAgentConversationRun(shadow('running'), 'virtual-quad-1', 99_999, null)).toBeNull()
  expect(readAgentConversationRun(shadow('stopped'), 'tbot-1', 99_999)).toBeNull()
  expect(readAgentConversationRun(shadow('running'), 'tbot-1', 100_000)).toBeNull()
})

class Channel extends EventTarget {
  sent: unknown[] = []
  readyState = 'open'
  send(body: string) { this.sent.push(JSON.parse(body)) }
  receive(body: unknown) { this.dispatchEvent(new MessageEvent('message', { data: JSON.stringify(body) })) }
  close() {
    if (this.readyState === 'closed') return
    this.readyState = 'closed'
    this.dispatchEvent(new Event('close'))
  }
}

function fixture(runId = 'run-1', requireLive = false) {
  const channel = new Channel()
  const states: ConversationState[] = []
  const run = { thingId: 'tbot-1', runId, requireLive, deadlineMs: Date.now() + 10_000 }
  let tokenReads = 0
  const timeouts: string[] = []
  const session = new AgentConversationSession(run, async () => {
    tokenReads += 1
    return { accessToken: 'access-token', idToken: 'id-token', expiresAt: run.deadlineMs }
  }, (state) => states.push(state), (timeout) => timeouts.push(timeout))
  session.start(async (accept) => accept(channel as unknown as RTCDataChannel))
  const hello = { type: 'hello', thingId: run.thingId, runId: run.runId }
  return { channel, run, session, hello, state: () => states.at(-1), tokenReads: () => tokenReads, timeouts }
}

test('a hosted Live run rejects a peer missing telemetry or current Live status', async () => {
  for (const features of [['text', 'telemetry_v1'], ['text', 'live_status_v1']]) {
    const f = fixture('hosted', true)
    f.channel.receive(f.hello)
    await Promise.resolve()
    f.channel.receive({ type: 'ready', features })
    expect(f.state()?.phase).toBe('ended')
    expect(f.session.submit('status')).toBe(false)
    expect(f.channel.readyState).toBe('closed')
  }
})

test('withholds credentials from a stale run and closes the peer', () => {
  const f = fixture()
  f.channel.receive({ ...f.hello, runId: 'old-run' })
  expect(f.tokenReads()).toBe(0)
  expect(f.channel.sent).toEqual([{ type: 'close' }])
  expect(f.state()?.phase).toBe('ended')
  expect(f.channel.readyState).toBe('closed')
})

test('reports chat unavailable when signaling cannot open', async () => {
  const states: ConversationState[] = []
  const run = { thingId: 'tbot-1', runId: 'run-1', deadlineMs: Date.now() + 10_000 }
  const session = new AgentConversationSession(run, async () => {
    throw new Error('This peer should not request credentials')
  }, state => states.push(state))
  try {
    session.start(async () => { throw new Error('Signaling channel unavailable') })
    await Bun.sleep(0)
    expect(states.at(-1)?.phase).toBe('ended')
    expect(states.at(-1)?.detail).toMatch(/^Chat unavailable for this run\./)
    expect(session.submit('message')).toBe(false)
  } finally { session.end('Test complete') }
})

test('reports the activation deadline even if the handshake never finishes', async () => {
  const states: ConversationState[] = []
  const timeouts: string[] = []
  const run = { thingId: 'tbot-1', runId: 'run-1', deadlineMs: Date.now() + 40 }
  const session = new AgentConversationSession(run, async () => { throw new Error('unexpected token request') },
    (state) => states.push(state), (timeout) => timeouts.push(timeout))
  session.start(async () => { await new Promise<void>(() => {}) })
  await Bun.sleep(100)
  expect(timeouts).toEqual(['activation'])
  expect(states.at(-1)?.phase).toBe('ended')
  session.end('Agent run ended.')
  expect(timeouts).toEqual(['activation'])
})

test('sends access credentials only after hello and matches each Roger to its pending turn', async () => {
  const f = fixture()
  try {
    expect(f.session.submit('too soon')).toBe(false)
    f.channel.receive(f.hello)
    await Promise.resolve()
    expect(f.channel.sent).toEqual([{ type: 'auth', token: 'access-token', features: ['parameter_queries_v1', 'telemetry_v1', 'live_status_v1'] }])
    f.channel.receive({ type: 'ready', features: ['text'] })
    expect(f.state()?.phase).toBe('ready')
    expect(f.session.submit(' hello ')).toBe(true)
    expect(f.channel.sent.at(-1)).toEqual({ type: 'message', id: 1, text: 'hello' })
    f.channel.receive({ type: 'reply', id: 2, text: 'Roger' })
    expect(f.state()?.turns[0].status).toBe('pending')
    f.channel.receive({ type: 'reply', id: 1, text: 'Roger' })
    f.channel.receive({ type: 'reply', id: 1, text: 'duplicate' })
    expect(f.state()?.turns).toEqual([{ id: 1, text: 'hello', status: 'answered', reply: 'Roger' }])
    expect(f.session.submit('second')).toBe(true)
    f.session.end('Agent run ended.')
    f.channel.receive({ type: 'reply', id: 2, text: 'Roger' })
    expect(f.state()?.turns[1]).toEqual({ id: 2, text: 'second', status: 'interrupted' })
    expect(f.session.submit('replacement')).toBe(false)
  } finally { f.session.end('Test complete') }
})

test('shows busy and requires a new connection to try again', async () => {
  const f = fixture()
  try {
    f.channel.receive(f.hello)
    await Promise.resolve()
    f.channel.receive({ type: 'busy' })
    expect(f.state()?.phase).toBe('busy')
    expect(f.channel.readyState).toBe('closed')
    expect(f.session.submit('hello')).toBe(false)
  } finally { f.session.end('Test complete') }
})

test('ends the conversation when Office authentication is rejected', async () => {
  const f = fixture()
  try {
    f.channel.receive(f.hello)
    await Promise.resolve()
    f.channel.receive({ type: 'error', code: 'unauthorized' })

    expect(f.state()?.phase).toBe('ended')
    expect(f.state()?.detail).toBe('Office authentication failed. Sign in again to chat.')
    expect(f.channel.readyState).toBe('closed')
    expect(f.session.submit('unauthorized turn')).toBe(false)
    expect(f.channel.sent).toEqual([{ type: 'auth', token: 'access-token', features: ['parameter_queries_v1', 'telemetry_v1', 'live_status_v1'] }, { type: 'close' }])
  } finally { f.session.end('Test complete') }
})

test('interrupts a pending turn and does not send it to a replacement run', async () => {
  const original = fixture()
  const replacement = fixture('run-2')
  try {
    original.channel.receive(original.hello)
    await Promise.resolve()
    original.channel.receive({ type: 'ready', features: ['text'] })
    expect(original.session.submit('old turn')).toBe(true)
    original.session.end('Agent run ended.')

    replacement.channel.receive(replacement.hello)
    await Promise.resolve()
    replacement.channel.receive({ type: 'ready', features: ['text'] })
    original.channel.receive({ type: 'reply', id: 1, text: 'Roger' })

    expect(original.state()?.turns).toEqual([{ id: 1, text: 'old turn', status: 'interrupted' }])
    expect(replacement.state()?.turns).toEqual([])
    expect(replacement.channel.sent).toEqual([{ type: 'auth', token: 'access-token', features: ['parameter_queries_v1', 'telemetry_v1', 'live_status_v1'] }])
    expect(replacement.session.submit('new turn')).toBe(true)
    expect(replacement.channel.sent.at(-1)).toEqual({ type: 'message', id: 1, text: 'new turn' })
  } finally {
    original.session.end('Test complete')
    replacement.session.end('Test complete')
  }
})

test('parameter query authorization is negotiated, acknowledged and reset on replacement', async () => {
  const f = fixture()
  const replacement = fixture('run-2')
  try {
    f.channel.receive(f.hello)
    await Promise.resolve()
    f.channel.receive({ type: 'ready', features: ['text', 'parameter_queries_v1'] })
    expect(f.state()?.parameterQueries).toMatchObject({ supported: true, enabled: false, pending: false })
    expect(f.channel.sent).toHaveLength(1)
    expect(f.session.setParameterQueries(true)).toBe(true)
    expect(f.channel.sent.at(-1)).toEqual({ type: 'parameter_queries', id: 1, enabled: true })
    expect(f.state()?.parameterQueries).toMatchObject({ enabled: false, pending: true })
    f.channel.receive({ type: 'parameter_queries', id: 2, enabled: true })
    expect(f.state()?.parameterQueries).toMatchObject({ enabled: false, pending: true })
    f.channel.receive({ type: 'parameter_queries', id: 1, enabled: true, status: 'ineligible_redcon' })
    expect(f.state()?.parameterQueries).toMatchObject({ enabled: true, pending: false, status: 'ineligible_redcon' })
    f.channel.receive({ type: 'parameter_queries_status', status: 'lease_busy' })
    expect(f.state()?.parameterQueries.status).toBe('lease_busy')
    f.channel.receive({ type: 'parameter_queries_status', status: 'telemetry_unavailable' })
    expect(f.state()?.parameterQueries.status).toBe('telemetry_unavailable')
    expect(f.session.setParameterQueries(false)).toBe(true)
    expect(f.channel.sent.at(-1)).toEqual({ type: 'parameter_queries', id: 2, enabled: false })
    f.channel.receive({ type: 'parameter_queries', id: 2, enabled: false })
    expect(f.state()?.parameterQueries).toMatchObject({ enabled: false, pending: false })
    f.channel.receive({ type: 'parameter_queries_status', status: 'ready' })
    expect(f.state()?.parameterQueries.enabled).toBe(false)
    f.session.end('Agent run ended.')
    f.channel.receive({ type: 'parameter_queries', id: 2, enabled: true })
    expect(f.state()?.parameterQueries).toMatchObject({ supported: false, enabled: false })
    replacement.channel.receive(replacement.hello)
    await Promise.resolve()
    replacement.channel.receive({ type: 'ready', features: ['text', 'parameter_queries_v1'] })
    expect(replacement.state()?.parameterQueries).toMatchObject({ supported: true, enabled: false })
  } finally { f.session.end('Test complete'); replacement.session.end('Test complete') }
})

test('an older agent does not expose parameter authorization', async () => {
  const f = fixture()
  try {
    f.channel.receive(f.hello)
    await Promise.resolve()
    f.channel.receive({ type: 'ready', features: ['text'] })
    expect(f.state()?.parameterQueries.supported).toBe(false)
    expect(f.session.setParameterQueries(true)).toBe(false)
    expect(f.channel.sent).toHaveLength(1)
  } finally { f.session.end('Test complete') }
})

test('model replies carry correlated evidence and provider failure leaves chat usable', async () => {
  const f = fixture()
  try {
    f.channel.receive(f.hello)
    await Promise.resolve()
    f.channel.receive({ type: 'ready', features: ['text', 'telemetry_v1'] })
    expect(f.state()?.telemetry).toBe(true)
    expect(f.session.submit('Where are we?')).toBe(true)
    f.channel.receive({ type: 'reply', id: 1, text: 'Position observed.', evidence: [
      { id: 'tool-1', tool: 'inspect_telemetry', data: { availability: 'available', ageMs: 200 } },
    ] })
    expect(f.state()?.turns[0].evidence?.[0].id).toBe('tool-1')
    expect(f.session.submit('And now?')).toBe(true)
    f.channel.receive({ type: 'turn_error', id: 2, code: 'provider_unavailable' })
    expect(f.state()?.turns[1].status).toBe('failed')
    expect(f.state()?.turns[1].failure).toBe('The model service is unavailable. Try again.')
    expect(f.state()?.phase).toBe('ready')
    expect(f.session.submit('Try again')).toBe(true)
    f.channel.receive({ type: 'turn_error', id: 3, code: 'evidence_unavailable' })
    expect(f.state()?.turns[2].failure).toContain('Check the device state before repeating any command')
    expect(f.state()?.turns[2].failure).not.toContain('Try again')
    expect(f.session.submit('Try once more')).toBe(true)
    f.channel.receive({ type: 'turn_error', id: 4, code: 'private untrusted detail' })
    expect(f.state()?.turns[3].failure).toBe('The agent could not complete this reply. Try again.')
  } finally { f.session.end('Test complete') }
})

test('allows the longer camera reply timeout advertised by the telemetry agent', async () => {
  const f = fixture()
  const scheduler = spyOn(globalThis, 'setTimeout')
  try {
    f.channel.receive(f.hello)
    await Promise.resolve()
    f.channel.receive({ type: 'ready', features: ['text', 'telemetry_v1'], replyTimeoutMs: 65_000 })
    expect(f.session.submit('What does the quad see?')).toBe(true)
    expect(scheduler.mock.calls.at(-1)?.[1]).toBe(65_000)
  } finally {
    scheduler.mockRestore()
    f.session.end('Test complete')
  }
})

test('closes the conversation if a parameter grant is not acknowledged', async () => {
  const f = fixture()
  try {
    f.channel.receive(f.hello)
    await Promise.resolve()
    f.channel.receive({ type: 'ready', features: ['text', 'parameter_queries_v1'] })
    expect(f.session.setParameterQueries(true)).toBe(true)
    await Bun.sleep(5_100)
    expect(f.state()?.phase).toBe('ended')
    expect(f.state()?.detail).toBe('The parameter query setting was not confirmed.')
    expect(f.timeouts).toEqual(['parameter setting'])
    expect(f.state()?.parameterQueries.enabled).toBe(false)
    expect(f.channel.readyState).toBe('closed')
  } finally { f.session.end('Test complete') }
}, 7_000)

const liveAuth = { type: 'ready', features: ['text', 'telemetry_v1', 'live_status_v1'] }
const liveUpdate = (seq: number, overrides = {}) => ({
  type: 'live_status', seq, sentAtMs: Date.now(), mcp: true, session: true, telemetry: true, sideband: true,
  video: 'ready', unavailable: false, turn: 0, outcome: 'none', ...overrides,
})

test('hosted Live gates Send, sends only the current telemetry restriction', async () => {
  const f = fixture()
  try {
    f.channel.receive(f.hello)
    await Promise.resolve()
    f.channel.receive(liveAuth)
    expect(f.session.submit('before status')).toBe(false)
    f.channel.receive(liveUpdate(1, { mcp: false }))
    expect(f.session.submit('before qualification')).toBe(false)
    f.channel.receive(liveUpdate(2, { video: 'paused' }))
    expect(f.session.submit('status')).toBe(true)
    expect(f.channel.sent.at(-1)).toEqual({ type: 'message', id: 1, text: 'status', telemetryOnly: true })
    f.channel.receive(liveUpdate(3))
    f.channel.receive({ type: 'reply', id: 1, text: 'ok' })
    expect(f.session.submit('view')).toBe(true)
    expect(f.channel.sent.at(-1)).toEqual({ type: 'message', id: 2, text: 'view', telemetryOnly: false })
    f.channel.receive({ type: 'turn_error', id: 2, code: 'model_rejected' })
    expect(f.state()?.turns[1].failure).toContain('configured model')
    expect(f.channel.sent.length).toBe(3)
    expect(f.session.submit('new question')).toBe(true)
    f.channel.receive({ type: 'turn_error', id: 3, code: 'evidence_unavailable' })
    expect(f.state()?.live?.sample?.video).toBe('ready')
    expect(f.session.submit('fresh turn')).toBe(true)
  } finally { f.session.end('Test complete') }
  expect(f.state()?.live).toBeUndefined()
  f.channel.receive(liveUpdate(4))
  expect(f.state()?.live).toBeUndefined()
})

test('disconnect clears Live evidence and a replacement needs its own fresh sample', async () => {
  const first = fixture('first')
  const replacement = fixture('replacement')
  try {
    first.channel.receive(first.hello)
    await Promise.resolve()
    first.channel.receive(liveAuth)
    first.channel.receive(liveUpdate(1))
    expect(first.session.submit('question')).toBe(true)
    first.channel.close()
    expect(first.state()).toMatchObject({ phase: 'ended', liveEnded: true })
    expect(first.state()?.live).toBeUndefined()
    expect(first.state()?.turns[0].status).toBe('interrupted')
    replacement.channel.receive(replacement.hello)
    await Promise.resolve()
    replacement.channel.receive(liveAuth)
    first.channel.receive(liveUpdate(2))
    expect(replacement.session.submit('before fresh sample')).toBe(false)
    replacement.channel.receive(liveUpdate(1, { video: 'paused' }))
    expect(replacement.session.submit('question')).toBe(true)
    expect(replacement.channel.sent.at(-1)).toMatchObject({ telemetryOnly: true })
  } finally {
    first.session.end('Test complete')
    replacement.session.end('Test complete')
  }
})

test('rejects stale, out-of-order and malformed status and expires without a new message', async () => {
  const f = fixture()
  try {
    f.channel.receive(f.hello)
    await Promise.resolve()
    f.channel.receive(liveAuth)
    f.channel.receive(liveUpdate(1))
    f.channel.receive(liveUpdate(2, { sideband: false }))
    f.channel.receive(liveUpdate(1))
    expect(f.session.submit('late')).toBe(false)
    f.channel.receive(liveUpdate(3, { sentAtMs: Date.now() - 3001 }))
    expect(f.session.submit('stale')).toBe(false)
    f.channel.receive(liveUpdate(4, { video: 'invalid' }))
    expect(f.session.submit('invalid')).toBe(false)
    f.channel.receive(liveUpdate(5, { sentAtMs: Date.now() - 2950 }))
    expect(f.state()?.live?.sample).toBeDefined()
    await Bun.sleep(100)
    expect(f.state()?.live?.sample).toBeUndefined()
    expect(f.session.submit('expired')).toBe(false)
    f.channel.receive(liveUpdate(6, { telemetry: false }))
    expect(f.session.submit('no heartbeat')).toBe(false)
    f.channel.receive(liveUpdate(7))
    expect(f.session.submit('restored')).toBe(true)
  } finally { f.session.end('Test complete') }
})

test('legacy peers ignore unsolicited Live state and keep the original message contract', async () => {
  const f = fixture()
  try {
    f.channel.receive(f.hello)
    await Promise.resolve()
    f.channel.receive({ type: 'ready', features: ['text', 'telemetry_v1'] })
    f.channel.receive(liveUpdate(1))
    expect(f.state()?.live).toBeUndefined()
    expect(f.session.submit('status')).toBe(true)
    expect(f.channel.sent.at(-1)).toEqual({ type: 'message', id: 1, text: 'status' })
  } finally { f.session.end('Test complete') }
})
