import { afterEach, beforeEach, expect, test } from 'bun:test'
import { connectLocalAgent } from '../src/local-agent-conversation'

const originalWebSocket = globalThis.WebSocket
const originalPeer = globalThis.RTCPeerConnection

class Socket extends EventTarget {
  static latest: Socket
  readonly url: string
  readonly protocol: string
  sent: Array<{ type: string; payload: string }> = []
  closed = false
  constructor(url: string, protocol: string) { super(); this.url = url; this.protocol = protocol; Socket.latest = this }
  send(value: string) { this.sent.push(JSON.parse(value)) }
  receive(value: unknown) { this.dispatchEvent(new MessageEvent('message', { data: JSON.stringify(value) })) }
  close() { if (!this.closed) { this.closed = true; this.dispatchEvent(new Event('close')) } }
}
class Peer extends EventTarget {
  static latest: Peer
  remoteDescription: RTCSessionDescriptionInit | null = null
  localDescription = { type: 'offer', sdp: 'fixture-offer', toJSON: () => ({ type: 'offer', sdp: 'fixture-offer' }) }
  closed = false
  constructor() { super(); Peer.latest = this }
  createDataChannel() { return { close() {} } }
  async createOffer() { return { type: 'offer', sdp: 'fixture-offer' } }
  async setLocalDescription() {}
  async setRemoteDescription(value: RTCSessionDescriptionInit) { this.remoteDescription = value }
  async addIceCandidate() {}
  close() { this.closed = true }
}
beforeEach(() => {
  globalThis.WebSocket = Socket as unknown as typeof WebSocket
  globalThis.RTCPeerConnection = Peer as unknown as typeof RTCPeerConnection
})

test('local discovery rejects a different Thing before opening a peer', async () => {
  const pending = connectLocalAgent('quad-1')
  Socket.latest.receive({ type: 'identity', thingId: 'other', runId: 'a'.repeat(48), deadlineMs: Date.now() + 10_000 })
  await expect(pending).rejects.toThrow('Local agent unavailable')
  expect(Socket.latest.closed).toBe(true)
})

test('local signaling uses loopback and exchanges an offer and answer for the identified run', async () => {
  const pending = connectLocalAgent('quad-1')
  const socket = Socket.latest
  expect(socket.url).toBe('ws://127.0.0.1:8765/conversation')
  expect(socket.protocol).toBe('txing.agent.local.v1')
  socket.receive({ type: 'identity', thingId: 'quad-1', runId: 'a'.repeat(48), deadlineMs: Date.now() + 10_000 })
  const local = await pending
  const abort = new AbortController()
  const opening = local.open(() => {}, abort.signal, () => {})
  await Bun.sleep(0)
  expect(socket.sent[0]?.type).toBe('offer')
  expect(JSON.parse(socket.sent[0].payload)).toEqual({ type: 'offer', sdp: 'fixture-offer' })
  socket.receive({ type: 'answer', payload: JSON.stringify({ type: 'answer', sdp: 'fixture-answer' }) })
  await opening
  expect(Peer.latest.remoteDescription).toEqual({ type: 'answer', sdp: 'fixture-answer' })
  abort.abort()
  expect(socket.closed).toBe(true)
  expect(Peer.latest.closed).toBe(true)
})

afterEach(() => {
  Socket.latest?.close()
  globalThis.WebSocket = originalWebSocket
  globalThis.RTCPeerConnection = originalPeer
})
