import type { AgentConversationRun, OpenPeer } from './agent-conversation'

// The URL is deliberately fixed: local mode must never send signaling to a
// remote host, and access tokens travel only over the authenticated data channel.
export async function connectLocalAgent(thingId: string): Promise<{ run: AgentConversationRun; open: OpenPeer; close: () => void }> {
  const socket = new WebSocket('ws://127.0.0.1:8765/conversation', 'txing.agent.local.v1')
  let closed = false
  let peer: RTCPeerConnection | undefined
  const close = () => {
    if (closed) return
    closed = true
    socket.close()
    peer?.close()
  }
  try {
    const run = await new Promise<AgentConversationRun>((resolve, reject) => {
      const timer = setTimeout(() => fail(), 5000)
      const fail = () => { clearTimeout(timer); reject(new Error('Local agent unavailable')) }
      socket.addEventListener('error', fail, { once: true })
      socket.addEventListener('close', fail, { once: true })
      socket.addEventListener('message', (event) => {
        try {
          const value: unknown = JSON.parse(String(event.data))
          if (!value || typeof value !== 'object' || Array.isArray(value)) return fail()
          const identity = value as Record<string, unknown>
          if (identity.type !== 'identity' || identity.thingId !== thingId || typeof identity.runId !== 'string' ||
              !/^[0-9a-f]{48}$/.test(identity.runId) || typeof identity.deadlineMs !== 'number' ||
              !Number.isSafeInteger(identity.deadlineMs) || identity.deadlineMs <= Date.now() ||
              identity.deadlineMs > Date.now() + 50 * 60 * 1000) return fail()
          clearTimeout(timer)
          socket.removeEventListener('error', fail)
          socket.removeEventListener('close', fail)
          resolve({ thingId, runId: identity.runId, deadlineMs: identity.deadlineMs })
        } catch { fail() }
      }, { once: true })
    })
    const open: OpenPeer = async (accept, signal, ended) => {
      signal.throwIfAborted()
      const pc = new RTCPeerConnection({ iceServers: [] })
      peer = pc
      signal.addEventListener('abort', close, { once: true })
      accept(pc.createDataChannel('txing.conversation.v1', { ordered: true }))
      pc.addEventListener('connectionstatechange', () => {
        if (pc.connectionState === 'failed' || pc.connectionState === 'disconnected') ended()
      })
      const candidates: RTCIceCandidate[] = []
      const remoteCandidates: RTCIceCandidateInit[] = []
      let offered = false
      const send = (type: string, value: unknown) => socket.send(JSON.stringify({ type, payload: JSON.stringify(value) }))
      pc.addEventListener('icecandidate', ({ candidate }) => {
        if (!candidate) return
        if (offered) send('ice', candidate.toJSON())
        else candidates.push(candidate)
      })
      await new Promise<void>((resolve, reject) => {
        const timer = setTimeout(() => finish(new Error('Local signaling timed out')), 20_000)
        let settled = false
        const finish = (error?: Error) => {
          if (settled) return
          settled = true
          clearTimeout(timer)
          if (error) reject(error)
          else resolve()
        }
        signal.addEventListener('abort', () => finish(new Error('Cancelled')), { once: true })
        socket.addEventListener('close', () => { finish(new Error('Local signaling closed')); ended() }, { once: true })
        socket.addEventListener('error', () => finish(new Error('Local signaling failed')), { once: true })
        socket.addEventListener('message', (event) => {
          try {
            const message = JSON.parse(String(event.data)) as { type?: string; payload?: string }
            if (typeof message.payload !== 'string') throw new Error('Invalid signaling')
            const value: RTCSessionDescriptionInit | RTCIceCandidateInit = JSON.parse(message.payload)
            if (message.type === 'answer') {
              void pc.setRemoteDescription(value as RTCSessionDescriptionInit).then(async () => {
                for (const candidate of remoteCandidates.splice(0)) await pc.addIceCandidate(candidate).catch(() => undefined)
                finish()
              }).catch(() => finish(new Error('Invalid answer')))
            } else if (message.type === 'ice') {
              if (!pc.remoteDescription) remoteCandidates.push(value as RTCIceCandidateInit)
              else void pc.addIceCandidate(value as RTCIceCandidateInit).catch(() => undefined)
            }
          } catch { finish(new Error('Invalid signaling')) }
        })
        void pc.createOffer().then((offer) => pc.setLocalDescription(offer)).then(() => {
          if (!pc.localDescription || signal.aborted) throw new Error('Offer unavailable')
          send('offer', pc.localDescription.toJSON())
          offered = true
          for (const candidate of candidates.splice(0)) send('ice', candidate.toJSON())
        }).catch(() => finish(new Error('Local offer failed')))
      }).catch((error: unknown) => { close(); throw error })
    }
    return { run, open, close }
  } catch (error) { close(); throw error }
}
