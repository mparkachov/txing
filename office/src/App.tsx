import {
  useCallback,
  useEffect,
  useEffectEvent,
  useMemo,
  useRef,
  useState,
  type MouseEvent as ReactMouseEvent,
  type ReactElement,
} from 'react'
import { extractCyberbrickMavlinkReportedState } from '../../devices/cyberbrick/web/app-model'
import { MavlinkControlProvider } from '../../devices/cyberbrick/web/MavlinkControlPanel'
import {
  beginSignIn,
  clearAuthState,
  getAuthUser,
  refreshTokensIfNeeded,
  signOut,
  type AuthUser,
} from './auth'
import {
  buildDevicePath,
  buildRigPath,
  buildTownPath,
  describeRouteTown,
  parseAppRoute,
  type AppRoute,
} from './app-route'
import {
  appendNotificationLogEntry,
  deserializeNotificationLog,
  dismissAppNotification,
  enqueueAppNotification,
  expireAppNotifications,
  getNextBoardVideoLastErrorNotification,
  notificationLogSessionStorageKey,
  normalizeRuntimeMessage,
  serializeNotificationLog,
  type AppNotification,
  type AppNotificationInput,
  type AppNotificationLogEntry,
} from './app-notifications'
import { shouldSuppressBoardVideoRuntimeError, type DeviceSessionView } from './device-adapter'
import { readAgentStatus } from './agent-shadow-status'
import { agentShadowPollIntervalMs, displayRedcon, readShutdown } from './agent-shutdown'
import { readAgentConversationRun } from './agent-conversation'
import { AgentChat } from './AgentChat'
import { SessionEventProvider } from './SessionEventProvider'
import { SessionEventTracker } from './session-event-tracker'
import { DeviceTransitionLog } from './DeviceTransitionLog'
import { inventoryTransitions } from './device-transition-events'
import { getDeviceWebAdapter } from './device-registry'
import {
  describeThingMetadata,
  formatThingShadowReadError,
  getThingNamedShadow,
  isResourceNotFoundError,
  listRigDevices,
  listTownRigs,
  type DeviceCatalogEntry,
  type RedconCommandLevel,
  type RigCatalogEntry,
  type ThingMetadata,
} from './catalog-api'
import { CmdVelTeleopController } from './cmd-vel-teleop'
import type { Twist } from './cmd-vel'
import { appConfig } from './config'
import DebugPanel from './DebugPanel'
import {
  getRouteDetailPanelOpenState,
  shouldRenderRouteCatalogPanel,
} from './level-detail-panel'
import {
  isRecoverableMcpDriveTransportError,
  isRecoverableMcpActiveControlError,
  shouldSuppressRobotStateTeardownError,
} from './mcp-errors'
import type { McpTransportKind } from './mcp-descriptor'
import { getMcpSteadyMotionHeartbeatIntervalMs } from './mcp-active-control'
import CapabilityStack, { type CapabilityStackStatus } from './CapabilityStack'
import NavigationCountdown from './NavigationCountdown'
import NavigationUserMenu from './NavigationUserMenu'
import NotificationTray from './NotificationTray'
import type {
  ActiveControlLossEvent,
  RobotState,
  ShadowConnectionState,
  ShadowSession,
} from './shadow-api'
import type { ShadowName } from './shadow-protocol'
import {
  publishDirectSparkplugRedconCommand,
  sparkplugCommandTargetMessageType,
  sparkplugCommandTargetThingName,
  resolveThingSparkplugRedconCommandTarget,
} from './sparkplug-command'
import SparkplugPanel from './SparkplugPanel'
import txingLogoUrl from '../../www/txing-logo.png'
import {
  describeRedcon,
  extractIsSparkplugUnavailable,
  extractReportedRedcon,
  extractSparkplugCapabilityAvailability,
  extractSparkplugRedconCommandStatus,
  getTxingRedconToneClass,
  hasReachedTargetRedcon,
  shouldClearPendingTargetRedcon,
} from './sparkplug-model'

type SessionStatus = 'loading' | 'authenticating' | 'signed_out' | 'signed_in'
type AppProps = {
  initialAuthError?: string
}
type DriveControlOwnership = 'unknown' | 'no-owner' | 'current-browser' | 'another-session'
type ShadowSnapshotView = {
  thingName: string
  document: unknown
  updatedAtMs: number
}
type AgentShadowView = {
  thingName: string
  status: 'loading' | 'ready' | 'missing' | 'error'
  json: string
  error: string
  shadow?: unknown
  readAtMs?: number
}
type RigCatalogState = {
  status: 'idle' | 'loading' | 'ready' | 'error'
  rigs: RigCatalogItem[]
  error: string
}
type DeviceCatalogState = {
  status: 'idle' | 'loading' | 'ready' | 'error' | 'not_found'
  devices: DeviceCatalogItem[]
  error: string
}
type CatalogSparkplugStatus = CapabilityStackStatus
type CatalogSparkplugFields = {
  sparkplugShadow: unknown | null
  sparkplugShadowStatus: CatalogSparkplugStatus
  sparkplugShadowError: string
}
type SparkplugCatalogItem = {
  thingName: string
  thingTypeName?: string | null
  capabilities: readonly ShadowName[]
  deviceShadows?: Partial<Record<ShadowName, unknown>>
} & CatalogSparkplugFields
type RigCatalogItem = RigCatalogEntry & CatalogSparkplugFields
type DeviceCatalogItem = DeviceCatalogEntry & SparkplugCatalogItem
type DeviceRoute = {
  town: string
  rig: string
  device: string
}
type ShadowTarget = {
  routeKind: 'town' | 'rig' | 'device' | 'device_video'
  thingName: string
  capabilities: readonly ShadowName[]
  sparkplugGroupId: string
  sparkplugEdgeNodeId: string
}
type ShadowTargetState = {
  status: 'idle' | 'loading' | 'ready' | 'error'
  target: ShadowTarget | null
  error: string
}
type RouteHeaderState = {
  status: 'idle' | 'loading' | 'ready' | 'error'
  metadata: ThingMetadata | null
  sparkplugShadow: unknown | null
  shadowWarning: string
  error: string
}

const defaultMcpActiveTtlMs = 5_000
const robotStatePollIntervalMs = 5_000
const routeSparkplugPollIntervalMs = 2_000
const catalogSparkplugPollIntervalMs = 5_000
const cloudRigInventoryPollIntervalMs = 15_000
const routeSparkplugRedconCommandTimeoutMs = 120_000
const sparkplugRedconCommandSeqModulo = 2_147_000_000
const appHomePath = '/'
const signInRequestParam = 'signin'
let shadowApiModulePromise: Promise<typeof import('./shadow-api')> | null = null

const createSparkplugRedconCommandSeq = (salt: number): number =>
  (Date.now() + salt) % sparkplugRedconCommandSeqModulo

const emptyRigCatalogState = (): RigCatalogState => ({
  status: 'idle',
  rigs: [],
  error: '',
})

const emptyDeviceCatalogState = (): DeviceCatalogState => ({
  status: 'idle',
  devices: [],
  error: '',
})

const emptyShadowTargetState = (): ShadowTargetState => ({
  status: 'idle',
  target: null,
  error: '',
})

const emptyRouteHeaderState = (): RouteHeaderState => ({
  status: 'idle',
  metadata: null,
  sparkplugShadow: null,
  shadowWarning: '',
  error: '',
})

const buildMcpActor = (authUser: AuthUser | null): string => {
  const actor = authUser?.email ?? authUser?.name ?? authUser?.sub ?? ''
  return actor.trim() || 'unknown signed-in user'
}

const getDriveControlOwnership = (
  robotState: RobotState | null,
): DriveControlOwnership => {
  if (!robotState) {
    return 'unknown'
  }
  if (robotState.control.activeOwnerSessionId === null) {
    return 'no-owner'
  }
  return robotState.control.activeHeldByCaller ? 'current-browser' : 'another-session'
}

const loadShadowApiModule = (): Promise<typeof import('./shadow-api')> => {
  if (!shadowApiModulePromise) {
    shadowApiModulePromise = import('./shadow-api')
  }
  return shadowApiModulePromise
}

const getInitialRoute = (): AppRoute => {
  if (typeof window === 'undefined') {
    return { kind: 'root' }
  }

  return parseAppRoute(window.location.pathname)
}

const consumeSignInRequest = (): boolean => {
  if (typeof window === 'undefined') {
    return false
  }

  const currentUrl = new URL(window.location.href)
  if (currentUrl.searchParams.get(signInRequestParam) !== '1') {
    return false
  }

  currentUrl.searchParams.delete(signInRequestParam)
  window.history.replaceState(
    {},
    document.title,
    `${currentUrl.pathname}${currentUrl.search}${currentUrl.hash}`,
  )
  return true
}

const isPlainLeftClick = (event: ReactMouseEvent<HTMLAnchorElement>): boolean =>
  event.button === 0 &&
  !event.defaultPrevented &&
  !event.metaKey &&
  !event.ctrlKey &&
  !event.altKey &&
  !event.shiftKey

const formatShadowUpdateTime = (updatedAtMs: number | null): string =>
  updatedAtMs === null
    ? '--:--:--'
    : new Date(updatedAtMs).toLocaleTimeString([], {
        hour: '2-digit',
        minute: '2-digit',
        second: '2-digit',
      })

const sleep = (ms: number): Promise<void> => new Promise((resolve) => setTimeout(resolve, ms))

const getCatalogDeviceLabel = (device: DeviceCatalogEntry | null | undefined): string =>
  device?.name?.trim() ? device.name.trim() : 'Unnamed device'

const createPendingCatalogItems = <CatalogEntry extends { thingName: string }>(
  entries: readonly CatalogEntry[],
): Array<CatalogEntry & CatalogSparkplugFields> =>
  entries.map((entry) => ({
    ...entry,
    sparkplugShadow: null,
    sparkplugShadowStatus: 'loading',
    sparkplugShadowError: '',
  }))

