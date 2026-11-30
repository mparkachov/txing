package witness

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"log"
	"regexp"
	"time"
)

const AgentWatchSource = "txing.agent.watch"
const AgentWatchGrace = 2 * time.Minute

type WatchRun struct {
	Source       string `json:"source"`
	ThingName    string `json:"thingName"`
	ActivationID string `json:"activationId"`
	RunID        string `json:"runId"`
}

type WatchMicrovm struct {
	ID, Image, State string
}

type AgentWatchAWS interface {
	AgentShadow(context.Context, string) ([]byte, bool, error)
	Microvm(context.Context, string) (WatchMicrovm, error)
	TerminateMicrovm(context.Context, string) error
	ScheduleAgentWatch(context.Context, WatchRun, time.Time) error
}

// The watch can stop compute for a recorded run and cannot write its shadow.
type AgentWatcher struct {
	AWS        AgentWatchAWS
	Projection AWS
	Image      string
	Now        func() time.Time
}

var watchImagePattern = regexp.MustCompile(`^arn:aws:lambda:eu-central-1:[0-9]{12}:microvm-image:[A-Za-z0-9_-]+$`)
var watchThingPattern = regexp.MustCompile(`^(tbot|virtual-quad)-[A-Za-z0-9_-]{1,112}$`)
var watchIdentityPattern = regexp.MustCompile(`^[A-Za-z0-9_.:-]{1,128}$`)

func (w AgentWatcher) now() time.Time {
	if w.Now != nil {
		return w.Now()
	}
	return time.Now()
}

func (w AgentWatcher) Handle(ctx context.Context, event map[string]any) (map[string]any, error) {
	if event["source"] != AgentWatchSource {
		return HandleLambdaEvent(ctx, event, w.Projection)
	}
	if w.Image == "" {
		return map[string]any{"status": "watch-disabled"}, nil
	}
	if !watchImagePattern.MatchString(w.Image) {
		return nil, errors.New("agent watch requires a scoped Frankfurt image ARN")
	}
	thing, _ := event["thingName"].(string)
	activation, _ := event["activationId"].(string)
	run, _ := event["runId"].(string)
	if !watchThingPattern.MatchString(thing) || !watchIdentityPattern.MatchString(activation) ||
		!watchIdentityPattern.MatchString(run) {
		return nil, errors.New("invalid agent watch run identity")
	}
	watchCtx, cancel := context.WithTimeout(ctx, 25*time.Second)
	defer cancel()
	status, err := w.checkRun(watchCtx, WatchRun{Source: AgentWatchSource, ThingName: thing, ActivationID: activation, RunID: run})
	return map[string]any{"status": status}, err
}

type watchShadow struct {
	Version int64 `json:"version"`
	State   struct {
		Reported struct {
			Lifecycle struct {
				State string `json:"state"`
			} `json:"lifecycle"`
			Run *struct {
				ID        string `json:"id"`
				MicrovmID string `json:"microvmId"`
			} `json:"run"`
			Activation *struct {
				ID        string `json:"id"`
				StartedAt int64  `json:"startedAt"`
				Deadline  int64  `json:"deadline"`
			} `json:"activation"`
			Controller struct {
				Active          bool   `json:"active"`
				RunPhase        string `json:"runPhase"`
				RunActivationID string `json:"runActivationId"`
				StopRequestedAt int64  `json:"stopRequestedAt"`
			} `json:"controller"`
		} `json:"reported"`
	} `json:"state"`
	Metadata struct {
		Reported struct {
			Lifecycle struct {
				State struct {
					Timestamp int64 `json:"timestamp"`
				} `json:"state"`
			} `json:"lifecycle"`
		} `json:"reported"`
	} `json:"metadata"`
}

