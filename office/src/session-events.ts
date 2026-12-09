import { createContext, useCallback, useContext, useMemo } from 'react'
import type { NotificationTone } from './app-notifications'
import type { SessionEventTracker } from './session-event-tracker'

export const SessionEventContext = createContext<SessionEventTracker | null>(null)

export function useSessionEvents() {
  const tracker = useContext(SessionEventContext)
  const transition = useCallback((topic: string, state: string, message: string,
    tone: NotificationTone = 'neutral', initial = false) => {
    tracker?.transition(topic, state, message, tone, initial)
  }, [tracker])
  const event = useCallback((topic: string, message: string, tone: NotificationTone = 'neutral') => {
    tracker?.event(topic, message, tone)
  }, [tracker])
  return useMemo(() => ({ transition, event }), [transition, event])
}
