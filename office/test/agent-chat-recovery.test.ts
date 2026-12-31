import { afterEach, beforeEach, expect, test, vi } from 'bun:test'
import { AgentChatRecovery } from '../src/agent-chat-recovery'
import type { AgentConversationRun, ConversationState, OpenPeer } from '../src/agent-conversation'

beforeEach(() => { vi.useFakeTimers() })
afterEach(() => { vi.useRealTimers() })

class Channel extends EventTarget {
  readyState = 'open'
  sent: { type: string; token?: string }[] = []
  send(body: string) { this.sent.push(JSON.parse(body)) }
  receive(body: unknown) { this.dispatchEvent(new MessageEvent('message', { data: JSON.stringify(body) })) }
  close() {
    if (this.readyState === 'closed') return
    this.readyState = 'closed'
    this.dispatchEvent(new Event('close'))
  }
}

function viewer() {
  const recovery = new AgentChatRecovery()
  const run = { thingId: 'virtual-quad', runId: 'one', deadlineMs: Date.now() + 300_000, requireLive: true }
  const channels: Channel[] = []
  const states: { state: ConversationState; recovering: boolean }[] = []
  const open: OpenPeer = async (accept) => {
    const channel = new Channel()
    channels.push(channel)
    accept(channel as unknown as RTCDataChannel)
  }
  const current = () => channels.at(-1)!
  let tokenReads = 0
  const connect = (overrides: Partial<AgentConversationRun> = {}) => recovery.connect(
    { ...run, ...overrides },
    async () => ({ idToken: 'id', accessToken: String(++tokenReads), expiresAt: run.deadlineMs }),
    open, (state, recovering) => states.push({ state, recovering }), () => {},
  )
  const handshake = async (response = 'ready', change: Partial<AgentConversationRun> = {}) => {
    current().receive({ type: 'hello', thingId: run.thingId, runId: run.runId, ...change })
    await Promise.resolve()
    current().receive(response === 'ready'
      ? { type: 'ready', features: ['text', 'telemetry_v1', 'live_status_v1'] }
      : response === 'unauthorized' ? { type: 'error', code: 'unauthorized' } : { type: response })
  }
  const live = () => current().receive({
    type: 'live_status', seq: 1, sentAtMs: Date.now(), session: true, sideband: true, telemetry: true,
    mcp: true, unavailable: false, video: 'ready', turn: 0, outcome: 'none',
  })
  return { connect, channels, current, handshake, live, latest: () => states.at(-1)! }
}

test('a shadow gap hides the admitted panel and transient Busy recovers on the same run', async () => {
  const office = viewer()
  const panel = office.connect()
  await office.handshake()
  panel.end()
  vi.advanceTimersByTime(12_000)
  expect(office.channels).toHaveLength(1)
  const rejoined = office.connect()
  // The retired peer still owns the slot until the agent detects its loss.
  for (const delay of [2_000, 4_000, 8_000, 10_000]) {
    await office.handshake('busy')
    expect(office.latest().recovering).toBe(true)
    const previous = office.current()
    expect(previous.readyState).toBe('closed')
    vi.advanceTimersByTime(delay - 1)
    expect(office.current()).toBe(previous)
    vi.advanceTimersByTime(1)
    expect(office.current()).not.toBe(previous)
  }
  await office.handshake()
  expect(office.current().sent).toMatchObject([{ type: 'auth', token: '6' }])
  expect(office.latest()).toMatchObject({ state: { phase: 'ready' }, recovering: false })
  expect(rejoined.submit('before fresh evidence')).toBe(false)
  office.live()
  expect(rejoined.submit('new question')).toBe(true)
  rejoined.end()
})

test('a second window stays Busy and never retries or displaces the active window', async () => {
  const first = viewer(), second = viewer()
  const owner = first.connect(), other = second.connect()
  await first.handshake()
  await second.handshake('busy')
  vi.advanceTimersByTime(65_000)
  expect(second.channels).toHaveLength(1)
  expect(second.latest()).toMatchObject({ state: { phase: 'busy' }, recovering: false })
  expect(other.submit('not admitted')).toBe(false)
  expect(first.current().readyState).toBe('open')
  first.live()
  expect(owner.submit('status')).toBe(true)
  owner.end()
  other.end()
})

