package witness

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"reflect"
	"testing"

	"github.com/aws/aws-sdk-go-v2/service/iotdataplane/types"
)

// Model the merge performed by a named shadow. Keep every accepted document
// so a second write cannot hide an invalid first one from the test.
type rigShadow struct {
	fakeAWS
	accepted    []map[string]any
	beforeWrite func()
	attempts    int
}

func enrolledRig() *rigShadow {
	return &rigShadow{fakeAWS: fakeAWS{
		things: map[string]ThingDescription{
			"town": {ThingTypeName: ptr("town")},
			"rig":  {ThingTypeName: ptr("cloud"), Attributes: map[string]string{"kind": RigKindAttribute, "townId": "town"}},
		},
		shadow: map[string]any{"version": float64(1), "state": map[string]any{"reported": map[string]any{
			"topic":   map[string]any{"namespace": SparkplugNamespace, "groupId": "town", "edgeNodeId": "rig", "messageType": "NDEATH"},
			"payload": map[string]any{"metrics": map[string]any{"redcon": float64(4)}},
		}}},
	}}
}

func mergeShadowObject(current, patch map[string]any) map[string]any {
	result := cloneAnyMap(current)
	for key, value := range patch {
		switch v := value.(type) {
		case nil:
			delete(result, key)
		case map[string]any:
			old, _ := current[key].(map[string]any)
			result[key] = mergeShadowObject(old, v)
		default:
			result[key] = v
		}
	}
	return result
}

func (s *rigShadow) UpdateSparkplugShadow(_ context.Context, thing string, patch map[string]any) error {
	s.attempts++
	if s.beforeWrite != nil {
		f := s.beforeWrite
		s.beforeWrite = nil
		f()
	}
	if thing != "rig" || numberAsInt64(patch["version"]) <= 0 {
		return errors.New("expected a conditional rig update")
	}
	if numberAsInt64(patch["version"]) != numberAsInt64(s.shadow["version"]) {
		return fmt.Errorf("update sparkplug shadow: %w", &types.ConflictException{})
	}
	if s.updateErr != nil {
		return s.updateErr
	}
	next := mergeShadowObject(s.shadow, patch)
	next["version"] = numberAsInt64(next["version"]) + 1
	raw, err := json.Marshal(next)
	if err != nil {
		return err
	}
	var doc map[string]any
	if err := json.Unmarshal(raw, &doc); err != nil {
		return err
	}
	s.shadow = doc
	s.accepted = append(s.accepted, doc)
	return nil
}

func rigReport(kind string, stamp int64, metrics map[string]any) *SparkplugMessage {
	return &SparkplugMessage{GroupID: "town", EdgeNodeID: "rig", MessageType: kind, SparkplugTimestamp: &stamp, Metrics: metrics}
}

func (s *rigShadow) send(t *testing.T, msg *SparkplugMessage, observedAt int64) {
	t.Helper()
	if name, err := ProjectSparkplugMessage(t.Context(), msg, observedAt, s); err != nil || name != "rig" {
		t.Fatalf("projected %q, err=%v", name, err)
	}
}

func TestCloudRigCensusNeverPublishesMissingReadiness(t *testing.T) {
	s := enrolledRig()
	s.send(t, rigReport("NBIRTH", 100, map[string]any{
		"redcon": 1, "redconCommandId": "old", "diagnostics": map[string]any{"retired": true, "active": false},
	}), 101)
	for i := int64(1); i <= 5; i++ {
		ts := 100 + i*60000
		payload := encodePayload(&ts, &i,
			encodeMetric("bdSeq", nil, ptr(int64(1)), nil, nil, nil, true),
			encodeMetric("redcon", ptr(int64(1)), nil, nil, nil, nil, true),
			encodeMetric("diagnostics.active", nil, nil, nil, ptr(true), nil, true))
		_, err := HandleLambdaEvent(t.Context(), map[string]any{"mqttTopic": "spBv1.0/town/NBIRTH/rig", "observedAt": ts + 10, "payloadBase64": payload}, s)
		if err != nil {
			t.Fatal(err)
		}
	}
	if len(s.accepted) != 6 {
		t.Fatalf("expected one document per birth, got %d", len(s.accepted))
	}
	for i, doc := range s.accepted {
		m, ok := reportedMetricsFromShadow(doc)
		if !ok || m["redcon"] != float64(1) {
			t.Fatalf("document %d lost readiness: %v", i, doc)
		}
		if i == 0 {
			continue
		}
		want := map[string]any{"bdSeq": float64(1), "redcon": float64(1), "diagnostics": map[string]any{"active": true}}
		if !reflect.DeepEqual(m, want) {
			t.Fatalf("document %d metrics: %v", i, m)
		}
		r := doc["state"].(map[string]any)["reported"].(map[string]any)
		p := r["payload"].(map[string]any)
		if p["seq"] != float64(i) || p["timestamp"] != float64(100+i*60000) || r["projection"].(map[string]any)["observedAt"] != float64(110+i*60000) {
			t.Fatalf("inconsistent metadata in document %d: %v", i, r)
		}
	}
}

