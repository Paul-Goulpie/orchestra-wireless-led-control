package main

// Gateway logs, read from journald with journalctl.

import (
	"bufio"
	"context"
	"encoding/json"
	"os/exec"
	"regexp"
	"strconv"
	"strings"
)

const gatewayUnit = "orchgateway.service"

// LogSource provides gateway log entries (journald, or the demo simulator)
type LogSource interface {
	Recent(ctx context.Context, lines int) ([]LogEntry, error)
	Follow(ctx context.Context, fn func(LogEntry)) error
}

type journalLogs struct{}

func (journalLogs) Recent(ctx context.Context, lines int) ([]LogEntry, error) {
	return RecentLogs(ctx, lines)
}
func (journalLogs) Follow(ctx context.Context, fn func(LogEntry)) error { return FollowLogs(ctx, fn) }

type LogEntry struct {
	Time  int64  `json:"t"`     // Unix time, milliseconds
	Level string `json:"level"` // DBG, INF, WRN, ERR
	Msg   string `json:"msg"`
}

// "[17:44:02.123] [INF] message" as printed by the gateway
var gwLogLine = regexp.MustCompile(`^\[\d\d:\d\d:\d\d\.\d{3}\] \[(DBG|INF|WRN|ERR)\] ?(.*)$`)

func priorityLevel(p string) string {
	switch p {
	case "0", "1", "2", "3":
		return "ERR"
	case "4":
		return "WRN"
	case "7":
		return "DBG"
	}
	return "INF"
}

// journalMessage decodes MESSAGE, a string or (non UTF-8 text) a byte array
func journalMessage(raw json.RawMessage) string {
	var s string
	if json.Unmarshal(raw, &s) == nil {
		return s
	}
	var b []byte
	var arr []int
	if json.Unmarshal(raw, &arr) == nil {
		for _, v := range arr {
			b = append(b, byte(v))
		}
		return strings.ToValidUTF8(string(b), "?")
	}
	return ""
}

func parseJournalLine(line []byte) (LogEntry, bool) {
	var rec map[string]json.RawMessage
	if json.Unmarshal(line, &rec) != nil {
		return LogEntry{}, false
	}
	var ts, prio string
	json.Unmarshal(rec["__REALTIME_TIMESTAMP"], &ts)
	json.Unmarshal(rec["PRIORITY"], &prio)
	us, _ := strconv.ParseInt(ts, 10, 64)
	e := LogEntry{Time: us / 1000, Level: priorityLevel(prio), Msg: journalMessage(rec["MESSAGE"])}
	if m := gwLogLine.FindStringSubmatch(e.Msg); m != nil {
		e.Level, e.Msg = m[1], m[2]
	}
	return e, true
}

func journalctl(ctx context.Context, follow bool, lines int) *exec.Cmd {
	args := []string{"-u", gatewayUnit, "-o", "json", "--no-pager", "-n", strconv.Itoa(lines)}
	if follow {
		args = append(args, "-f")
	}
	return exec.CommandContext(ctx, "journalctl", args...)
}

// RecentLogs returns the last `lines` entries.
func RecentLogs(ctx context.Context, lines int) ([]LogEntry, error) {
	out, err := journalctl(ctx, false, lines).Output()
	if err != nil {
		return nil, err
	}
	entries := []LogEntry{}
	sc := bufio.NewScanner(strings.NewReader(string(out)))
	sc.Buffer(make([]byte, 64*1024), 1024*1024)
	for sc.Scan() {
		if e, ok := parseJournalLine(sc.Bytes()); ok {
			entries = append(entries, e)
		}
	}
	return entries, nil
}

// FollowLogs calls fn for each new entry until ctx is done.
func FollowLogs(ctx context.Context, fn func(LogEntry)) error {
	cmd := journalctl(ctx, true, 0)
	out, err := cmd.StdoutPipe()
	if err != nil {
		return err
	}
	if err := cmd.Start(); err != nil {
		return err
	}
	sc := bufio.NewScanner(out)
	sc.Buffer(make([]byte, 64*1024), 1024*1024)
	for sc.Scan() {
		if e, ok := parseJournalLine(sc.Bytes()); ok {
			fn(e)
		}
	}
	return cmd.Wait()
}