test('a disconnected peer never replays a pending turn or accepts a late reply', async () => {
  const office = viewer()
  const panel = office.connect()
  await office.handshake()
  office.live()
  const old = office.current()
  expect(panel.submit('pending command')).toBe(true)
  old.close()
  expect(office.latest().state.turns[0].status).toBe('interrupted')
  vi.advanceTimersByTime(2_000)
  await office.handshake()
  office.live()
  expect(office.latest().state.turns).toEqual([])
  expect(office.current().sent.map(item => item.type)).toEqual(['auth'])
  expect(office.latest().state.parameterQueries.enabled).toBe(false)
  expect(panel.submit('new question')).toBe(true)
  old.receive({ type: 'reply', id: 1, text: 'stale' })
  expect(office.latest().state.turns[0].status).toBe('pending')
  office.current().receive({ type: 'reply', id: 1, text: 'current' })
  expect(office.latest().state.turns[0].reply).toBe('current')
  panel.end()
})

test('another window admitted during a gap keeps chat until it leaves, even after retries', async () => {
  const office = viewer(), other = viewer()
  const panel = office.connect()
  await office.handshake()
  panel.end()
  const owner = other.connect()
  await other.handshake()
  const retry = office.connect()
  for (const delay of [2_000, 4_000, 8_000, 10_000, 10_000, 10_000]) {
    await office.handshake('busy')
    expect(office.current().sent.map(item => item.type)).toEqual(['auth', 'close'])
    expect(retry.submit('unavailable')).toBe(false)
    vi.advanceTimersByTime(delay)
  }
  await office.handshake('busy')
  vi.advanceTimersByTime(65_000)
  expect(office.channels).toHaveLength(8)
  expect(office.latest()).toMatchObject({ state: { phase: 'busy' }, recovering: false })
  expect(other.channels).toHaveLength(1)
  other.live()
  expect(owner.submit('status')).toBe(true)
  owner.end()
  retry.end()
  const manual = office.connect()
  await office.handshake()
  expect(office.latest().state.phase).toBe('ready')
  manual.end()
})

test('a failed reconnect can retry, but a peer identifying a different run receives no credentials', async () => {
  const office = viewer()
  const panel = office.connect()
  await office.handshake()
  office.current().close()
  vi.advanceTimersByTime(2_000)
  office.current().close()
  vi.advanceTimersByTime(4_000)
  await office.handshake('ready', { runId: 'stale' })
  expect(office.current().sent.map(item => item.type)).toEqual(['close'])
  expect(office.latest()).toMatchObject({ state: { phase: 'ended' }, recovering: false })
  vi.advanceTimersByTime(65_000)
  expect(office.channels).toHaveLength(3)
  panel.end()
})

test('recovery cannot cross a run or device change or the recovery deadline', async () => {
  for (const change of [{ runId: 'two' }, { thingId: 'tbot' }, {}]) {
    const office = viewer()
    const panel = office.connect()
    await office.handshake()
    panel.end()
    if (!Object.keys(change).length) vi.advanceTimersByTime(60_001)
    const next = office.connect(change)
    await office.handshake('busy', change)
    expect(office.latest()).toMatchObject({ state: { phase: 'busy' }, recovering: false })
    vi.advanceTimersByTime(20_000)
    expect(office.channels).toHaveLength(2)
    next.end()
  }
})

test('a shadow gap during backoff cancels that attempt without renewing the deadline', async () => {
  const office = viewer()
  const panel = office.connect()
  await office.handshake()
  office.current().close()
  vi.advanceTimersByTime(2_000)
  await office.handshake('busy')
  panel.end()
  vi.advanceTimersByTime(57_000)
  expect(office.channels).toHaveLength(2)
  const rejoined = office.connect()
  await office.handshake('busy')
  expect(office.latest()).toMatchObject({ state: { phase: 'busy' }, recovering: false })
  vi.advanceTimersByTime(20_000)
  expect(office.channels).toHaveLength(3)
  rejoined.end()
})

test('unmount, authentication rejection and activation expiry stop automatic attempts', async () => {
  for (const reason of ['unmount', 'unauthorized', 'deadline']) {
    const office = viewer()
    const panel = office.connect({ deadlineMs: Date.now() + (reason === 'deadline' ? 1_000 : 90_000) })
    await office.handshake()
    office.current().close()
    if (reason === 'unmount') panel.end()
    if (reason === 'unauthorized') {
      vi.advanceTimersByTime(2_000)
      await office.handshake('unauthorized')
      expect(office.latest()).toMatchObject({ state: { phase: 'ended' }, recovering: false })
    }
    vi.advanceTimersByTime(65_000)
    expect(office.channels).toHaveLength(reason === 'unauthorized' ? 2 : 1)
    panel.end()
  }
})
