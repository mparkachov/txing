import { useMemo, type ReactNode } from 'react'
import type { AppNotificationInput } from './app-notifications'
import { SessionEventTracker } from './session-event-tracker'
import { SessionEventContext } from './session-events'

export function SessionEventProvider({ thingId, log, children }: {
  thingId: string | null; log: (event: AppNotificationInput) => void; children: ReactNode
}) {
  const tracker = useMemo(() => thingId ? new SessionEventTracker(thingId, log) : null, [thingId, log])
  return <SessionEventContext.Provider value={tracker}>{children}</SessionEventContext.Provider>
}
