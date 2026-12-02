package cmd

import (
	"errors"
	"io"

	"github.com/icheer/brain-cli/internal/i18n"

	"github.com/icheer/brain-cli/internal/app"
	"github.com/icheer/brain-cli/internal/exitcode"
	"github.com/icheer/brain-cli/internal/gateway"
)

// exitCodeFor 把网关/传输层错误映射到退出码（DESIGN.md 3.3）。
func exitCodeFor(err error) int {
	var se *gateway.StatusError
	if errors.As(err, &se) {
		switch {
		case se.Status == 401 || se.Status == 403:
			return exitcode.Auth
		case se.Status == 429:
			return exitcode.RateLimit
		default: // 5xx 及其余 4xx 统一归上游错误
			return exitcode.Upstream
		}
	}
	var te *gateway.TimeoutError
	if errors.As(err, &te) {
		return exitcode.Timeout
	}
	return exitcode.Upstream
}

// errorTypeInfo 由网关阶段的原始错误推断机器可读类型与可重试性（--json 的 error.type/retryable）。
// retryable 语义：重新发起同样调用是否可能成功（稍后重试 vs 修改输入/配置）。
func errorTypeInfo(err error) (typ string, retryable bool) {
	var se *gateway.StatusError
	if errors.As(err, &se) {
		switch {
		case se.Status == 401 || se.Status == 403:
			return "auth", false
		case se.Status == 429:
			return "rate_limited", true
		case se.Status == 404, app.IsModelError(se):
			return "model_not_found", false
		case se.Status >= 500:
			return "upstream", true
		default: // 其余 4xx：请求本身非法（含模型不支持的 reasoning_effort 档位）
			return "invalid_request", false
		}
	}
	var ie *gateway.IncompleteStreamError
	if errors.As(err, &ie) {
		return "incomplete", true
	}
	var te *gateway.TimeoutError
	if errors.As(err, &te) {
		return "timeout", true
	}
	return "network", true
}

// errorTypeForCode 按退出码粗分类（无原始错误可依时的兜底，如配置/输入/用法错误）。
func errorTypeForCode(code int) (typ string, retryable bool) {
	switch code {
	case exitcode.Auth:
		return "auth", false
	case exitcode.RateLimit:
		return "rate_limited", true
	case exitcode.Timeout:
		return "timeout", true
	case exitcode.InputTooLarge:
		return "input_too_large", false
	case exitcode.ConfigMissing:
		return "config_missing", false
	case exitcode.Interrupt:
		return "interrupted", false
	case exitcode.Usage:
		return "usage", false
	default:
		return "upstream", true
	}
}

// 数值型 flag 的取值范围（DESIGN.md 第 0 节「数值参数钳制」）。
const (
	maxTimeoutSeconds  = 86400   // --timeout：24h，再大没有宿主的 Bash 会等
	maxRounds          = 20      // --rounds：每轮每席位一次付费调用
	maxOutputTokens    = 1000000 // --max-output-tokens：远高于现有模型的输出上限
	maxInputBytesLimit = 1 << 30 // --max-input-bytes：1 GiB，输入本就整段读入内存
)

// checkIntRange 校验数值型 flag：越界返回 usage 错误（exit 1），min/max 写进诊断便于改错。
// 0 值是否合法由各 flag 的 min 决定（多数 flag 以 0 表示「未设、用 config」）。
func checkIntRange(stderr io.Writer, flag string, v int64, min, max int64) error {
	if v < min || v > max {
		if min == max {
			return exitcode.Fail(stderr, exitcode.Usage, "%s",
				i18n.Tf("%s 只能为 %d（当前 %d）", "%s only accepts %d (got %d)", flag, min, v))
		}
		return exitcode.Fail(stderr, exitcode.Usage, "%s",
			i18n.Tf("%s 应为 %d–%d 的整数（当前 %d）", "%s must be an integer between %d and %d (got %d)", flag, min, max, v))
	}
	return nil
}
