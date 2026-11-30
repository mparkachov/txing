package witness

import (
	"context"
	"encoding/json"
	"errors"
	"reflect"
	"testing"
	"time"
)

const testWatchImage = "arn:aws:lambda:eu-central-1:123456789012:microvm-image:agent-test"

type fakeWatch struct {
	shadows  [][]byte
	vm       WatchMicrovm
	requests []string
	due      time.Time
	failure  error
}

func (f *fakeWatch) AgentShadow(_ context.Context, thing string) ([]byte, bool, error) {
	f.requests = append(f.requests, "read:"+thing)
	if f.failure != nil || len(f.shadows) == 0 {
		return nil, false, f.failure
	}
	body := f.shadows[0]
	if len(f.shadows) > 1 {
		f.shadows = f.shadows[1:]
	}
	return body, true, nil
}

func (f *fakeWatch) Microvm(_ context.Context, id string) (WatchMicrovm, error) {
	f.requests = append(f.requests, "vm:"+id)
	return f.vm, nil
}

func (f *fakeWatch) TerminateMicrovm(_ context.Context, id string) error {
	f.requests = append(f.requests, "stop:"+id)
	return nil
}

func (f *fakeWatch) ScheduleAgentWatch(_ context.Context, run WatchRun, due time.Time) error {
	f.requests = append(f.requests, "schedule:"+run.RunID)
	f.due = due
	return nil
}

func watchBody(state, id string, stop, deadline int64) []byte {
	phase := "stopping"
	if state == "running" {
		phase = "running"
	}
	if state == "starting" {
		phase = "reserved"
	}
	body, _ := json.Marshal(map[string]any{"version": 1, "state": map[string]any{"reported": map[string]any{
		"lifecycle": map[string]any{"state": state}, "run": map[string]any{"id": "run-1", "microvmId": id},
		"activation": map[string]any{"id": "activation-1", "startedAt": int64(100), "deadline": deadline},
		"controller": map[string]any{"active": true, "runPhase": phase, "runActivationId": "activation-1", "stopRequestedAt": stop},
	}}})
	return body
}
func TestAgentWatchTargetsOnlyTheRecordedRun(t *testing.T) {
	stopped := watchBody("stopping", "vm-1", 200, 3100)
	healthy := watchBody("running", "vm-1", 0, 3100)
	replacement := watchBody("running", "vm-2", 0, 3100)
	read := "read:tbot-test"
	for _, tc := range []struct {
		name          string
		shadows       [][]byte
		now           int64
		state, status string
		due           int64
		requests      []string
	}{
		{"stop grace", [][]byte{stopped}, 319, "RUNNING", "watch-deferred", 320, []string{read, "schedule:run-1"}},
		{"stop due", [][]byte{stopped}, 320, "RUNNING", "watch-termination-requested", 0, []string{read, "vm:vm-1", read, "stop:vm-1"}},
		{"expired deadline with unavailable controller", [][]byte{healthy}, 3220, "RUNNING", "watch-termination-requested", 0, []string{read, "vm:vm-1", read, "stop:vm-1"}},
		{"new VM before recheck", [][]byte{stopped, replacement}, 320, "RUNNING", "stale-watch", 0, []string{read, "vm:vm-1", read}},
		{"healthy again before recheck", [][]byte{stopped, healthy}, 320, "RUNNING", "watch-retained", 0, []string{read, "vm:vm-1", read}},
		{"terminal VM", [][]byte{stopped}, 320, "TERMINATED", "watch-TERMINATED", 0, []string{read, "vm:vm-1"}},
		{"cleared run", nil, 320, "RUNNING", "stale-watch", 0, []string{read}},
	} {
		t.Run(tc.name, func(t *testing.T) {
			f := &fakeWatch{shadows: tc.shadows, vm: WatchMicrovm{ID: "vm-1", Image: testWatchImage, State: tc.state}}
			w := AgentWatcher{AWS: f, Image: testWatchImage, Now: func() time.Time { return time.Unix(tc.now, 0) }}
			got, err := w.Handle(context.Background(), map[string]any{
				"source": AgentWatchSource, "thingName": "tbot-test", "runId": "run-1", "activationId": "activation-1",
			})
			if err != nil || got["status"] != tc.status || !reflect.DeepEqual(f.requests, tc.requests) {
				t.Fatalf("unexpected result %v, %v and requests %v", got, err, f.requests)
			}
			if tc.due != 0 && f.due.Unix() != tc.due {
				t.Fatalf("scheduled %d, expected %d", f.due.Unix(), tc.due)
			}
		})
	}
}

func TestAgentWatchDoesNotStopAnUnverifiedVM(t *testing.T) {
	stopped := watchBody("stopping", "vm-1", 200, 3100)
	for _, f := range []*fakeWatch{
		{shadows: [][]byte{stopped}, vm: WatchMicrovm{ID: "vm-1", Image: "unrelated", State: "RUNNING"}},
		{failure: errors.New("shadow unavailable")},
		{shadows: [][]byte{watchBody("stopping", "", 200, 3100)}},
	} {
		w := AgentWatcher{AWS: f, Image: testWatchImage, Now: func() time.Time { return time.Unix(320, 0) }}
		_, err := w.Handle(context.Background(), map[string]any{
			"source": AgentWatchSource, "thingName": "tbot-test", "runId": "run-1", "activationId": "activation-1",
		})
		if err == nil || len(f.requests) == 0 || len(f.requests) > 2 {
			t.Fatalf("unverified watch did not surface the failure: %v %v", err, f.requests)
		}
	}
}

func TestAgentWatchProjectionIsolation(t *testing.T) {
	f := &fakeWatch{failure: errors.New("projection must not read the agent shadow")}
	projection := &fakeAWS{}
	w := AgentWatcher{AWS: f, Projection: projection, Image: testWatchImage}
	payload := encodePayload(ptr(int64(1710000000000)), ptr(int64(1)), encodeMetric("redcon", ptr(int64(1)), nil, nil, nil, nil, false))
	result, err := w.Handle(context.Background(), map[string]any{"mqttTopic": "spBv1.0/town/DBIRTH/rig/tbot-test", "payloadBase64": payload, "observedAt": int64(1)})
	if err != nil || result["status"] != "ok" || len(projection.updates) == 0 || len(f.requests) != 0 {
		t.Fatalf("projection and watch were coupled: %v %v %v", result, err, f.requests)
	}
}
