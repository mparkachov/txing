import { describeRedcon, getTxingRedconToneClass } from './sparkplug-model'
import { displayRedcon, type ShutdownStatus } from './agent-shutdown'

type SparkplugPanelProps = {
  shutdown?: ShutdownStatus
  sparkplugRedcon: number | null
  targetRedcon: number | null
  isInteractive: boolean
  isRedconCommandDisabled: boolean
  isRedconSleepCommandDisabled: boolean
  commandableRedconLevels: readonly RedconLevel[]
  onRedconSelect: (redcon: 1 | 2 | 3 | 4) => void
}

type RedconLevel = 1 | 2 | 3 | 4

const orderedRedconLevels: readonly RedconLevel[] = [1, 2, 3, 4]

function SparkplugRedconControl({
  isInteractive,
  isPending,
  isSleepCommandDisabled,
  onSelect,
  pendingRedcon,
  redcon,
  verifiedShutdown,
  commandableRedconLevels,
}: {
  isInteractive: boolean
  isPending: boolean
  isSleepCommandDisabled: boolean
  onSelect: (redcon: RedconLevel) => void
  pendingRedcon: number | null
  redcon: number | null
  verifiedShutdown?: string
  commandableRedconLevels: readonly RedconLevel[]
}) {
  const commandableLevels = new Set(commandableRedconLevels)
  return (
    <div
      className="sparkplug-redcon-control"
      role="group"
      aria-label={isInteractive ? 'REDCON manual control' : 'REDCON status'}
    >
      {orderedRedconLevels.map((level, index) => {
        const isActive = redcon === level
        const isCommandable = commandableLevels.has(level)
        const isTargetPending = pendingRedcon === level && pendingRedcon !== redcon
        const description = level === 4 && verifiedShutdown
          ? `${describeRedcon(level)} · ${verifiedShutdown}` : describeRedcon(level)
        const isDisabled =
          !isInteractive ||
          !isCommandable ||
          (level === 4
            ? isSleepCommandDisabled
            : isPending || isActive)
        return (
          <div key={level} className="sparkplug-redcon-segment">
            <span className="sparkplug-redcon-button-wrap">
              {isTargetPending ? (
                <span className="sparkplug-redcon-target-arrow" aria-hidden="true">
                  ↓
                </span>
              ) : null}
              <button
                type="button"
                className={`sparkplug-redcon-button ${getTxingRedconToneClass(level)} ${
                  isActive ? 'sparkplug-redcon-button-active' : ''
                } ${isTargetPending ? 'sparkplug-redcon-button-pending' : ''}`}
                aria-label={
                  isInteractive && isCommandable
                    ? `Set ${description}`
                    : description
                }
                aria-pressed={isActive}
                title={description}
                disabled={isDisabled}
                onClick={() => {
                  onSelect(level)
                }}
              >
                {level}
              </button>
            </span>
            {index < orderedRedconLevels.length - 1 ? (
              <span className="sparkplug-redcon-line" aria-hidden="true" />
            ) : null}
          </div>
        )
      })}
    </div>
  )
}

function SparkplugPanel({
  sparkplugRedcon,
  shutdown,
  targetRedcon,
  isInteractive,
  isRedconCommandDisabled,
  isRedconSleepCommandDisabled,
  commandableRedconLevels,
  onRedconSelect,
}: SparkplugPanelProps) {
  const rowRedcon = displayRedcon(sparkplugRedcon, shutdown)
  const isPending = targetRedcon !== null && targetRedcon !== sparkplugRedcon

  return (
    <section className="sparkplug-strip" aria-label="Sparkplug status">
      <div
        className="sparkplug-row"
        data-sparkplug-mode={isInteractive ? 'interactive' : 'readonly'}
      >
        <SparkplugRedconControl
          isInteractive={isInteractive}
          isPending={isRedconCommandDisabled || isPending}
          isSleepCommandDisabled={isRedconSleepCommandDisabled}
          verifiedShutdown={shutdown?.state === 'verified' ? shutdown.label : undefined}
          onSelect={onRedconSelect}
          pendingRedcon={isPending ? targetRedcon : null}
          redcon={rowRedcon}
          commandableRedconLevels={commandableRedconLevels}
        />
      </div>
      {shutdown && shutdown.state !== 'verified' &&
        <span className="shutdown-status" role="status" data-state={shutdown.state}>{shutdown.label}</span>}
    </section>
  )
}

export default SparkplugPanel
