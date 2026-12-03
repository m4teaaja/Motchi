package release_test

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"reflect"
	"strconv"
	"strings"
	"testing"
	"time"

	policy "github.com/m4teaaja/Motchi/release/policy"
)

func propose(t *testing.T, s policy.Store, n int64) error {
	c := custom(t)
	c.Promotion = n
	r := roles(n)
	expiry := qaNow.Add(time.Hour)
	_, app, _ := assignmentDescriptor(identity(), r, c, expiry)
	return s.AcceptApplicable(context.Background(), policy.Test, r, identity(), c, app, expiry)
}

// Each child inherits only a disposable working directory as its fixture location.
func TestS05StoreChild(t *testing.T) {
	mode := os.Getenv("MOTCHI_S05_CHILD")
	if mode == "" {
		t.Skip("subprocess fixture")
	}
	s, _ := newStore(t)
	dir, err := os.Getwd()
	must(t, err)
	s.Path = filepath.Join(dir, "trust", "state.json")
	switch mode {
	case "restart":
		expected := fixture(t, filepath.Join(dir, "expected.json"))
		st, err := s.Snapshot(context.Background())
		must(t, err)
		var want policy.State
		must(t, json.Unmarshal(expected, &want))
		if !reflect.DeepEqual(st, want) {
			t.Fatal("reopened floors differ from serial reference")
		}
		before := fixture(t, s.Path)
		if err := propose(t, s, 1); !errors.Is(err, policy.ErrRollback) {
			t.Fatalf("lower transition: %v", err)
		}
		unchanged(t, s, before)
	case "interrupt":
		calls := 0
		s.Clock = clockFunc(func() time.Time {
			calls++
			if calls == 2 {
				fmt.Println("post-flush")
				var token [1]byte
				_, err := io.ReadFull(os.Stdin, token[:])
				t.Fatalf("interrupted writer unexpectedly resumed: %v", err)
			}
			return qaNow
		})
		t.Fatalf("missed publication barrier: %v", propose(t, s, 2))
	case "commit":
		must(t, propose(t, s, 1))
	case "race":
		n, err := strconv.ParseInt(os.Getenv("MOTCHI_S05_ORDINAL"), 10, 64)
		must(t, err)
		var token [1]byte
		_, err = io.ReadFull(os.Stdin, token[:])
		must(t, err)
		err = propose(t, s, n)
		if err != nil && (n == 16 || !errors.Is(err, policy.ErrRollback)) {
			t.Fatal(err)
		}
	default:
		t.Fatalf("unknown fixture %q", mode)
	}
}

func storeChild(ctx context.Context, s policy.Store, mode string) *exec.Cmd {
	cmd := exec.CommandContext(ctx, os.Args[0], "-test.run=^TestS05StoreChild$")
	cmd.Dir = filepath.Dir(filepath.Dir(s.Path))
	cmd.Env = append(os.Environ(), "MOTCHI_S05_CHILD="+mode)
	return cmd
}

func TestS05ProcessFloors(t *testing.T) {
	s, _ := newStore(t)
	enroll(t, s)
	reference, _ := newStore(t)
	enroll(t, reference)
	must(t, propose(t, reference, 16))
	want := fixture(t, reference.Path)
	ctx, cancel := context.WithTimeout(context.Background(), s.Timeout)
	defer cancel()
	type writer struct {
		cmd  *exec.Cmd
		gate io.WriteCloser
		log  bytes.Buffer
	}
	var writers [16]writer
	for i := range writers {
		w := &writers[i]
		w.cmd = storeChild(ctx, s, "race")
		w.cmd.Env = append(w.cmd.Env, fmt.Sprintf("MOTCHI_S05_ORDINAL=%d", i+1))
		w.cmd.Stdout, w.cmd.Stderr = &w.log, &w.log
		var err error
		w.gate, err = w.cmd.StdinPipe()
		must(t, err)
		must(t, w.cmd.Start())
	}
	for i := range writers {
		w := &writers[i]
		_, err := w.gate.Write([]byte{1})
		must(t, err)
		must(t, w.gate.Close())
	}
	for i := range writers {
		w := &writers[i]
		if err := w.cmd.Wait(); err != nil {
			t.Fatalf("writer %d: %v %s", i+1, err, w.log.String())
		}
	}
	if !bytes.Equal(fixture(t, s.Path), want) {
		t.Fatal("final bytes differ from serial maximum")
	}
	t.Logf("16 processes, final SHA-256 %s", policy.Digest(want))
	must(t, os.WriteFile(filepath.Join(filepath.Dir(filepath.Dir(s.Path)), "expected.json"), want, 0600))
	cmd := storeChild(ctx, s, "restart")
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("restart: %v %s", err, out)
	}
}

func TestS05PostFlushContention(t *testing.T) {
	s, _ := newStore(t)
	enroll(t, s)
	before := fixture(t, s.Path)
	ctx, cancel := context.WithTimeout(context.Background(), s.Timeout)
	defer cancel()
	cmd := storeChild(ctx, s, "interrupt")
	gate, err := cmd.StdinPipe()
	must(t, err)
	defer gate.Close()
	out, err := cmd.StdoutPipe()
	must(t, err)
	must(t, cmd.Start())
	defer func() {
		if cmd.ProcessState == nil {
			cmd.Process.Kill()
			cmd.Wait()
		}
	}()
	line, err := bufio.NewReader(out).ReadString('\n')
	must(t, err)
	if strings.TrimSpace(line) != "post-flush" {
		t.Fatalf("unexpected barrier %q", line)
	}
	held := s
	held.Timeout = 200 * time.Millisecond
	started := time.Now()
	err = propose(t, held, 1)
	elapsed := time.Since(started)
	if !errors.Is(err, policy.ErrStateTimeout) || elapsed < held.Timeout || elapsed > 2*time.Second {
		t.Fatalf("contender: %v after %s", err, elapsed)
	}
	unchanged(t, s, before)
	must(t, cmd.Process.Kill())
	var killed *exec.ExitError
	if err := cmd.Wait(); !errors.As(err, &killed) || ctx.Err() != nil {
		t.Fatalf("writer exit: %v", err)
	}
	unchanged(t, s, before)
	recover := storeChild(ctx, s, "commit")
	if out, err := recover.CombinedOutput(); err != nil {
		t.Fatalf("recovery: %v %s", err, out)
	}
	st, err := s.Snapshot(ctx)
	must(t, err)
	if st.Applicable[policy.Dev].Promotion != 1 {
		t.Fatal("recovery commit missing")
	}
	t.Logf("timeout %s, committed SHA-256 before/after kill %s, recovered %s", elapsed, policy.Digest(before), policy.Digest(fixture(t, s.Path)))
}
