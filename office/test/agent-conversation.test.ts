import { expect, test } from 'bun:test'
import { AgentConversationSession, readAgentConversationRun, type ConversationState } from '../src/agent-conversation'

const shadow = (state: string, deadline = 100) => ({
  state: { reported: { lifecycle: { state }, activation: { id: 'activation', deadline }, run: { id: 'run' } } },
})

test('discovers a running TBot without camera state and requires a matching quad activation', () => {
  expect(readAgentConversationRun(shadow('running'), 'tbot-1', 99_999))
    .toEqual({ thingId: 'tbot-1', runId: 'run', deadlineMs: 100_000 })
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

function fixture(runId = 'run-1') {
  const channel = new Channel()
  const states: ConversationState[] = []
  const run = { thingId: 'tbot-1', runId, deadlineMs: Date.now() + 10_000 }
  let tokenReads = 0
  const session = new AgentConversationSession(run, async () => {
    tokenReads += 1
    return { accessToken: 'access-token', idToken: 'id-token', expiresAt: run.deadlineMs }
  }, (state) => states.push(state))
  session.start(async (accept) => accept(channel as unknown as RTCDataChannel))
  const hello = { type: 'hello', thingId: run.thingId, runId: run.runId }
  return { channel, run, session, hello, state: () => states.at(-1), tokenReads: () => tokenReads }
}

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
    expect(states.at(-1)).toMatchObject({ phase: 'ended', detail: 'Chat unavailable for this run.' })
    expect(session.submit('message')).toBe(false)
  } finally { session.end('Test complete') }
})

test('sends access credentials only after hello and matches each Roger to its pending turn', async () => {
  const f = fixture()
  try {
    expect(f.session.submit('too soon')).toBe(false)
    f.channel.receive(f.hello)
    await Promise.resolve()
    expect(f.channel.sent).toEqual([{ type: 'auth', token: 'access-token' }])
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
    expect(f.channel.sent).toEqual([{ type: 'auth', token: 'access-token' }, { type: 'close' }])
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
    expect(replacement.channel.sent).toEqual([{ type: 'auth', token: 'access-token' }])
    expect(replacement.session.submit('new turn')).toBe(true)
    expect(replacement.channel.sent.at(-1)).toEqual({ type: 'message', id: 1, text: 'new turn' })
  } finally {
    original.session.end('Test complete')
    replacement.session.end('Test complete')
  }
})
