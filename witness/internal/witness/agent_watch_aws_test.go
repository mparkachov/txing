package witness

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"reflect"
	"sync"
	"testing"
	"time"

	"github.com/aws/aws-sdk-go-v2/aws"
	"github.com/aws/aws-sdk-go-v2/credentials"
	"github.com/aws/aws-sdk-go-v2/service/iotdataplane"
	"github.com/aws/aws-sdk-go-v2/service/lambdamicrovms"
	"github.com/aws/aws-sdk-go-v2/service/scheduler"
)

func TestAgentWatchSDKRequests(t *testing.T) {
	var mutex sync.Mutex
	var operations []string
	run := WatchRun{Source: AgentWatchSource, ThingName: "tbot-test", RunID: "run-1", ActivationID: "activation-1"}
	server := httptest.NewServer(http.HandlerFunc(func(rw http.ResponseWriter, r *http.Request) {
		mutex.Lock()
		defer mutex.Unlock()
		rw.Header().Set("Content-Type", "application/json")
		if r.Header.Get("Authorization") == "" {
			t.Error("SDK request was unsigned")
		}
		switch {
		case r.URL.Path == "/things/tbot-test/shadow" && r.Method == "GET" && r.URL.Query().Get("name") == "agent":
			operations = append(operations, "shadow")
			rw.Write(watchBody("stopping", "vm-1", 200, 3100))
		case r.URL.Path == "/2025-09-09/microvms/vm-1" && r.Method == "GET":
			operations = append(operations, "vm")
			fmt.Fprintf(rw, `{"microvmId":"vm-1","imageArn":%q,"state":"RUNNING"}`, testWatchImage)
		case r.URL.Path == "/2025-09-09/microvms/vm-1" && r.Method == "DELETE":
			operations = append(operations, "terminate")
			fmt.Fprint(rw, "{}")
		case r.Method == "POST" && len(r.URL.Path) > len("/schedules/") && r.URL.Path[:len("/schedules/")] == "/schedules/":
			operations = append(operations, r.URL.Path)
			var request struct {
				ActionAfterCompletion string `json:"ActionAfterCompletion"`
				Target                struct {
					Input string `json:"Input"`
				} `json:"Target"`
			}
			var scheduled WatchRun
			if err := json.NewDecoder(r.Body).Decode(&request); err != nil || request.ActionAfterCompletion != "DELETE" ||
				json.Unmarshal([]byte(request.Target.Input), &scheduled) != nil || scheduled != run {
				t.Errorf("invalid one-time watch request: %+v", request)
			}
			fmt.Fprint(rw, `{"ScheduleArn":"schedule"}`)
		default:
			t.Errorf("unexpected API request: %s %s", r.Method, r.URL)
			http.Error(rw, "unexpected", 400)
		}
	}))
	defer server.Close()
	cfg := aws.Config{Region: "eu-central-1", Credentials: credentials.NewStaticCredentialsProvider("test-key", "test-secret", ""), HTTPClient: server.Client(), RetryMaxAttempts: 1}
	c := &AWSClient{
		iotData:       iotdataplane.NewFromConfig(cfg, func(o *iotdataplane.Options) { o.BaseEndpoint = aws.String(server.URL) }),
		microvms:      lambdamicrovms.NewFromConfig(cfg, func(o *lambdamicrovms.Options) { o.BaseEndpoint = aws.String(server.URL) }),
		scheduler:     scheduler.NewFromConfig(cfg, func(o *scheduler.Options) { o.BaseEndpoint = aws.String(server.URL) }),
		watchSchedule: WatchScheduleTarget{Group: "watch-group", RoleARN: "schedule-role", FunctionARN: "function", FailureQueueARN: "failure-queue"},
	}
	w := AgentWatcher{AWS: c, Image: testWatchImage, Now: func() time.Time { return time.Unix(320, 0) }}
	status, err := w.checkRun(context.Background(), run)
	if err != nil || status != "watch-termination-requested" || !reflect.DeepEqual(operations, []string{"shadow", "vm", "shadow", "terminate"}) {
		t.Fatalf("%v %v %v", status, err, operations)
	}
	due := time.Now().Add(2 * time.Minute)
	if err := c.ScheduleAgentWatch(context.Background(), run, due); err != nil {
		t.Fatal(err)
	}
	if err := c.ScheduleAgentWatch(context.Background(), run, due); err != nil {
		t.Fatal(err)
	}
	if len(operations) != 6 || operations[4] != operations[5] {
		t.Fatalf("schedule identity changed on replay: %v", operations)
	}
}
