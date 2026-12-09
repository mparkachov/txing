import type { NotificationTone } from './app-notifications'
import type { ViewerUiState } from './video-session'

type Transition = (topic: string, state: string, message: string, tone?: NotificationTone, initial?: boolean) => void
type Event = (topic: string, message: string, tone?: NotificationTone) => void

// This timer only reports a stalled viewer; it does not cancel or retry it.
export class VideoConnectionEvents {
  private state: ViewerUiState['status'] = 'idle'
  private timer: number | undefined
  constructor(
    transition: Transition,
    event: Event,
    schedule: (fn: () => void, delay: number) => number,
    cancel: (timer: number | undefined) => void,
  ) {
    this.transition = transition
    this.event = event
    this.schedule = schedule
    this.cancel = cancel
  }
  private readonly transition: Transition
  private readonly event: Event
  private readonly schedule: (fn: () => void, delay: number) => number
  private readonly cancel: (timer: number | undefined) => void

  observe(state: ViewerUiState['status']): void {
    if (state === this.state) return
    this.state = state
    this.cancel(this.timer)
    this.timer = undefined
    if (state === 'connecting') {
      this.transition('video-viewer', state, 'Board video connecting', 'neutral', true)
      this.timer = this.schedule(() => {
        this.timer = undefined
        this.event('video-connect-timeout', 'Board video still connecting after 30 seconds', 'error')
      }, 30_000)
    } else if (state === 'streaming') this.transition('video-viewer', state, 'Board video live', 'success', true)
    else if (state === 'ended') this.transition('video-viewer', state, 'Board video ended', 'neutral', true)
    else if (state === 'error') this.transition('video-viewer', state, 'Board video connection failed', 'error', true)
  }

  close(): void {
    this.cancel(this.timer)
    this.timer = undefined
  }
}