function App({ initialAuthError = '' }: AppProps) {
  const [route, setRoute] = useState<AppRoute>(getInitialRoute)
  const [status, setStatus] = useState<SessionStatus>('loading')
  const [authUser, setAuthUser] = useState<AuthUser | null>(null)
  const [shadowSnapshot, setShadowSnapshot] = useState<ShadowSnapshotView | null>(null)
  const [robotState, setRobotState] = useState<RobotState | null>(null)
  const [mcpTransport, setMcpTransport] = useState<McpTransportKind | null>(null)
  const [isLoadingShadow, setIsLoadingShadow] = useState(false)
  const [isUpdatingShadow, setIsUpdatingShadow] = useState(false)
  const [isDebugEnabled, setIsDebugEnabled] = useState(false)
  const [agentShadowView, setAgentShadowView] = useState<AgentShadowView | null>(null)
  const [isTakingMcpControl, setIsTakingMcpControl] = useState(false)
  const [isTownPanelOpen, setIsTownPanelOpen] = useState(false)
  const [isRigPanelOpen, setIsRigPanelOpen] = useState(false)
  const [isBotPanelOpen, setIsBotPanelOpen] = useState(false)
  const [isBoardVideoExpanded, setIsBoardVideoExpanded] = useState(false)
  const [blockingError, setBlockingError] = useState<string>(initialAuthError)
  const [notifications, setNotifications] = useState<AppNotification[]>([])
  const [notificationLog, setNotificationLog] = useState<AppNotificationLogEntry[]>(() => {
    if (typeof window === 'undefined') {
      return []
    }
    return deserializeNotificationLog(
      window.sessionStorage.getItem(notificationLogSessionStorageKey),
    )
  })
  const [shadowConnectionState, setShadowConnectionState] =
    useState<ShadowConnectionState>('idle')
  const [routeHeaderState, setRouteHeaderState] =
    useState<RouteHeaderState>(emptyRouteHeaderState)
  const [rigCatalog, setRigCatalog] = useState<RigCatalogState>(emptyRigCatalogState)
  const [deviceCatalog, setDeviceCatalog] = useState<DeviceCatalogState>(emptyDeviceCatalogState)
  const [shadowTargetState, setShadowTargetState] = useState<ShadowTargetState>(emptyShadowTargetState)
  const [shadowBootstrapError, setShadowBootstrapError] = useState('')
  const [pendingTargetRedcon, setPendingTargetRedcon] = useState<1 | 2 | 3 | 4 | null>(null)
  const shadowSessionRef = useRef<ShadowSession | null>(null)
  const redconCommandSequenceRef = useRef(0)
  const nextNotificationIdRef = useRef(0)
  const nextNotificationLogIdRef = useRef(0)
  const lastBoardVideoErrorRef = useRef<string | null>(null)
  const hasObservedBoardVideoLastErrorRef = useRef(false)
  const hasReceivedShadowSnapshotRef = useRef(false)

  const hasConfigErrors = appConfig.errors.length > 0
  const configuredTownThingName = appConfig.townThingName
  const configuredTownLabel = appConfig.sparkplugGroupId || configuredTownThingName
  const configuredTownPath = buildTownPath(configuredTownThingName)
  const mcpActor = useMemo(() => buildMcpActor(authUser), [authUser])
  const currentRouteTown = useMemo(() => describeRouteTown(route), [route])
  const currentNotificationObjectId = useMemo(() => {
    if (route.kind === 'town') {
      return route.town
    }
    if (route.kind === 'rig') {
      return route.rig
    }
    if (route.kind === 'device' || route.kind === 'device_video') {
      return route.device
    }
    return null
  }, [route])
  const hasUnsupportedTown =
    currentRouteTown !== null && currentRouteTown !== configuredTownThingName
  const currentRouteThingName =
    route.kind === 'town'
      ? route.town
      : route.kind === 'rig'
        ? route.rig
        : route.kind === 'device' || route.kind === 'device_video'
          ? route.device
          : null
  const routeHeaderKind = route.kind === 'device_video' ? 'device' : route.kind
  const selectedDeviceRoute = useMemo<DeviceRoute | null>(() => {
    if (!hasUnsupportedTown && (route.kind === 'device' || route.kind === 'device_video')) {
      return route
    }
    return null
  }, [hasUnsupportedTown, route])
  const isRouteHeaderReadyForCurrentThing =
    routeHeaderState.status === 'ready' &&
    routeHeaderState.metadata?.thingName === currentRouteThingName
  const isRouteHeaderPendingForCurrentThing =
    currentRouteThingName !== null &&
    routeHeaderState.status !== 'error' &&
    !isRouteHeaderReadyForCurrentThing
  const routeHeaderMetadata = isRouteHeaderReadyForCurrentThing
    ? routeHeaderState.metadata
    : null
  const routeSparkplugShadow = isRouteHeaderReadyForCurrentThing
    ? routeHeaderState.sparkplugShadow
    : null
  const routeHeaderShadowWarning = isRouteHeaderReadyForCurrentThing
    ? routeHeaderState.shadowWarning
    : ''
  const currentThingTypeName = routeHeaderMetadata?.thingTypeName ?? null
  const currentThingKind = routeHeaderMetadata?.kind ?? null
  const currentTownCatalogName =
    route.kind === 'town'
      ? routeHeaderMetadata?.name ?? null
      : route.kind === 'rig' || route.kind === 'device' || route.kind === 'device_video'
        ? routeHeaderMetadata?.townName ?? null
        : null
  const currentRigCatalogThingName = route.kind === 'rig' ? route.rig : null
  const isCloudRigCatalog = route.kind === 'rig' && currentThingTypeName === 'cloud'
  const selectedDeviceEntry = useMemo(() => {
    if (!selectedDeviceRoute || deviceCatalog.status !== 'ready') {
      return null
    }

    return (
      deviceCatalog.devices.find((device) => device.thingName === selectedDeviceRoute.device) ?? null
    )
  }, [deviceCatalog.devices, deviceCatalog.status, selectedDeviceRoute])
  const selectedDeviceLabel = useMemo(() => {
    if (route.kind === 'device' || route.kind === 'device_video') {
      return routeHeaderMetadata?.name?.trim() || null
    }
    if (!selectedDeviceRoute) {
      return null
    }
    return selectedDeviceEntry ? getCatalogDeviceLabel(selectedDeviceEntry) : 'Device'
  }, [route.kind, routeHeaderMetadata?.name, selectedDeviceEntry, selectedDeviceRoute])
  const navigationTownLabel =
    route.kind === 'town'
      ? routeHeaderMetadata?.name ?? route.town
      : route.kind === 'rig'
        ? routeHeaderMetadata?.townName ?? route.town
        : route.kind === 'device' || route.kind === 'device_video'
          ? routeHeaderMetadata?.townName ?? route.town
          : null
  const navigationRigLabel =
    route.kind === 'rig'
      ? routeHeaderMetadata?.name ?? route.rig
      : route.kind === 'device' || route.kind === 'device_video'
        ? routeHeaderMetadata?.rigName ?? route.rig
        : null
  const currentShadowSnapshot = shadowSnapshot?.thingName === currentRouteThingName ? shadowSnapshot : null
  const lastShadowUpdateAtMs = currentShadowSnapshot?.updatedAtMs ?? null
  const hasShadowBootstrapFailure = shadowBootstrapError !== '' && lastShadowUpdateAtMs === null
  const displayShadowDocument = currentShadowSnapshot ? currentShadowSnapshot.document : routeSparkplugShadow
  const deviceAdapter = useMemo(
    () => getDeviceWebAdapter(currentThingTypeName),
    [currentThingTypeName],
  )
  const sessionAdapter = deviceAdapter && 'View' in deviceAdapter ? deviceAdapter : null
  const currentDeviceAdapter = deviceAdapter && 'renderDetail' in deviceAdapter ? deviceAdapter : null
  const isDeviceThingType = currentThingKind === 'deviceType'
  const mavlinkTarget = useMemo(
    () => extractCyberbrickMavlinkReportedState(displayShadowDocument).target,
    [displayShadowDocument],
  )
  const mavlinkChannelName =
    currentDeviceAdapter?.buildMavlinkChannelName && selectedDeviceRoute
      ? currentDeviceAdapter.buildMavlinkChannelName(selectedDeviceRoute.device)
      : ''
  const isMavlinkControlEnabled =
    mavlinkChannelName !== '' &&
    extractSparkplugCapabilityAvailability(displayShadowDocument, 'mavlink') === true
  const deviceDebugDiagnostics = currentDeviceAdapter?.renderDebug?.() ?? null
  const deviceTelemetry = useMemo(
    () => currentDeviceAdapter?.extractTelemetry(displayShadowDocument) ?? null,
    [currentDeviceAdapter, displayShadowDocument],
  )

  const reportedMcuOnline = deviceTelemetry?.reportedMcuOnline ?? null
  const primaryReportedBatteryMv = deviceTelemetry?.reportedBatteryMv ?? null
  const reportedBoardOnline = deviceTelemetry?.reportedBoardOnline ?? null
  const shadowReportedRedcon = useMemo(
    () => extractReportedRedcon(displayShadowDocument),
    [displayShadowDocument],
  )
  const isSparkplugUnavailable = useMemo(
    () => extractIsSparkplugUnavailable(displayShadowDocument),
    [displayShadowDocument],
  )
  const reportedRedcon = shadowReportedRedcon
  const currentThingSparkplugCommandTarget = useMemo(
    () => resolveThingSparkplugRedconCommandTarget(routeHeaderMetadata),
    [routeHeaderMetadata],
  )
  const sessionTarget = sessionAdapter && currentThingSparkplugCommandTarget?.kind === 'device'
    ? currentThingSparkplugCommandTarget : null
  const commandableRedconLevels = useMemo(
    () => routeHeaderMetadata?.redconCommandLevels ?? [],
    [routeHeaderMetadata?.redconCommandLevels],
  )
  const detailRedcon = useMemo(
    () =>
      commandableRedconLevels.length === 0
        ? null
        : Math.min(...commandableRedconLevels),
    [commandableRedconLevels],
  )
  const commandableRedconLevelSet = useMemo(
    () => new Set<RedconCommandLevel>(commandableRedconLevels),
    [commandableRedconLevels],
  )
  const isSparkplugDeviceCommandAvailable =
    currentThingSparkplugCommandTarget !== null &&
    commandableRedconLevels.length > 0 &&
    !isSparkplugUnavailable
  const shouldRenderCatalogPanel = shouldRenderRouteCatalogPanel({
    thingKind: currentThingKind,
    reportedRedcon,
  })

  const isShadowConnected = shadowConnectionState === 'connected'
  const isRedconCommandPending =
    pendingTargetRedcon !== null &&
    !isSparkplugUnavailable &&
    (pendingTargetRedcon === 4 ? reportedRedcon !== 4 : true)
  const isRedconCommandDisabled =
    !isSparkplugDeviceCommandAvailable || isUpdatingShadow || isRedconCommandPending
  const isRedconSleepCommandDisabled =
    !isSparkplugDeviceCommandAvailable || isUpdatingShadow
  const canLoadShadow = !isLoadingShadow && isShadowConnected
  const canUseDriveControl = currentDeviceAdapter?.canUseDriveControl(reportedRedcon) ?? false
  const isDriveControlActive =
    route.kind === 'device' && isBotPanelOpen && canUseDriveControl && isShadowConnected
  const driveControlOwnership = getDriveControlOwnership(robotState)
  const isDriveInputEnabled =
    isDriveControlActive &&
    (driveControlOwnership === 'current-browser' || driveControlOwnership === 'no-owner')
  const cmdVelRepeatIntervalMs = getMcpSteadyMotionHeartbeatIntervalMs(
    robotState?.control.activeTtlMs ?? defaultMcpActiveTtlMs,
  )
  const reportedBoardLeftTrackSpeed = robotState?.motion.leftSpeed ?? null
  const reportedBoardRightTrackSpeed = robotState?.motion.rightSpeed ?? null
  const robotVideoLastError = robotState?.video.lastError ?? null

  const hasDeviceVideoRoute = deviceAdapter !== null && routeHeaderMetadata?.capabilities.includes('video') === true
  const isSelectedDeviceValid =
    selectedDeviceRoute !== null &&
    routeHeaderMetadata !== null &&
    isDeviceThingType &&
    routeHeaderMetadata.townId !== null &&
    routeHeaderMetadata.rigId !== null &&
    (route.kind !== 'device_video' || hasDeviceVideoRoute)
  const activeShadowTarget = shadowTargetState.status === 'ready' ? shadowTargetState.target : null
  const hasAgentCapability = routeHeaderMetadata?.capabilities.includes('agent') ?? false

  useEffect(() => {
    const handlePopstate = (): void => {
      setRoute(parseAppRoute(window.location.pathname))
    }

    window.addEventListener('popstate', handlePopstate)
    return () => {
      window.removeEventListener('popstate', handlePopstate)
    }
  }, [])

  useEffect(() => {
    window.sessionStorage.setItem(
      notificationLogSessionStorageKey,
      serializeNotificationLog(notificationLog),
    )
  }, [notificationLog])

  const navigateToPath = useCallback((path: string, replace = false): void => {
    const normalizedUrl = new URL(path, window.location.origin)
    const nextPath = `${normalizedUrl.pathname}${normalizedUrl.search}${normalizedUrl.hash}`
    const nextRoute = parseAppRoute(normalizedUrl.pathname)

    if (replace) {
      window.history.replaceState({}, document.title, nextPath)
    } else {
      window.history.pushState({}, document.title, nextPath)
    }
    setRoute(nextRoute)
  }, [])

  const handleRouteLinkClick = useCallback(
    (event: ReactMouseEvent<HTMLAnchorElement>, path: string): void => {
      if (!isPlainLeftClick(event)) {
        return
      }

      event.preventDefault()
      navigateToPath(path)
    },
    [navigateToPath],
  )

  const enqueueNotification = useCallback((notification: AppNotificationInput): void => {
    const nowMs = Date.now()
    nextNotificationIdRef.current += 1
    const nextNotificationId = `runtime-notification-${nextNotificationIdRef.current}`
    setNotifications((currentNotifications) =>
      enqueueAppNotification(currentNotifications, notification, nowMs, nextNotificationId),
    )
    nextNotificationLogIdRef.current += 1
    const nextNotificationLogId = `runtime-log-${nowMs}-${nextNotificationLogIdRef.current}`
    setNotificationLog((currentNotificationLog) =>
      appendNotificationLogEntry(currentNotificationLog, notification, nowMs, nextNotificationLogId),
    )
  }, [])

  const appendSessionLogEntry = useCallback((notification: AppNotificationInput): void => {
    const nowMs = Date.now()
    nextNotificationLogIdRef.current += 1
    const nextNotificationLogId = `runtime-log-${nowMs}-${nextNotificationLogIdRef.current}`
    setNotificationLog((currentNotificationLog) =>
      appendNotificationLogEntry(currentNotificationLog, notification, nowMs, nextNotificationLogId),
    )
  }, [])

  // Keep this observer outside the route's conditional content: a failed
  // metadata refresh can itself unmount the device panels and their logs.
  const routeLogRef = useRef<{ thingName: string; tracker: SessionEventTracker } | null>(null)
  useEffect(() => {
    if (status !== 'signed_in' || !currentRouteThingName) {
      routeLogRef.current = null
      return
    }
    if (routeLogRef.current?.thingName !== currentRouteThingName)
      routeLogRef.current = { thingName: currentRouteThingName, tracker: new SessionEventTracker(currentRouteThingName, appendSessionLogEntry) }
    const tracker = routeLogRef.current.tracker
    const routeState = isRouteHeaderReadyForCurrentThing ? 'ready' : routeHeaderState.status === 'error' ? 'unavailable' : 'loading'
    tracker.transition('route-information', routeState, routeState === 'ready' ? 'Thing information available' :
      routeState === 'unavailable' ? 'Thing information unavailable' : 'Thing information loading')
    const projection = routeHeaderShadowWarning ? 'unavailable' : routeSparkplugShadow ? 'available' : 'loading'
    tracker.transition('route-sparkplug', projection, projection === 'available' ? 'Sparkplug state available' :
      projection === 'unavailable' ? 'Sparkplug state unavailable' : 'Sparkplug state loading')
    const catalog = route.kind === 'rig' ? deviceCatalog.status : route.kind === 'town' ? rigCatalog.status : null
    if (catalog) {
      const state = catalog === 'ready' ? 'ready' : catalog === 'error' || catalog === 'not_found' ? 'unavailable' : 'loading'
      tracker.transition('catalog', state, state === 'ready' ? 'Inventory available' :
        state === 'unavailable' ? 'Inventory unavailable' : 'Inventory loading')
    }
  }, [status, currentRouteThingName, appendSessionLogEntry, isRouteHeaderReadyForCurrentThing,
    routeHeaderState.status, routeHeaderShadowWarning, routeSparkplugShadow, route.kind, deviceCatalog.status, rigCatalog.status])

  const catalogLogRef = useRef<{ scope: string; things: string[] } | null>(null)
  useEffect(() => {
    const scope = status === 'signed_in' && currentRouteThingName && (route.kind === 'rig' || route.kind === 'town')
      ? `${route.kind}:${currentRouteThingName}` : null
    if (!scope) { catalogLogRef.current = null; return }
    const things = route.kind === 'rig' && deviceCatalog.status === 'ready' ? deviceCatalog.devices.map((item) => item.thingName)
      : route.kind === 'town' && rigCatalog.status === 'ready' ? rigCatalog.rigs.map((item) => item.thingName) : null
    if (!things) return
    if (catalogLogRef.current?.scope === scope) {
      for (const entry of inventoryTransitions(catalogLogRef.current.things, things)) appendSessionLogEntry(entry)
    }
    catalogLogRef.current = { scope, things }
  }, [status, currentRouteThingName, route.kind, deviceCatalog, rigCatalog, appendSessionLogEntry])

  const dismissNotification = useCallback((notificationId: string): void => {
    setNotifications((currentNotifications) =>
      dismissAppNotification(currentNotifications, notificationId),
    )
  }, [])

  const enqueueRuntimeError = useCallback((message: string, source: string): void => {
    const normalizedMessage = normalizeRuntimeMessage(message)
    if (!normalizedMessage) {
      return
    }
    enqueueNotification({
      tone: 'error',
      message: normalizedMessage,
      dedupeKey: `${source}:${normalizedMessage}`,
      objectId: currentNotificationObjectId,
    })
  }, [currentNotificationObjectId, enqueueNotification])

  const appendActiveControlLossLog = useCallback(
    (event: ActiveControlLossEvent, objectId: string): void => {
      appendSessionLogEntry({
        tone: 'error',
        message: event.message,
        dedupeKey: `mcp-active-control-lost:${event.reason}:${event.previousOwnerSessionId}:${event.previousEpoch}:${event.nextOwnerSessionId ?? 'none'}:${event.nextEpoch ?? 'none'}`,
        objectId,
      })
    },
    [appendSessionLogEntry],
  )

  const resolveSessionTokens = useCallback(async () => {
    const refreshedTokens = await refreshTokensIfNeeded()
    if (!refreshedTokens) {
      clearAuthState()
      setAuthUser(null)
      setStatus('signed_out')
      setBlockingError('Session expired. Sign in again.')
      throw new Error('Session expired. Sign in again.')
    }

    setAuthUser(getAuthUser(refreshedTokens))
    return refreshedTokens
  }, [])
  const resolveSessionIdToken = useCallback(async () => (await resolveSessionTokens()).idToken, [resolveSessionTokens])
  const agentShadowThing = hasAgentCapability && isSelectedDeviceValid
    ? currentRouteThingName : null
  const currentAgentShadow = agentShadowView?.thingName === agentShadowThing ? agentShadowView : null

  useEffect(() => {
    const thingName = agentShadowThing
    if (!thingName) {
      return
    }
    let cancelled = false
    let running = false
    setAgentShadowView({ thingName, status: 'loading', json: '', error: '' })
    const refresh = async (): Promise<void> => {
      if (running) return
      running = true
      try {
        const shadow = await getThingNamedShadow(resolveSessionIdToken, thingName, 'agent')
        if (!cancelled) {
          setAgentShadowView({
            thingName,
            status: 'ready',
            json: JSON.stringify(shadow, null, 2),
            error: '',
            shadow,
            readAtMs: Date.now(),
          })
        }
      } catch (error) {
        if (!cancelled) {
          setAgentShadowView({
            thingName,
            status: isResourceNotFoundError(error) ? 'missing' : 'error',
            json: '',
            error: formatThingShadowReadError(error, thingName, 'agent'),
          })
        }
      } finally {
        running = false
      }
    }
    void refresh()
    const intervalId = window.setInterval(() => { void refresh() }, agentShadowPollIntervalMs)
    return () => {
      cancelled = true
      window.clearInterval(intervalId)
    }
  }, [agentShadowThing, resolveSessionIdToken])

  const refreshRouteSparkplugShadow = useCallback(
    async (thingName: string): Promise<unknown | null> => {
      try {
        const nextShadow = await getThingNamedShadow(resolveSessionIdToken, thingName, 'sparkplug')
        setRouteHeaderState((currentState) => {
          if (
            currentState.status !== 'ready' ||
            currentState.metadata?.thingName !== thingName
          ) {
            return currentState
          }
          return {
            ...currentState,
            sparkplugShadow: nextShadow,
            shadowWarning: '',
          }
        })
        return nextShadow
      } catch (caughtError) {
        const nextWarning = formatThingShadowReadError(caughtError, thingName, 'sparkplug')
        setRouteHeaderState((currentState) => {
          if (
            currentState.status !== 'ready' ||
            currentState.metadata?.thingName !== thingName
          ) {
            return currentState
          }
          return {
            ...currentState,
            shadowWarning: nextWarning,
          }
        })
        return null
      }
    },
    [resolveSessionIdToken],
  )

  const waitForRouteSparkplugRedcon = useCallback(
    async (
      thingName: string,
      targetRedcon: 1 | 2 | 3 | 4,
      commandSequence: number,
      commandMessageType: 'DCMD' | 'NCMD',
    ): Promise<void> => {
      const deadlineMs = Date.now() + routeSparkplugRedconCommandTimeoutMs
      while (true) {
        if (redconCommandSequenceRef.current !== commandSequence) {
          return
        }

        const nextShadow = await refreshRouteSparkplugShadow(thingName)
        if (extractIsSparkplugUnavailable(nextShadow)) {
          if (targetRedcon === 4 && redconCommandSequenceRef.current === commandSequence) {
            setPendingTargetRedcon(null)
            return
          }
        }
        const commandStatus = extractSparkplugRedconCommandStatus(nextShadow)
        if (
          commandStatus?.status === 'failed' &&
          commandStatus.seq === commandSequence &&
          commandStatus.targetRedcon === targetRedcon
        ) {
          if (redconCommandSequenceRef.current === commandSequence) {
            setPendingTargetRedcon(null)
            enqueueRuntimeError(
              `Sparkplug ${commandMessageType}.redcon -> ${targetRedcon} failed: ${
                commandStatus.message ?? 'command failed'
              }`,
              'sparkplug-redcon-convergence',
            )
          }
          return
        }
        if (
          hasReachedTargetRedcon({
            targetRedcon,
            reportedRedcon: extractReportedRedcon(nextShadow),
          })
        ) {
          if (redconCommandSequenceRef.current === commandSequence) {
            setPendingTargetRedcon(null)
          }
          return
        }

        if (Date.now() >= deadlineMs) {
          if (redconCommandSequenceRef.current === commandSequence) {
            setPendingTargetRedcon(null)
            enqueueRuntimeError(
              `Sparkplug ${commandMessageType}.redcon -> ${targetRedcon} did not converge within ${
                routeSparkplugRedconCommandTimeoutMs / 1000
              }s`,
              'sparkplug-redcon-convergence',
            )
          }
          return
        }

        await sleep(1_000)
      }
    },
    [enqueueRuntimeError, refreshRouteSparkplugShadow],
  )

  useEffect(() => {
    if (hasConfigErrors) {
      setStatus('signed_out')
      return
    }

    const hydrateSession = async () => {
      const shouldBeginRequestedSignIn = consumeSignInRequest()

      if (!initialAuthError) {
        setBlockingError('')
      }

      try {
        const restoredTokens = await refreshTokensIfNeeded()
        if (!restoredTokens) {
          if (shouldBeginRequestedSignIn) {
            setStatus('authenticating')
            await beginSignIn()
            return
          }

          setStatus('signed_out')
          return
        }

        setAuthUser(getAuthUser(restoredTokens))
        setBlockingError('')
        setStatus('signed_in')
      } catch (caughtError) {
        clearAuthState()
        setStatus('signed_out')
        setBlockingError(caughtError instanceof Error ? caughtError.message : 'Authentication failed')
      }
    }

    void hydrateSession()
  }, [hasConfigErrors, initialAuthError])

  useEffect(() => {
    if (status === 'signed_in') {
      return
    }
    setRobotState(null)
    lastBoardVideoErrorRef.current = null
    hasObservedBoardVideoLastErrorRef.current = false
    setNotifications([])
  }, [status])

  useEffect(() => {
    if (notifications.length === 0) {
      return
    }

    const nextExpirationAtMs = Math.min(
      ...notifications.map((notification) => notification.expiresAtMs),
    )
    const timeoutDelayMs = Math.max(0, nextExpirationAtMs - Date.now())
    const timeoutId = window.setTimeout(() => {
      setNotifications((currentNotifications) =>
        expireAppNotifications(currentNotifications, Date.now()),
      )
    }, timeoutDelayMs)

    return () => {
      window.clearTimeout(timeoutId)
    }
  }, [notifications])

  useEffect(() => {
    if (
      shouldClearPendingTargetRedcon({
        pendingTargetRedcon,
        reportedRedcon,
        isSparkplugDeviceUnavailable: isSparkplugUnavailable,
      })
    ) {
      setPendingTargetRedcon(null)
    }
  }, [isSparkplugUnavailable, pendingTargetRedcon, reportedRedcon])

  useEffect(() => {
    if (status !== 'signed_in') {
      return
    }
    if (route.kind !== 'root') {
      return
    }

    navigateToPath(configuredTownPath, true)
  }, [configuredTownPath, navigateToPath, route.kind, status])

  useEffect(() => {
    if (
      status !== 'signed_in' ||
      !currentRouteThingName ||
      hasUnsupportedTown
    ) {
      setRouteHeaderState(emptyRouteHeaderState())
      return
    }

    let cancelled = false
    setRouteHeaderState({
      status: 'loading',
      metadata: null,
      sparkplugShadow: null,
      shadowWarning: '',
      error: '',
    })

    const loadRouteHeader = async (): Promise<void> => {
      try {
        const metadata = await describeThingMetadata(resolveSessionIdToken, currentRouteThingName)
        if (cancelled) {
          return
        }
        if (routeHeaderKind === 'town' && metadata.kind !== 'townType') {
          throw new Error(`Thing '${currentRouteThingName}' is not a town.`)
        }
        if (routeHeaderKind === 'rig' && metadata.kind !== 'rigType') {
          throw new Error(`Thing '${currentRouteThingName}' is not a rig.`)
        }
        if (
          routeHeaderKind === 'device' &&
          metadata.kind !== 'deviceType'
        ) {
          throw new Error(`Thing '${currentRouteThingName}' is not a device.`)
        }

        let sparkplugShadow: unknown | null = null
        let shadowWarning = ''
        try {
          sparkplugShadow = await getThingNamedShadow(
            resolveSessionIdToken,
            currentRouteThingName,
            'sparkplug',
          )
        } catch (caughtShadowError) {
          shadowWarning = formatThingShadowReadError(
            caughtShadowError,
            currentRouteThingName,
            'sparkplug',
          )
        }
        if (cancelled) {
          return
        }

        setRouteHeaderState({
          status: 'ready',
          metadata,
          sparkplugShadow,
          shadowWarning,
          error: '',
        })
      } catch (caughtError) {
        if (cancelled) {
          return
        }
        setRouteHeaderState({
          status: 'error',
          metadata: null,
          sparkplugShadow: null,
          shadowWarning: '',
          error:
            caughtError instanceof Error
              ? caughtError.message
              : 'Unable to resolve route header state',
        })
      }
    }

    void loadRouteHeader()

    return () => {
      cancelled = true
    }
  }, [
    currentRouteThingName,
    hasUnsupportedTown,
    resolveSessionIdToken,
    routeHeaderKind,
    status,
  ])

  useEffect(() => {
    if (
      status !== 'signed_in' ||
      route.kind !== 'town' ||
      hasUnsupportedTown
    ) {
      setRigCatalog(emptyRigCatalogState())
      return
    }
    if (routeHeaderState.status === 'error') {
      setRigCatalog({
        status: 'error',
        rigs: [],
        error: routeHeaderState.error,
      })
      return
    }
    if (routeHeaderState.status !== 'ready' || !currentTownCatalogName) {
      setRigCatalog({
        status: 'loading',
        rigs: [],
        error: '',
      })
      return
    }

    let cancelled = false
    let rigSparkplugRefreshInFlight = false
    let rigSparkplugRefreshInterval: number | null = null
    setRigCatalog({
      status: 'loading',
      rigs: [],
      error: '',
    })

    const readRigSparkplugStatus = async (rig: RigCatalogEntry): Promise<RigCatalogItem> => {
      try {
        const sparkplugShadow = await getThingNamedShadow(
          resolveSessionIdToken,
          rig.thingName,
          'sparkplug',
        )
        return {
          ...rig,
          sparkplugShadow,
          sparkplugShadowStatus: 'ready',
          sparkplugShadowError: '',
        }
      } catch (caughtError) {
        return {
          ...rig,
          sparkplugShadow: null,
          sparkplugShadowStatus: 'error',
          sparkplugShadowError: formatThingShadowReadError(
            caughtError,
            rig.thingName,
            'sparkplug',
          ),
        }
      }
    }

    const refreshRigSparkplugStatus = async (
      rigsToRefresh: readonly RigCatalogEntry[],
    ): Promise<void> => {
      if (rigSparkplugRefreshInFlight) {
        return
      }
      rigSparkplugRefreshInFlight = true
      try {
        const refreshedRigs = await Promise.all(
          rigsToRefresh.map((rig) => readRigSparkplugStatus(rig)),
        )
        if (cancelled) {
          return
        }
        const refreshedRigByThingName = new Map(
          refreshedRigs.map((rig) => [rig.thingName, rig]),
        )
        setRigCatalog((currentCatalog) => {
          if (currentCatalog.status !== 'ready') {
            return currentCatalog
          }
          return {
            ...currentCatalog,
            rigs: currentCatalog.rigs.map(
              (rig) => refreshedRigByThingName.get(rig.thingName) ?? rig,
            ),
          }
        })
      } finally {
        rigSparkplugRefreshInFlight = false
      }
    }

    const loadRigCatalog = async (): Promise<void> => {
      try {
        const rigs = await listTownRigs(resolveSessionIdToken, currentTownCatalogName)
        if (cancelled) {
          return
        }

        setRigCatalog({
          status: 'ready',
          rigs: createPendingCatalogItems(rigs),
          error: '',
        })
        if (rigs.length > 0) {
          void refreshRigSparkplugStatus(rigs)
          rigSparkplugRefreshInterval = window.setInterval(() => {
            void refreshRigSparkplugStatus(rigs)
          }, catalogSparkplugPollIntervalMs)
        }
      } catch (caughtError) {
        if (cancelled) {
          return
        }
        setRigCatalog({
          status: 'error',
          rigs: [],
          error:
            caughtError instanceof Error ? caughtError.message : 'Unable to list rigs',
        })
      }
    }

    void loadRigCatalog()

    return () => {
      cancelled = true
      if (rigSparkplugRefreshInterval !== null) {
        window.clearInterval(rigSparkplugRefreshInterval)
      }
    }
  }, [
    hasUnsupportedTown,
    currentTownCatalogName,
    resolveSessionIdToken,
    route.kind,
    routeHeaderState.error,
    routeHeaderState.status,
    status,
  ])

  useEffect(() => {
    if (
      status !== 'signed_in' ||
      route.kind !== 'rig' ||
      !currentRigCatalogThingName ||
      hasUnsupportedTown
    ) {
      setDeviceCatalog(emptyDeviceCatalogState())
      return
    }
    if (routeHeaderState.status === 'error') {
      setDeviceCatalog({
        status: 'error',
        devices: [],
        error: routeHeaderState.error,
      })
      return
    }

    let cancelled = false
    let deviceSparkplugRefreshInFlight = false
    let deviceSparkplugRefreshInterval: number | null = null
    let catalogDevices: DeviceCatalogEntry[] = []
    let catalogLoadedAtMs = 0
    setDeviceCatalog({
      status: 'loading',
      devices: [],
      error: '',
    })

    const readDeviceSparkplugStatus = async (
      device: DeviceCatalogEntry,
    ): Promise<DeviceCatalogItem> => {
      const read = (name: ShadowName) => getThingNamedShadow(resolveSessionIdToken, device.thingName, name)
      const adapter = getDeviceWebAdapter(device.thingTypeName)
      const adapterShadows = adapter && 'View' in adapter ? adapter.catalogShadows : []
      const names = device.capabilities.filter((name) => name === 'agent' || adapterShadows.includes(name))
      const [sparkplug, ...shadows] = await Promise.allSettled([read('sparkplug'), ...names.map(read)])
      const deviceShadows = Object.fromEntries(names.map((name, index) => [
        name, shadows[index].status === 'fulfilled' ? shadows[index].value : undefined,
      ]))
      if (sparkplug.status === 'fulfilled') {
        return {
          ...device,
          deviceShadows,
          sparkplugShadow: sparkplug.value,
          sparkplugShadowStatus: 'ready',
          sparkplugShadowError: '',
        }
      }
      return {
        ...device,
        deviceShadows,
        sparkplugShadow: null,
        sparkplugShadowStatus: 'error',
        sparkplugShadowError: formatThingShadowReadError(sparkplug.reason, device.thingName, 'sparkplug'),
      }
    }

    const refreshDeviceSparkplugStatus = async (): Promise<void> => {
      if (deviceSparkplugRefreshInFlight) {
        return
      }
      deviceSparkplugRefreshInFlight = true
      try {
        if (isCloudRigCatalog && Date.now() - catalogLoadedAtMs >= cloudRigInventoryPollIntervalMs) {
          catalogLoadedAtMs = Date.now()
          try {
            catalogDevices = await listRigDevices(resolveSessionIdToken, currentRigCatalogThingName)
          } catch {
            // Retain the last inventory while Fleet Indexing is unavailable.
          }
        }
        const refreshedDevices = await Promise.all(
          catalogDevices.map((device) => readDeviceSparkplugStatus(device)),
        )
        if (cancelled) {
          return
        }
        setDeviceCatalog((currentCatalog) => {
          if (currentCatalog.status !== 'ready') {
            return currentCatalog
          }
          return {
            ...currentCatalog,
            devices: refreshedDevices,
          }
        })
      } finally {
        deviceSparkplugRefreshInFlight = false
      }
    }

    const loadDeviceCatalog = async (): Promise<void> => {
      try {
        const devices = await listRigDevices(resolveSessionIdToken, currentRigCatalogThingName)
        if (cancelled) {
          return
        }
        catalogDevices = devices
        catalogLoadedAtMs = Date.now()

        setDeviceCatalog({
          status: 'ready',
          devices: createPendingCatalogItems(devices),
          error: '',
        })
        if (devices.length > 0 || isCloudRigCatalog) {
          void refreshDeviceSparkplugStatus()
          deviceSparkplugRefreshInterval = window.setInterval(() => {
            void refreshDeviceSparkplugStatus()
          }, catalogSparkplugPollIntervalMs)
        }
      } catch (caughtError) {
        if (cancelled) {
          return
        }

        if (isResourceNotFoundError(caughtError)) {
          setDeviceCatalog({
            status: 'not_found',
            devices: [],
            error: `Rig '${navigationRigLabel ?? currentRigCatalogThingName}' was not found.`,
          })
          return
        }

        setDeviceCatalog({
          status: 'error',
          devices: [],
          error:
            caughtError instanceof Error ? caughtError.message : 'Unable to list devices',
        })
      }
    }

    void loadDeviceCatalog()

    return () => {
      cancelled = true
      if (deviceSparkplugRefreshInterval !== null) {
        window.clearInterval(deviceSparkplugRefreshInterval)
      }
    }
  }, [
    hasUnsupportedTown,
    currentRigCatalogThingName,
    isCloudRigCatalog,
    navigationRigLabel,
    resolveSessionIdToken,
    route.kind,
    routeHeaderState.error,
    routeHeaderState.status,
    status,
  ])

  useEffect(() => {
    if (
      status !== 'signed_in' ||
      hasUnsupportedTown ||
      !currentRouteThingName ||
      routeHeaderState.status !== 'ready'
    ) {
      return
    }
    if (route.kind !== 'town' && route.kind !== 'rig') {
      return
    }

    let cancelled = false
    const intervalId = window.setInterval(() => {
      if (!cancelled) {
        void refreshRouteSparkplugShadow(currentRouteThingName)
      }
    }, routeSparkplugPollIntervalMs)

    return () => {
      cancelled = true
      window.clearInterval(intervalId)
    }
  }, [
    currentRouteThingName,
    hasUnsupportedTown,
    refreshRouteSparkplugShadow,
    route.kind,
    routeHeaderState.status,
    status,
  ])

  useEffect(() => {
    if (status !== 'signed_in' || hasUnsupportedTown) {
      setShadowTargetState(emptyShadowTargetState())
      return
    }

    if (
      route.kind === 'root' ||
      route.kind === 'not_found' ||
      route.kind === 'town' ||
      route.kind === 'rig'
    ) {
      setShadowTargetState(emptyShadowTargetState())
      return
    }
    if (routeHeaderState.status === 'error') {
      setShadowTargetState({
        status: 'error',
        target: null,
        error: routeHeaderState.error,
      })
      return
    }
    if (routeHeaderState.status !== 'ready' || !routeHeaderMetadata) {
      setShadowTargetState({
        status: 'loading',
        target: null,
        error: '',
      })
      return
    }
    if (
      !selectedDeviceRoute ||
      !isSelectedDeviceValid ||
      !routeHeaderMetadata.townId ||
      !routeHeaderMetadata.rigId
    ) {
      setShadowTargetState(emptyShadowTargetState())
      return
    }

    setShadowTargetState({
      status: 'ready',
      target: {
        routeKind: route.kind,
        thingName: selectedDeviceRoute.device,
        capabilities: routeHeaderMetadata.capabilities,
        sparkplugGroupId: routeHeaderMetadata.townId,
        sparkplugEdgeNodeId: routeHeaderMetadata.rigId,
      },
      error: '',
    })
  }, [
    hasUnsupportedTown,
    isSelectedDeviceValid,
    route,
    routeHeaderMetadata,
    routeHeaderState.error,
    routeHeaderState.status,
    selectedDeviceRoute,
    status,
  ])

  useEffect(() => {
    const nextRouteDetailPanelOpenState = getRouteDetailPanelOpenState(route)
    setIsTownPanelOpen(nextRouteDetailPanelOpenState.isTownPanelOpen)
    setIsRigPanelOpen(nextRouteDetailPanelOpenState.isRigPanelOpen)
  }, [route])

  useEffect(() => {
    if (!activeShadowTarget) {
      redconCommandSequenceRef.current += 1
      shadowSessionRef.current?.close()
      shadowSessionRef.current = null
      hasReceivedShadowSnapshotRef.current = false
      setShadowBootstrapError('')
      setShadowConnectionState('idle')
      setIsLoadingShadow(false)
      setIsUpdatingShadow(false)
      setShadowSnapshot(null)
      setPendingTargetRedcon(null)
      setRobotState(null)
      setIsBotPanelOpen(false)
      setIsBoardVideoExpanded(false)
      setIsTakingMcpControl(false)
      lastBoardVideoErrorRef.current = null
      hasObservedBoardVideoLastErrorRef.current = false
      return
    }

    let cancelled = false
    let shadowSession: ShadowSession | null = null
    redconCommandSequenceRef.current += 1
    hasReceivedShadowSnapshotRef.current = false
    setShadowSnapshot(null)
    setShadowBootstrapError('')
    setPendingTargetRedcon(null)
    setRobotState(null)
    setMcpTransport(null)
    setIsTakingMcpControl(false)
    setIsLoadingShadow(true)
    setIsUpdatingShadow(false)
    setIsBotPanelOpen(false)
    setIsBoardVideoExpanded(false)
    setShadowConnectionState('connecting')
    lastBoardVideoErrorRef.current = null
    hasObservedBoardVideoLastErrorRef.current = false

    const startShadowSession = async (): Promise<void> => {
      try {
        const { createShadowSession } = await loadShadowApiModule()
        if (cancelled) {
          return
        }

        shadowSession = createShadowSession({
          thingName: activeShadowTarget.thingName,
          awsRegion: appConfig.awsRegion,
          sparkplugGroupId: activeShadowTarget.sparkplugGroupId,
          sparkplugEdgeNodeId: activeShadowTarget.sparkplugEdgeNodeId,
          capabilities: activeShadowTarget.capabilities,
          mcpActor,
          resolveIdToken: resolveSessionIdToken,
          onShadowDocument: (shadow) => {
            if (cancelled) {
              return
            }
            hasReceivedShadowSnapshotRef.current = true
            setShadowBootstrapError('')
            setShadowSnapshot({
              thingName: activeShadowTarget.thingName,
              document: shadow,
              updatedAtMs: Date.now(),
            })
            setIsLoadingShadow(false)
          },
          onRobotStateChange: (nextRobotState) => {
            if (!cancelled) {
              setRobotState(nextRobotState)
            }
          },
          onMcpTransportChange: (nextTransport) => {
            if (!cancelled) {
              setMcpTransport(nextTransport)
            }
          },
          onConnectionStateChange: (nextState) => {
            if (!cancelled) {
              setShadowConnectionState(nextState)
            }
          },
          onError: (message) => {
            if (!cancelled) {
              if (!hasReceivedShadowSnapshotRef.current) {
                setShadowBootstrapError(message)
              }
              enqueueRuntimeError(message, 'shadow-session')
            }
          },
          onActiveControlLost: (event) => {
            if (!cancelled) {
              appendActiveControlLossLog(event, activeShadowTarget.thingName)
            }
          },
        })

        if (cancelled) {
          shadowSession.close()
          shadowSession = null
          return
        }

        shadowSessionRef.current = shadowSession
        await shadowSession.start()
      } catch (caughtError) {
        if (cancelled) {
          return
        }
        const message =
          caughtError instanceof Error ? caughtError.message : 'Unable to open Thing Shadow session'
        setIsLoadingShadow(false)
        setShadowConnectionState('error')
        setShadowBootstrapError(message)
        enqueueRuntimeError(message, 'shadow-session')
      }
    }

    void startShadowSession()

    return () => {
      cancelled = true
      if (shadowSessionRef.current === shadowSession) {
        shadowSessionRef.current = null
      }
      shadowSession?.close()
    }
  }, [
    activeShadowTarget,
    appendActiveControlLossLog,
    enqueueRuntimeError,
    mcpActor,
    resolveSessionIdToken,
  ])

  const publishCmdVel = useEffectEvent(async (twist: Twist): Promise<void> => {
    const shadowSession = shadowSessionRef.current
    if (!shadowSession || !shadowSession.isConnected()) {
      return
    }

    try {
      await shadowSession.publishCmdVel(twist)
    } catch (caughtError) {
      if (
        isRecoverableMcpActiveControlError(caughtError) ||
        isRecoverableMcpDriveTransportError(caughtError)
      ) {
        return
      }
      enqueueRuntimeError(
        caughtError instanceof Error ? caughtError.message : 'Unable to publish board cmd_vel',
        'board-cmd-vel',
      )
    }
  })

  const callDeviceMcpTool = useCallback(
    async (name: string, args: Record<string, unknown> = {}): Promise<unknown> => {
      const shadowSession = shadowSessionRef.current
      if (!shadowSession || !isShadowConnected) {
        throw new Error('Shadow connection is not ready')
      }
      return shadowSession.callMcpTool(name, args)
    },
    [isShadowConnected],
  )

  const takeMcpControl = useCallback(async (): Promise<void> => {
    const shadowSession = shadowSessionRef.current
    if (!shadowSession || !shadowSession.isConnected()) {
      return
    }
    setIsTakingMcpControl(true)
    try {
      await shadowSession.takeMcpControl()
    } catch (caughtError) {
      enqueueRuntimeError(
        caughtError instanceof Error ? caughtError.message : 'Unable to take active control',
        'board-take-control',
      )
    } finally {
      setIsTakingMcpControl(false)
    }
  }, [enqueueRuntimeError])

  useEffect(() => {
    const nextBoardVideoLastError = normalizeRuntimeMessage(robotVideoLastError)
    const nextNotificationMessage = getNextBoardVideoLastErrorNotification(
      lastBoardVideoErrorRef.current,
      nextBoardVideoLastError,
      hasObservedBoardVideoLastErrorRef.current,
    )
    lastBoardVideoErrorRef.current = nextBoardVideoLastError
    hasObservedBoardVideoLastErrorRef.current = true
    if (!nextNotificationMessage) {
      return
    }
    enqueueNotification({
      tone: 'error',
      message: nextNotificationMessage,
      dedupeKey: `board-video-mcp:${nextNotificationMessage}`,
      objectId: currentNotificationObjectId,
    })
  }, [currentNotificationObjectId, enqueueNotification, robotVideoLastError])

  useEffect(() => {
    if (route.kind !== 'device' && route.kind !== 'device_video') {
      return
    }
    const nextAutoOpenDeviceDetailPanelState = currentDeviceAdapter?.getAutoOpenState({
      detailRedcon,
      hasActiveSession: activeShadowTarget !== null,
      nextRedcon: reportedRedcon,
      routeKind: route.kind,
    }) ?? null
    if (nextAutoOpenDeviceDetailPanelState) {
      setIsBotPanelOpen(nextAutoOpenDeviceDetailPanelState.isDetailPanelOpen)
      setIsBoardVideoExpanded(nextAutoOpenDeviceDetailPanelState.isBoardVideoExpanded)
    }
  }, [activeShadowTarget, currentDeviceAdapter, detailRedcon, reportedRedcon, route])

  useEffect(() => {
    if (!currentDeviceAdapter?.shouldCloseDetail({ detailRedcon, reportedRedcon })) {
      return
    }
    if (isBotPanelOpen) {
      setIsBotPanelOpen(false)
    }
    if (isBoardVideoExpanded) {
      setIsBoardVideoExpanded(false)
    }
  }, [currentDeviceAdapter, detailRedcon, isBoardVideoExpanded, isBotPanelOpen, reportedRedcon])

  useEffect(() => {
    if (!isShadowConnected && isBoardVideoExpanded) {
      setIsBoardVideoExpanded(false)
    }
  }, [isBoardVideoExpanded, isShadowConnected])

  const requestRobotState = useEffectEvent(async (): Promise<void> => {
    const shadowSession = shadowSessionRef.current
    if (!shadowSession || !shadowSession.isConnected()) {
      return
    }

    try {
      await shadowSession.requestRobotState()
    } catch (caughtError) {
      if (
        shouldSuppressRobotStateTeardownError({
          error: caughtError,
          isDriveControlActive,
          isShadowConnected,
          pendingTargetRedcon,
        })
      ) {
        return
      }
      enqueueRuntimeError(
        caughtError instanceof Error ? caughtError.message : 'Unable to read robot state',
        'robot-state',
      )
    }
  })

  useEffect(() => {
    if (!isDriveControlActive) {
      return
    }

    void requestRobotState()

    const intervalId = window.setInterval(() => {
      void requestRobotState()
    }, robotStatePollIntervalMs)

    return () => {
      window.clearInterval(intervalId)
    }
  }, [
    isDriveControlActive,
    pendingTargetRedcon,
  ])

  useEffect(() => {
    if (!isDriveInputEnabled) {
      return
    }

    const teleopController = new CmdVelTeleopController({
      publishCmdVel,
    })
    teleopController.activate()

    const repeatTimerId = window.setInterval(() => {
      teleopController.tick()
    }, cmdVelRepeatIntervalMs)

    const handleKeyDown = (event: KeyboardEvent): void => {
      if (teleopController.handleKeyDown(event.key, event.repeat)) {
        event.preventDefault()
      }
    }

    const handleKeyUp = (event: KeyboardEvent): void => {
      if (teleopController.handleKeyUp(event.key)) {
        event.preventDefault()
      }
    }

    const handleBlur = (): void => {
      teleopController.handleBlur()
    }

    const handleVisibilityChange = (): void => {
      if (document.hidden) {
        teleopController.handleVisibilityHidden()
      }
    }

    const handlePageHide = (): void => {
      teleopController.handleBlur()
    }

    window.addEventListener('keydown', handleKeyDown)
    window.addEventListener('keyup', handleKeyUp)
    window.addEventListener('blur', handleBlur)
    window.addEventListener('pagehide', handlePageHide)
    document.addEventListener('visibilitychange', handleVisibilityChange)

    return () => {
      window.clearInterval(repeatTimerId)
      window.removeEventListener('keydown', handleKeyDown)
      window.removeEventListener('keyup', handleKeyUp)
      window.removeEventListener('blur', handleBlur)
      window.removeEventListener('pagehide', handlePageHide)
      document.removeEventListener('visibilitychange', handleVisibilityChange)
      teleopController.deactivate()
    }
  }, [cmdVelRepeatIntervalMs, isDriveInputEnabled])

  const loadShadow = async (): Promise<void> => {
    const session = shadowSessionRef.current
    if (!session || !isShadowConnected) {
      return
    }
    setIsLoadingShadow(true)

    try {
      await session.requestSnapshot()
    } catch (caughtError) {
      if (shadowSessionRef.current === session) {
        enqueueRuntimeError(
          caughtError instanceof Error ? caughtError.message : 'Unable to load shadow',
          'shadow-load',
        )
      }
    } finally {
      if (shadowSessionRef.current === session) {
        setIsLoadingShadow(false)
      }
    }
  }

  const publishRedconCommand = async (redcon: 1 | 2 | 3 | 4): Promise<boolean> => {
    const commandTarget = currentThingSparkplugCommandTarget
    if (!commandTarget) {
      return false
    }

    const commandSequence = createSparkplugRedconCommandSeq(
      redconCommandSequenceRef.current + 1,
    )
    redconCommandSequenceRef.current = commandSequence
    setIsUpdatingShadow(true)
    setPendingTargetRedcon(redcon)

    try {
      const commandMessageType = sparkplugCommandTargetMessageType(commandTarget)
      await publishDirectSparkplugRedconCommand(
        resolveSessionIdToken,
        commandTarget,
        redcon,
        commandSequence,
      )
      if (redconCommandSequenceRef.current === commandSequence) {
        appendSessionLogEntry({
          tone: 'neutral',
          message: `Sparkplug ${commandMessageType}.redcon -> ${redcon}`,
          dedupeKey: `sparkplug-redcon:${redcon}`,
          objectId: currentNotificationObjectId,
        })
        void waitForRouteSparkplugRedcon(
          sparkplugCommandTargetThingName(commandTarget),
          redcon,
          commandSequence,
          commandMessageType,
        )
      }
      return true
    } catch (caughtError) {
      if (redconCommandSequenceRef.current === commandSequence) {
        setPendingTargetRedcon(null)
        enqueueRuntimeError(
          caughtError instanceof Error ? caughtError.message : 'Unable to publish Sparkplug command',
          'sparkplug-redcon',
        )
      }
      return false
    } finally {
      if (redconCommandSequenceRef.current === commandSequence) {
        setIsUpdatingShadow(false)
      }
    }
  }

  const handleRedconSelect = async (redcon: 1 | 2 | 3 | 4): Promise<void> => {
    if (!commandableRedconLevelSet.has(redcon)) {
      return
    }
    if (redcon === 4) {
      if (isRedconSleepCommandDisabled) {
        return
      }
      const isWakeTargetPending =
        pendingTargetRedcon !== null && pendingTargetRedcon !== 4
      if (reportedRedcon === 4 && !isWakeTargetPending) {
        return
      }
      await publishRedconCommand(4)
      return
    }
    if (isRedconCommandDisabled || reportedRedcon === redcon) {
      return
    }
    await publishRedconCommand(redcon)
  }

  const handleToggleDebug = (): void => {
    setIsDebugEnabled((enabled) => !enabled)
  }

  const handleSignOff = (): void => {
    shadowSessionRef.current?.close()
    shadowSessionRef.current = null
    setShadowConnectionState('idle')
    setStatus('signed_out')
    signOut()
  }

  const renderInlineRouteLink = (
    path: string,
    label: string,
    className = 'navigation-link',
  ): ReactElement => (
    <a
      href={path}
      className={className}
      onClick={(event) => {
        handleRouteLinkClick(event, path)
      }}
    >
      {label}
    </a>
  )

  const renderSparkplugCatalogCardLink = (
    path: string,
    label: string,
    item: SparkplugCatalogItem,
  ): ReactElement => {
    const adapter = getDeviceWebAdapter(item.thingTypeName)
    const now = Date.now()
    const sessionStatus = route.kind === 'rig' && adapter && 'View' in adapter
      ? adapter.readCatalogStatus(
        { kind: 'device', groupId: route.town, edgeNodeId: route.rig, deviceId: item.thingName },
        { ...item.deviceShadows, sparkplug: item.sparkplugShadow },
        now,
      )
      : null
    const rawRedcon =
      item.sparkplugShadowStatus === 'ready'
        ? (sessionStatus ? sessionStatus.redcon : extractReportedRedcon(item.sparkplugShadow))
        : null
    const shutdown = readShutdown(rawRedcon, item.capabilities.includes('agent'), item.sparkplugShadow,
      item.deviceShadows?.agent, now,
      item.capabilities.includes('simulation') ? sessionStatus?.simulationShutdown ?? null : undefined)
    const redcon = displayRedcon(rawRedcon, shutdown)
    const redconDescription =
      item.sparkplugShadowStatus === 'loading'
        ? 'Loading REDCON'
        : item.sparkplugShadowStatus === 'error'
          ? item.sparkplugShadowError
          : shutdown?.state === 'verified'
            ? `${describeRedcon(redcon)} · ${shutdown.label}`
            : shutdown?.label ?? describeRedcon(redcon)

    return (
      <SessionEventProvider thingId={item.thingName} log={appendSessionLogEntry}>
      <a
        href={path}
        className="catalog-card-link catalog-status-link"
        onClick={(event) => {
          handleRouteLinkClick(event, path)
        }}
      >
        <DeviceTransitionLog redcon={redcon} shutdown={shutdown} />
        <span className="catalog-status-summary">
          <span
            className={`catalog-status-redcon-ring ${getTxingRedconToneClass(redcon)}`}
            aria-label={redconDescription}
            title={redconDescription}
          >
            {redcon ?? (shutdown?.state === 'pending' ? '…' : '?')}
          </span>
          <span className="catalog-card-link-line">{label}</span>
        </span>
        <CapabilityStack
          thingName={item.thingName}
          label={label}
          capabilities={item.capabilities}
          sparkplugShadow={item.sparkplugShadow}
          sparkplugShadowStatus={item.sparkplugShadowStatus}
          agentStatus={sessionStatus?.agentStatus ?? readAgentStatus(item.deviceShadows?.agent, now)}
          shutdown={shutdown}
          transitions={sessionStatus?.capabilityTransitions}
          simulationExpiresAtMs={sessionStatus?.simulationExpiresAtMs}
        />
      </a>
      </SessionEventProvider>
    )
  }

  const renderNavigationPath = (): ReactElement | null => {
    if (route.kind === 'root' || route.kind === 'not_found') {
      return null
    }

    const townLabel = navigationTownLabel ?? route.town
    const crumbs: ReactElement[] = [renderInlineRouteLink(buildTownPath(route.town), townLabel)]
    if (route.kind === 'town') {
      crumbs[0] = (
        <span key={`crumb-town:${route.town}`} className="navigation-current-link">
          {townLabel}
        </span>
      )
    } else if (route.kind === 'rig') {
      const rigLabel = navigationRigLabel ?? route.rig
      crumbs.push(<span key={`crumb-rig:${route.rig}`}>{rigLabel}</span>)
    } else if (route.kind === 'device' || route.kind === 'device_video') {
      const rigLabel = navigationRigLabel ?? route.rig
      const deviceLabel = selectedDeviceLabel ?? route.device
      crumbs.push(renderInlineRouteLink(buildRigPath(route.town, route.rig), rigLabel))
      crumbs.push(
        renderInlineRouteLink(
          buildDevicePath(route.town, route.rig, route.device),
          deviceLabel,
        ),
      )
    }
    if (route.kind === 'device_video') {
      crumbs.push(<span key={`crumb-video:${route.device}`}>video</span>)
    }
    if (route.kind === 'rig') {
      const rigLabel = navigationRigLabel ?? route.rig
      crumbs[crumbs.length - 1] = (
        <span key={`crumb-rig:${route.rig}`} className="navigation-current-link">
          {rigLabel}
        </span>
      )
    }
    if (route.kind === 'device' || route.kind === 'device_video') {
      const deviceLabel = selectedDeviceLabel ?? route.device
      crumbs[crumbs.length - 1] = (
        <span
          key={`crumb-device:${route.device}:${route.kind}`}
          className="navigation-current-link"
        >
          {route.kind === 'device' ? deviceLabel : 'video'}
        </span>
      )
    }

    return (
      <nav className="navigation-path" aria-label="Breadcrumb">
        {crumbs.map((crumb, index) => (
          <span key={`crumb:${index}`} className="navigation-path-segment">
            {index > 0 ? <span className="navigation-path-separator">→</span> : null}
            {crumb}
          </span>
        ))}
      </nav>
    )
  }

  if (hasConfigErrors) {
    return (
      <main className="page">
        <section className="card">
          <h1>Device Shadow Admin</h1>
          <p>App configuration is incomplete.</p>
          <ul className="error-list">
            {appConfig.errors.map((cfgError) => (
              <li key={cfgError}>{cfgError}</li>
            ))}
          </ul>
        </section>
      </main>
    )
  }

  if (status === 'loading' || status === 'authenticating') {
    return (
      <main className="page">
        <section className="card">
          <h1>Device Shadow Admin</h1>
          <p>{status === 'authenticating' ? 'Finishing sign-in...' : 'Loading session...'}</p>
        </section>
      </main>
    )
  }

  if (status === 'signed_out') {
    return (
      <main className="page page-signed-in">
        <section className="status-hero status-hero-auth" aria-label="Device sign in">
          <div className="shadow-diagram">
            <div className="status-node status-node-txing">
              <div className="status-txing-header status-auth-header">
                <div
                  className="status-txing-header-side status-txing-header-side-start status-auth-spacer"
                  aria-hidden="true"
                />
                <div className="status-auth-lockup">
                  <img src={txingLogoUrl} alt="txing logo" className="status-auth-logo" />
                  <div className="status-name status-txing-name status-auth-name">TXING</div>
                </div>
                <div className="status-txing-header-side status-txing-header-side-end">
                  <button type="button" onClick={() => void beginSignIn()} className="status-auth-link">
                    Sign in
                  </button>
                </div>
              </div>
            </div>
          </div>
        </section>
        {blockingError && <p className="error status-inline-error">{blockingError}</p>}
      </main>
    )
  }

  const lastShadowUpdateLabel = formatShadowUpdateTime(lastShadowUpdateAtMs)
  const lastShadowUpdateTitle =
    lastShadowUpdateAtMs === null
      ? 'Last shadow update unavailable'
      : `Last shadow update ${new Date(lastShadowUpdateAtMs).toLocaleString()}`
  const isRouteSessionPending =
    !hasUnsupportedTown &&
    (route.kind === 'town' ||
      route.kind === 'rig' ||
      route.kind === 'device' ||
      route.kind === 'device_video') &&
    isRouteHeaderPendingForCurrentThing
  const isNavigationBusy =
    isRouteSessionPending ||
    (route.kind === 'town' && rigCatalog.status === 'loading') ||
    (route.kind === 'rig' && deviceCatalog.status === 'loading') ||
    ((route.kind === 'device' || route.kind === 'device_video') &&
      (shadowTargetState.status === 'loading' || isLoadingShadow))
  const shouldRenderNavigationPanel =
    route.kind !== 'root' &&
    route.kind !== 'not_found' &&
    !hasUnsupportedTown
  const navigationCapabilityLabel =
    route.kind === 'town'
      ? navigationTownLabel ?? route.town
      : route.kind === 'rig'
        ? navigationRigLabel ?? route.rig
        : route.kind === 'device' || route.kind === 'device_video'
          ? selectedDeviceLabel ?? route.device
          : ''
  const isDeviceShadowTargetCurrent = activeShadowTarget !== null &&
    activeShadowTarget.thingName === currentRouteThingName
  const routeCapabilityShadow = isDeviceShadowTargetCurrent ? displayShadowDocument : routeSparkplugShadow
  const renderDevicePage = (session: DeviceSessionView | null): ReactElement => {
    const navigationCapabilityShadow = session ? session.sparkplug : routeCapabilityShadow
    const navigationRedcon = session ? session.redcon : reportedRedcon
    const shutdown = readShutdown(navigationRedcon, hasAgentCapability,
      session || isShadowConnected ? navigationCapabilityShadow : null,
      currentAgentShadow?.shadow, currentAgentShadow?.readAtMs ?? 0,
      routeHeaderMetadata?.capabilities.includes('simulation') ? session?.simulationShutdown ?? null : undefined)
    const navigationAgentStatus = session?.agentStatus ??
      readAgentStatus(currentAgentShadow?.shadow, currentAgentShadow?.readAtMs ?? 0)
    const navigationCapabilityStatus: CapabilityStackStatus =
      routeHeaderState.status !== 'ready'
        ? 'loading'
        : navigationCapabilityShadow !== null
          ? 'ready'
          : routeHeaderShadowWarning
            ? 'error'
            : 'loading'
    const navigationTimeout = session?.navigationTimeout ?? (
      isSelectedDeviceValid && navigationCapabilityStatus === 'ready'
        ? currentDeviceAdapter?.readNavigationTimeout?.({
          sparkplug: navigationCapabilityShadow,
          agentStatus: navigationAgentStatus,
        })
        : null
    )
    const navigationCapabilities =
      currentRouteThingName !== null && routeHeaderMetadata !== null ? (
        <CapabilityStack
          thingName={currentRouteThingName}
          label={navigationCapabilityLabel}
          capabilities={routeHeaderMetadata.capabilities}
          sparkplugShadow={navigationCapabilityShadow}
          sparkplugShadowStatus={navigationCapabilityStatus}
          agentStatus={navigationAgentStatus}
          shutdown={shutdown}
          transitions={session?.capabilityTransitions}
          simulationExpiresAtMs={session?.simulationExpiresAtMs}
          logAgent={!(isSelectedDeviceValid && hasAgentCapability)}
          className="navigation-capabilities"
        />
      ) : null
    const chatThing = isSelectedDeviceValid && hasAgentCapability ? currentRouteThingName : null
    const conversationRun = chatThing && currentAgentShadow?.status === 'ready' ? readAgentConversationRun(
      currentAgentShadow.shadow, chatThing, currentAgentShadow.readAtMs ?? 0,
      session?.conversationActivationId,
    ) : null

    const navigationPanel =
      shouldRenderNavigationPanel ? (
        <section
          className={`card navigation-panel ${isNavigationBusy ? 'navigation-panel-busy' : ''}`}
          aria-label="Navigation panel"
          aria-busy={isNavigationBusy}
        >
          <div className="navigation-panel-main">
            <div className="navigation-panel-header">
              <a
                href={appHomePath}
                className="navigation-logo-link"
                aria-label="Open town browser home"
                onClick={(event) => {
                  handleRouteLinkClick(event, appHomePath)
                }}
              >
                <img
                  src={txingLogoUrl}
                  alt="txing logo"
                  className="navigation-logo"
                />
              </a>
              <span className="navigation-panel-brand">TXING</span>
              <div className="navigation-panel-route">
                {renderNavigationPath() ?? (
                  <span className="navigation-current-link">route not found</span>
                )}
              </div>
            </div>
          </div>
          <div className="navigation-panel-actions">
            {currentRouteThingName !== null && routeHeaderMetadata !== null ? (
              <div className="navigation-redcon">
                <SparkplugPanel
                  sparkplugRedcon={navigationRedcon}
                  shutdown={shutdown}
                  targetRedcon={session ? session.targetRedcon : pendingTargetRedcon}
                  isInteractive={session !== null || isSparkplugDeviceCommandAvailable}
                  isRedconCommandDisabled={session ? !session.canStart : isRedconCommandDisabled}
                  isRedconSleepCommandDisabled={session ? !session.canStop : isRedconSleepCommandDisabled}
                  commandableRedconLevels={commandableRedconLevels}
                  onRedconSelect={(redcon) => {
                    void (session ? session.selectRedcon(redcon) : handleRedconSelect(redcon))
                  }}
                />
              </div>
            ) : null}
            <NavigationUserMenu
              authUser={authUser}
              txingVersion={appConfig.txingVersion}
              isDebugEnabled={isDebugEnabled}
              onSignOff={handleSignOff}
              onToggleDebug={handleToggleDebug}
            />
            {navigationCapabilities}
            {navigationTimeout && (
              <NavigationCountdown key={navigationTimeout.deadlineMs} {...navigationTimeout} />
            )}
          </div>
        </section>
      ) : null

    let content: ReactElement
    if (route.kind === 'root') {
      content = (
        <section className="card">
          <h1>Device Shadow Admin</h1>
          <p>Loading town route...</p>
        </section>
      )
    } else if (route.kind === 'not_found') {
      content = (
        <section className="card catalog-card">
          <h1>Route not found</h1>
          <p>The path does not match the supported town / rig / device URL schema.</p>
          <p>{renderInlineRouteLink(configuredTownPath, 'Open the configured town')}</p>
        </section>
      )
    } else if (hasUnsupportedTown) {
      content = (
        <section className="card catalog-card">
          <h1>Unsupported town</h1>
          <p>
            This deployment is scoped to <strong>{configuredTownLabel}</strong> (
            <code>{configuredTownThingName}</code>). The current URL targets town thing{' '}
            <strong>{currentRouteTown}</strong>.
          </p>
          <p>{renderInlineRouteLink(configuredTownPath, `Open ${configuredTownLabel}`)}</p>
        </section>
      )
    } else if (routeHeaderState.status === 'error') {
      content = (
        <section className="card catalog-card">
          <h1>Route unavailable</h1>
          <p>{routeHeaderState.error}</p>
          <p>{renderInlineRouteLink(configuredTownPath, `Open ${configuredTownLabel}`)}</p>
        </section>
      )
    } else if (isRouteSessionPending) {
      content = <></>
    } else if (currentThingKind === 'townType' && route.kind === 'town') {
      content = isTownPanelOpen && shouldRenderCatalogPanel ? (
        <section className="catalog-grid-shell">
          {rigCatalog.status === 'error' ? <p className="error">{rigCatalog.error}</p> : null}
          {rigCatalog.status === 'ready' && rigCatalog.rigs.length === 0 ? (
            <p>No rigs are currently registered for this town.</p>
          ) : null}
          {rigCatalog.rigs.length > 0 ? (
            <ul
              className="catalog-list catalog-grid catalog-status-list"
              aria-label={`Rigs in ${navigationTownLabel ?? route.town}`}
            >
              {rigCatalog.rigs.map((rig) => (
                <li key={rig.thingName} className="catalog-list-item">
                  {renderSparkplugCatalogCardLink(
                    buildRigPath(route.town, rig.thingName),
                    rig.rigName,
                    rig,
                  )}
                </li>
              ))}
            </ul>
          ) : null}
        </section>
      ) : (
        <></>
      )
    } else if (currentThingKind === 'rigType' && route.kind === 'rig') {
      content = isRigPanelOpen && shouldRenderCatalogPanel ? (
        <section className="catalog-grid-shell">
          {deviceCatalog.status === 'not_found' ? <p className="error">{deviceCatalog.error}</p> : null}
          {deviceCatalog.status === 'error' ? <p className="error">{deviceCatalog.error}</p> : null}
          {deviceCatalog.status === 'ready' && deviceCatalog.devices.length === 0 ? (
            <p>No devices are currently assigned to this rig.</p>
          ) : null}
          {deviceCatalog.devices.length > 0 ? (
            <ul
              className="catalog-list catalog-grid catalog-status-list"
              aria-label={`Devices in ${navigationRigLabel ?? route.rig}`}
            >
              {deviceCatalog.devices.map((device) => (
                <li key={device.thingName} className="catalog-list-item">
                  {renderSparkplugCatalogCardLink(
                    buildDevicePath(route.town, route.rig, device.thingName),
                    getCatalogDeviceLabel(device),
                    device,
                  )}
                </li>
              ))}
            </ul>
          ) : null}
        </section>
      ) : (
        <></>
      )
    } else if (isDeviceThingType && selectedDeviceRoute && !isSelectedDeviceValid) {
      content = (
        <section className="card catalog-card">
          <h1>Device unavailable</h1>
          <p>
            {route.kind === 'device_video'
              ? `Thing '${selectedDeviceRoute.device}' does not expose board video for this route.`
              : `Thing '${selectedDeviceRoute.device}' could not be opened as a device route.`}
          </p>
          <p>
            {renderInlineRouteLink(
              buildRigPath(selectedDeviceRoute.town, selectedDeviceRoute.rig),
              `Open ${navigationRigLabel ?? selectedDeviceRoute.rig}`,
            )}
          </p>
        </section>
      )
    } else if (session) {
      content = session.content
    } else if (
      isDeviceThingType &&
      currentDeviceAdapter !== null &&
      route.kind === 'device_video' &&
      selectedDeviceRoute
    ) {
      content = (
        <section className="card catalog-card catalog-card-detail">
          {currentDeviceAdapter.renderVideo({
            videoChannelName: currentDeviceAdapter.buildVideoChannelName(selectedDeviceRoute.device),
            debugEnabled: isDebugEnabled,
            onRuntimeError: (message: string) => {
              if (
                shouldSuppressBoardVideoRuntimeError({
                  canUseBoardVideo: currentDeviceAdapter.canUseBoardVideo,
                  pendingTargetRedcon,
                  reportedRedcon,
                })
              ) {
                return
              }
              enqueueRuntimeError(message, 'board-video-viewer')
            },
            resolveIdToken: resolveSessionIdToken,
          })}
        </section>
      )
    } else if (
      isDeviceThingType &&
      currentDeviceAdapter !== null &&
      route.kind === 'device' &&
      selectedDeviceRoute &&
      isBotPanelOpen
    ) {
      content = (
        currentDeviceAdapter.renderDetail({
          callMcpTool: callDeviceMcpTool,
          isBoardVideoExpanded,
          isDebugEnabled,
          mavlinkActor: mcpActor,
          mavlinkChannelName,
          mavlinkRegion: appConfig.awsRegion,
          isTakeControlPending: isTakingMcpControl,
          isShadowConnected,
          mcpTransport,
          onTakeControl: () => {
            void takeMcpControl()
          },
          onToggleDebug: handleToggleDebug,
          robotControl: robotState?.control ?? null,
          reportedBatteryMv: primaryReportedBatteryMv,
          reportedBoardLeftTrackSpeed,
          reportedBoardOnline,
          reportedBoardRightTrackSpeed,
          reportedRedcon,
          reportedMcuOnline,
          videoChannelName: currentDeviceAdapter.buildVideoChannelName(selectedDeviceRoute.device),
          resolveIdToken: resolveSessionIdToken,
          shadow: displayShadowDocument,
          onBoardVideoRuntimeError: (message) => {
            enqueueRuntimeError(message, 'board-video-viewer')
          },
        })
      )
    } else if (
      isDeviceThingType &&
      currentDeviceAdapter !== null &&
      route.kind === 'device' &&
      selectedDeviceRoute
    ) {
      content = <></>
    } else if (isDeviceThingType && selectedDeviceRoute) {
      content = (
        <section className="card catalog-card">
          <h1>Unsupported device type</h1>
          <p>
            Thing <strong>{selectedDeviceRoute.device}</strong> has device type{' '}
            <strong>{currentThingTypeName}</strong>, but this web build has no registered detail
            adapter for that type.
          </p>
        </section>
      )
    } else {
      content = (
        <section className="card catalog-card">
          <h1>Device Shadow Admin</h1>
          <p>Waiting for a valid route selection.</p>
          <p>{renderInlineRouteLink(configuredTownPath, `Open ${configuredTownLabel}`)}</p>
        </section>
      )
    }

    const shadowAvailabilityNotice =
      hasShadowBootstrapFailure && activeShadowTarget !== null ? (
        <section className="card catalog-card">
          <h1>Live shadow connection unavailable</h1>
          <p>{shadowBootstrapError}</p>
          <p>
            Showing route labels and current Sparkplug state from direct AWS IoT reads. Sparkplug
            REDCON commands still publish directly; device detail telemetry remains limited until the
            live shadow session reconnects.
          </p>
        </section>
      ) : null
    const routeHeaderShadowNotice =
      routeHeaderShadowWarning !== '' ? (
        <section className="card catalog-card">
          <h1>Current Sparkplug state unavailable</h1>
          <p>{routeHeaderShadowWarning}</p>
          <p>
            Route labels come from the registry metadata. The top panel stays generic to the
            current thing, while type-specific detail content remains gated by the current
            Sparkplug REDCON state.
          </p>
        </section>
      ) : null

    return (
      <SessionEventProvider thingId={currentRouteThingName} log={appendSessionLogEntry}>
      <MavlinkControlProvider
        key={mavlinkChannelName}
        actor={mcpActor}
        channelName={mavlinkChannelName}
        enabled={isMavlinkControlEnabled}
        initialTarget={mavlinkTarget}
        onRuntimeError={(message) => {
          enqueueRuntimeError(message, 'mavlink-control')
        }}
        region={appConfig.awsRegion}
        resolveIdToken={resolveSessionIdToken}
      >
        <main className="page page-signed-in">
          {routeHeaderMetadata && <DeviceTransitionLog
            redcon={navigationRedcon}
            shutdown={shutdown}
            shadowConnection={isSelectedDeviceValid ? shadowConnectionState : undefined}
            mcpTransport={isSelectedDeviceValid ? mcpTransport : undefined}
            robotState={isSelectedDeviceValid ? robotState : undefined}
            telemetry={isSelectedDeviceValid ? deviceTelemetry : undefined}
          />}
          {navigationPanel}
          {routeHeaderShadowNotice}
          {shadowAvailabilityNotice}
          {content}
          {chatThing && (
            <AgentChat
              key={chatThing}
              thingId={chatThing}
              agentStatus={navigationAgentStatus}
              agentShadowStatus={currentAgentShadow?.status ?? 'loading'}
              sparkplugShadow={navigationCapabilityShadow}
              sparkplugReady={navigationCapabilityStatus === 'ready'}
              discoveredRun={conversationRun}
              tokens={resolveSessionTokens}
              log={appendSessionLogEntry}
            />
          )}

          <NotificationTray
            notifications={notifications}
            onDismiss={(notificationId) => {
              dismissNotification(notificationId)
            }}
          />

          {isDebugEnabled && (
            <DebugPanel
              agentShadow={hasAgentCapability
                ? currentAgentShadow ?? { status: 'loading', json: '', error: '' }
                : undefined}
              canLoadShadow={canLoadShadow}
              deviceDiagnostics={isDeviceShadowTargetCurrent ? session?.debugDiagnostics ?? deviceDebugDiagnostics : undefined}
              hasShadowTarget={isDeviceShadowTargetCurrent}
              initialSparkplugShadow={routeSparkplugShadow}
              lastShadowUpdateLabel={lastShadowUpdateLabel}
              lastShadowUpdateTitle={lastShadowUpdateTitle}
              onLoadShadow={() => {
                void loadShadow()
              }}
              notificationLog={notificationLog}
              shadowDocument={currentShadowSnapshot?.document}
              shadowNames={isDeviceShadowTargetCurrent ? activeShadowTarget?.capabilities ?? [] : []}
            />
          )}
        </main>
      </MavlinkControlProvider>
      </SessionEventProvider>
    )
  }

  if (sessionAdapter && sessionTarget && isSelectedDeviceValid && !hasUnsupportedTown) {
    const SessionView = sessionAdapter.View
    return (
      <SessionView
        key={sessionTarget.deviceId}
        target={sessionTarget}
        actor={mcpActor}
        sparkplug={routeCapabilityShadow}
        agentShadow={currentAgentShadow?.shadow}
        resolveIdToken={resolveSessionIdToken}
        debugEnabled={isDebugEnabled}
        onToggleDebug={handleToggleDebug}
        notify={enqueueNotification}
        log={appendSessionLogEntry}
      >
        {renderDevicePage}
      </SessionView>
    )
  }
  return renderDevicePage(null)
}

export default App
