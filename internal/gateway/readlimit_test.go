package gateway

import (
	"math"
	"strings"
	"testing"
)

// ReadAllLimited：恰好 limit 字节原样读全；多一字节由调用方以 len > limit 识别；
// limit 取 int64 最大值时 limit+1 不得溢出成负数（issue #8：溢出后静默读成空）。
func TestReadAllLimited(t *testing.T) {
	for _, c := range []struct {
		name  string
		limit int64
		in    string
		want  int
	}{
		{"恰好上限", 10, strings.Repeat("a", 10), 10},
		{"超上限一字节（读出 limit+1）", 10, strings.Repeat("a", 40), 11},
		{"int64 最大值不溢出", math.MaxInt64, "SECRET_STDIN_TEXT", 17},
		{"int64 最大值-1 不溢出", math.MaxInt64 - 1, "SECRET_STDIN_TEXT", 17},
	} {
		data, err := ReadAllLimited(strings.NewReader(c.in), c.limit)
		if err != nil || len(data) != c.want {
			t.Errorf("%s: got len=%d err=%v, want len=%d", c.name, len(data), err, c.want)
		}
	}
}