func TestCloudRigConflictRebuildsReplacementAndRejectsLateWake(t *testing.T) {
	s := enrolledRig()
	birth := func(ts int64, level int) *SparkplugMessage {
		return rigReport("NBIRTH", ts, map[string]any{"redcon": level})
	}
	s.send(t, birth(100, 1), 101)
	s.beforeWrite = func() {
		s.send(t, rigReport("NDATA", 110, map[string]any{"new": true}), 111)
	}
	s.send(t, birth(120, 1), 121)
	m, _ := reportedMetricsFromShadow(s.shadow)
	if len(s.accepted) != 3 || s.attempts != 4 || len(m) != 1 || m["redcon"] != float64(1) {
		t.Fatalf("retry failed to retire metric from concurrent NDATA: %v", s.shadow)
	}
	sleep := birth(140, 4)
	sleep.Metrics["redconCommandTarget"] = 4
	s.beforeWrite = func() { s.send(t, sleep, 141) }
	s.send(t, birth(130, 1), 131)
	s.send(t, birth(130, 1), 150)
	s.send(t, sleep, 151)
	m, _ = reportedMetricsFromShadow(s.shadow)
	if len(s.accepted) != 4 || m["redcon"] != float64(4) || m["redconCommandTarget"] != float64(4) {
		t.Fatalf("stale or duplicate delivery superseded sleep: %v", s.shadow)
	}
}

func TestCloudRigEqualTimeBirths(t *testing.T) {
	census := rigReport("NBIRTH", 100, map[string]any{"redcon": 1})
	ack := rigReport("NBIRTH", 100, map[string]any{"redcon": 1, "redconCommandId": "ncmd-17", "redconCommandStatus": "succeeded"})
	census.Seq, ack.Seq = ptr(int64(900)), ptr(int64(17))
	for _, order := range [][]*SparkplugMessage{{census, ack}, {ack, census}} {
		s := enrolledRig()
		s.send(t, order[0], 110)
		s.send(t, order[1], 111)
		n := len(s.accepted)
		s.send(t, census, 112)
		s.send(t, ack, 113)
		m, _ := reportedMetricsFromShadow(s.shadow)
		if len(s.accepted) != n || m["redconCommandId"] != "ncmd-17" || m["redcon"] != float64(1) {
			t.Fatalf("wake acknowledgement lost: %v", s.shadow)
		}
		s.send(t, rigReport("NBIRTH", 100, map[string]any{"redcon": 4}), 114)
		s.send(t, ack, 115)
		m, _ = reportedMetricsFromShadow(s.shadow)
		if m["redcon"] != float64(4) {
			t.Fatal("equal-time wake overrode sleep")
		}
		s.send(t, rigReport("NDEATH", 100, map[string]any{"redcon": 4}), 116)
		s.send(t, ack, 117)
		if len(s.accepted) != n+2 {
			t.Fatal("equal-time death did not win")
		}
	}
}

func TestCloudRigOnlyFreshBirthCanRestoreReadiness(t *testing.T) {
	s := enrolledRig()
	s.send(t, rigReport("NBIRTH", 100, map[string]any{"redcon": 1}), 101)
	s.beforeWrite = func() {
		s.send(t, rigReport("NBIRTH", 110, map[string]any{"redcon": 4}), 111)
	}
	// This patch observed an awake rig before the sleep won the write.
	s.send(t, rigReport("NDATA", 120, map[string]any{"redcon": 1}), 121)
	undated := rigReport("NBIRTH", 0, map[string]any{"redcon": 1})
	s.send(t, undated, 122)
	undated.SparkplugTimestamp = nil
	s.send(t, undated, 123)
	m, _ := reportedMetricsFromShadow(s.shadow)
	if len(s.accepted) != 2 || m["redcon"] != float64(4) {
		t.Fatalf("sleep was reversed without a fresh birth: %v", s.shadow)
	}
	s.send(t, rigReport("NBIRTH", 130, map[string]any{"redcon": 1}), 131)
	// A genuine incomplete birth must not inherit previous readiness.
	s.send(t, rigReport("NBIRTH", 140, map[string]any{"bdSeq": 1}), 141)
	m, _ = reportedMetricsFromShadow(s.shadow)
	if len(s.accepted) != 4 || m["redcon"] != nil {
		t.Fatalf("missing authority retained readiness: %v", s.shadow)
	}
}