func parseWatchShadow(body []byte) (watchShadow, error) {
	var s watchShadow
	if err := json.Unmarshal(body, &s); err != nil {
		return s, errors.New("invalid agent shadow JSON")
	}
	r := s.State.Reported
	if s.Version <= 0 {
		return s, errors.New("agent shadow has no current version")
	}
	switch r.Lifecycle.State {
	case "starting", "running":
		if r.Run == nil || r.Run.ID == "" || r.Activation == nil || r.Activation.ID == "" ||
			r.Activation.StartedAt <= 0 || r.Activation.Deadline <= r.Activation.StartedAt ||
			r.Activation.Deadline-r.Activation.StartedAt > 3000 || !r.Controller.Active ||
			r.Controller.RunActivationID != r.Activation.ID ||
			(r.Lifecycle.State == "running" && (r.Run.MicrovmID == "" || r.Controller.RunPhase != "running")) ||
			(r.Lifecycle.State == "starting" && r.Controller.RunPhase != "reserved") {
			return s, errors.New("inconsistent active agent assignment")
		}
	case "stopping", "stopped", "expired", "error":
	default:
		return s, errors.New("unknown agent lifecycle")
	}
	if r.Controller.StopRequestedAt < 0 || (r.Run != nil && r.Run.ID == "") {
		return s, errors.New("invalid agent stop time or run identity")
	}
	return s, nil
}

func (s *watchShadow) matches(run WatchRun) bool {
	if s == nil {
		return false
	}
	r := s.State.Reported
	return r.Run != nil && r.Run.ID == run.RunID && r.Controller.RunActivationID == run.ActivationID
}

func (s watchShadow) stopTime(run WatchRun) time.Time {
	r := s.State.Reported
	var since int64
	if r.Activation != nil && r.Activation.ID == run.ActivationID {
		since = r.Activation.Deadline
	}
	switch r.Lifecycle.State {
	case "stopping", "stopped", "expired", "error":
		off := r.Controller.StopRequestedAt
		if off == 0 {
			off = s.Metadata.Reported.Lifecycle.State.Timestamp
		}
		if off > 0 && (since <= 0 || off < since) {
			since = off
		}
	}
	if since <= 0 {
		return time.Time{}
	}
	return time.Unix(since, 0).Add(AgentWatchGrace)
}

func (w AgentWatcher) read(ctx context.Context, thing string) (*watchShadow, error) {
	body, exists, err := w.AWS.AgentShadow(ctx, thing)
	if err != nil || !exists {
		return nil, err
	}
	s, err := parseWatchShadow(body)
	return &s, err
}

func (w AgentWatcher) checkRun(ctx context.Context, run WatchRun) (string, error) {
	s, err := w.read(ctx, run.ThingName)
	if err != nil {
		return "", err
	}
	if !s.matches(run) {
		return "stale-watch", nil
	}
	due := s.stopTime(run)
	if due.IsZero() {
		return "", errors.New("agent watch cannot verify a stop time or deadline")
	}
	now := w.now()
	if now.Before(due) {
		return "watch-deferred", w.AWS.ScheduleAgentWatch(ctx, run, due)
	}
	vmID := s.State.Reported.Run.MicrovmID
	if vmID == "" {
		return "", errors.New("agent watch cannot confirm unidentified compute")
	}
	vm, err := w.AWS.Microvm(ctx, vmID)
	if err != nil {
		return "", fmt.Errorf("agent watch VM read: %w", err)
	}
	if vm.ID != vmID || vm.Image != w.Image {
		return "", errors.New("agent watch image or VM identity mismatch")
	}
	switch vm.State {
	case "TERMINATED", "TERMINATING":
		return "watch-" + vm.State, nil
	case "PENDING", "RUNNING", "SUSPENDING", "SUSPENDED":
	default:
		return "", errors.New("unknown agent watch VM state")
	}
	latest, err := w.read(ctx, run.ThingName)
	if err != nil {
		return "", fmt.Errorf("agent watch assignment recheck: %w", err)
	}
	if !latest.matches(run) || latest.Version < s.Version || latest.State.Reported.Run.MicrovmID != vmID {
		return "stale-watch", nil
	}
	due = latest.stopTime(run)
	if due.IsZero() || w.now().Before(due) {
		return "watch-retained", nil
	}
	if err := w.AWS.TerminateMicrovm(ctx, vmID); err != nil {
		return "", fmt.Errorf("agent watch termination: %w", err)
	}
	log.Printf("agent watch requested termination of MicroVM %s", vmID)
	return "watch-termination-requested", nil
}
