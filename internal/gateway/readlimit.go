package gateway

import (
	"io"
	"math"
)

// ReadAllLimited 读到 limit+1 字节即止，返回读到的全部字节；调用方以 len(data) > limit 判超限。
// 不直接写 io.ReadAll(io.LimitReader(r, limit+1))：limit 取 int64 最大值时 limit+1 溢出为负，
// LimitReader 立刻 EOF、静默读成空（issue #8）。
func ReadAllLimited(r io.Reader, limit int64) ([]byte, error) {
	n := limit + 1
	if n <= 0 {
		n = math.MaxInt64
	}
	return io.ReadAll(io.LimitReader(r, n))
}