func TestCloudRigDataAndDeathOrdering(t *testing.T) {
	s := enrolledRig()
	data := rigReport("NDATA", 101, map[string]any{"details": map[string]any{"second": 2}})
	s.send(t, data, 102)
	if len(s.accepted) != 0 {
		t.Fatal("data established an offline rig")
	}
	s.send(t, rigReport("NBIRTH", 100, map[string]any{"redcon": 1, "details": map[string]any{"first": 1}}), 103)
	s.send(t, data, 104)
	s.send(t, data, 105)
	m, _ := reportedMetricsFromShadow(s.shadow)
	if m["redcon"] != float64(1) || len(m["details"].(map[string]any)) != 2 || len(s.accepted) != 2 {
		t.Fatalf("data did not merge once: %v", s.shadow)
	}
	death := rigReport("NDEATH", 0, map[string]any{"redcon": 4, "bdSeq": 1})
	death.SparkplugTimestamp = nil
	s.beforeWrite = func() { s.send(t, death, 130) }
	s.send(t, rigReport("NDATA", 120, map[string]any{"redcon": 1}), 121)
	s.send(t, rigReport("NDATA", 135, map[string]any{"redcon": 1}), 136)
	s.send(t, rigReport("NBIRTH", 129, map[string]any{"redcon": 1}), 137)
	if len(s.accepted) != 3 {
		t.Fatal("data or stale birth revived a dead node")
	}
	s.send(t, rigReport("NBIRTH", 140, map[string]any{"redcon": 1}), 141)
	s.send(t, death, 130)
	m, _ = reportedMetricsFromShadow(s.shadow)
	if m["redcon"] != float64(1) || len(s.accepted) != 4 {
		t.Fatal("delayed death superseded newer birth")
	}
}

func TestCloudRigProjectionFailsClosed(t *testing.T) {
	for _, tc := range []struct {
		name     string
		setup    func(*rigShadow)
		attempts int
	}{
		{"missing", func(s *rigShadow) { s.shadow = nil }, 0},
		{"no version", func(s *rigShadow) { delete(s.shadow, "version") }, 0},
		{"read failure", func(s *rigShadow) { s.getErr = errors.New("read") }, 0},
		{"write failure", func(s *rigShadow) { s.updateErr = errors.New("write") }, 1},
		{"contention", func(s *rigShadow) { s.updateErr = &types.ConflictException{} }, 5},
		{"reassignment", func(s *rigShadow) {
			s.beforeWrite = func() { s.shadow["version"] = float64(2); s.things["rig"].Attributes["townId"] = "another-town" }
		}, 1},
	} {
		t.Run(tc.name, func(t *testing.T) {
			s := enrolledRig()
			tc.setup(s)
			_, err := ProjectSparkplugMessage(t.Context(), rigReport("NBIRTH", 100, map[string]any{"redcon": 1}), 102, s)
			if err == nil || s.attempts != tc.attempts || len(s.accepted) != 0 {
				t.Fatalf("err=%v attempts=%d accepted=%d", err, s.attempts, len(s.accepted))
			}
		})
	}
}

func TestNonCloudRigProjectionIsUnchanged(t *testing.T) {
	for _, kind := range []string{"raspi", "local"} {
		s := enrolledRig()
		node := s.things["rig"]
		node.ThingTypeName = ptr(kind)
		s.things["rig"] = node
		client := &s.fakeAWS
		client.getErr = errors.New("unexpected read")
		if _, err := ProjectSparkplugMessage(t.Context(), rigReport("NBIRTH", 100, map[string]any{"redcon": 1}), 102, client); err != nil || len(client.updates) != 2 {
			t.Fatalf("%s changed: err=%v writes=%d", kind, err, len(client.updates))
		}
	}
}
