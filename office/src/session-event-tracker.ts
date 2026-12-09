import type { AppNotificationInput, NotificationTone } from './app-notifications'

// Polls of the same state do not produce entries. A return to a previous
// state is a new transition and must be retained in the session log.
export class SessionEventTracker {
  private readonly states = new Map<string, string>()
  private readonly thingId: string
  private readonly log: (event: AppNotificationInput) => void

  constructor(thingId: string, log: (event: AppNotificationInput) => void) {
    this.thingId = thingId
    this.log = log
  }

  transition(topic: string, state: string, message: string, tone: NotificationTone = 'neutral', initial = false): void {
    const previous = this.states.get(topic)
    if (previous === state) return
    this.states.set(topic, state)
    if (previous === undefined && !initial) return
    this.log({ tone, message, dedupeKey: `session:${topic}:${state}`, objectId: this.thingId })
  }

  event(topic: string, message: string, tone: NotificationTone = 'neutral'): void {
    this.log({ tone, message, dedupeKey: `session:${topic}`, objectId: this.thingId })
  }
}
