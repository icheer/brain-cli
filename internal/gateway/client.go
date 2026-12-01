package gateway

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"regexp"
	"sort"
	"strconv"
	"strings"
	"time"
	"unicode/utf8"

	"github.com/icheer/brain-cli/internal/i18n"
)

// UserAgent 由 cmd 层在启动时注入实际版本（默认 dev）。
var UserAgent = "brain/dev"

var reOpenAIVersionSuffix = regexp.MustCompile(`/(?:v\d+|v\d+beta/openai)$`)

// OpenAIBase 把 base_url 归一到「已含版本段」形态（智能拼接）：末尾 /v<数字>
// （或 Gemini 兼容端点 /v1beta/openai）可写可不写——写了不重复拼，没写补 /v1。
func OpenAIBase(base string) string {
	base = strings.TrimRight(strings.TrimSpace(base), "/")
	if base == "" {
		return ""
	}
	if reOpenAIVersionSuffix.MatchString(base) {
		return base
	}
	return base + "/v1"
}

var sharedTransport = func() *http.Transport {
	if dt, ok := http.DefaultTransport.(*http.Transport); ok {
		tr := dt.Clone()
		tr.MaxIdleConns = 64
		tr.MaxIdleConnsPerHost = 16
		tr.TLSHandshakeTimeout = 10 * time.Second
		return tr
	}
	return &http.Transport{
		Proxy:               http.ProxyFromEnvironment,
		MaxIdleConns:        64,
		MaxIdleConnsPerHost: 16,
		TLSHandshakeTimeout: 10 * time.Second,
		IdleConnTimeout:     90 * time.Second,
	}
}()

// NewHTTPClient 构造复用全局连接池的 HTTP 客户端：调大单域名并发空闲连接上限（默认仅 2），
// 支撑 compare/council 同网关并发采样与多轮连接复用，并限制 TLS 握手超时防死挂。
func NewHTTPClient(timeout time.Duration) *http.Client {
	return &http.Client{
		Timeout:   timeout,
		Transport: sharedTransport,
	}
}

// Client 是网关最小 HTTP 客户端。
type Client struct {
	HTTP    *http.Client
	BaseURL string // 形如 https://gw.example.com/v1
	APIKey  string
	// AllowIncomplete 为 true 时不把「有正文但无 finish_reason」的流判为失败
	// （config.yaml 的 require_finish_reason: false；缺省 false = 严格）。
	AllowIncomplete bool
}

// New 构造客户端；timeout 作为兜底（请求生命周期上限），
// 重试/故障转移的总预算由调用方通过 ctx deadline 控制。
func New(baseURL, apiKey string, timeout time.Duration) *Client {
	return &Client{
		HTTP:    NewHTTPClient(timeout),
		BaseURL: OpenAIBase(baseURL),
		APIKey:  apiKey,
	}
}

// StatusError 表示网关返回了非 2xx 响应。
type StatusError struct {
	Status     int
	Body       string        // 截断后的响应体片段，便于诊断
	RetryAfter time.Duration // 429 时来自 Retry-After 头（0 表示无）
}

func (e *StatusError) Error() string {
	return i18n.Tf("网关返回 HTTP %d: %s", "gateway returned HTTP %d: %s", e.Status, e.Body)
}

// IncompleteStreamError 流在收到正文/思维链后结束，却始终没有带非空 finish_reason 的终止块。
// one-api / new-api 在上游断流后仍会体面收尾（补 [DONE]，new-api 还合成 usage 块），
// 传输层因此毫无异常——只有缺 finish_reason 能识破（DESIGN.md 第 0 节「流终止判定」）。
type IncompleteStreamError struct {
	End   string // eof=连接直接结束；done=收到 [DONE]（中转站会补发，不构成完整性证据）
	Chars int    // 中断前已收到的正文字符数
}

func (e *IncompleteStreamError) Error() string {
	return i18n.Tf("流在没有 finish_reason 的情况下结束（%s，已收到 %d 字符）——回答可能被截断；网关确实不发 finish_reason 时可显式配置 brain config set require_finish_reason false",
		"stream ended without finish_reason (%s, %d chars received) - the answer may be truncated; if your gateway never sends finish_reason, declare it explicitly: brain config set require_finish_reason false",
		e.End, e.Chars)
}

// TimeoutError 传输层超时（区别于 SIGINT 中断，对应 exit 4）。
// Err 是超时原因。Error() 对 nil 容错：compare/council 直接调用 Error()，
// 任何构造点漏填原因都不应让进程 panic（exit 2、--json 输出残缺）。
type TimeoutError struct{ Err error }

func (e *TimeoutError) Error() string {
	msg := i18n.T("请求超时", "request timeout")
	if e.Err == nil {
		return msg
	}
	return msg + ": " + e.Err.Error()
}
func (e *TimeoutError) Unwrap() error { return e.Err }

// ListModels 拉取 /v1/models，返回排序后的模型 ID 列表。
func (c *Client) ListModels(ctx context.Context) ([]string, error) {
	var out ModelsResponse
	if err := c.do(ctx, http.MethodGet, "/models", nil, &out); err != nil {
		return nil, err
	}
	ids := make([]string, 0, len(out.Data))
	for _, m := range out.Data {
		ids = append(ids, m.ID)
	}
	sort.Strings(ids)
	return ids, nil
}

func (c *Client) do(ctx context.Context, method, path string, body, out any) error {
	var rd io.Reader
	if body != nil {
		b, err := json.Marshal(body)
		if err != nil {
			return fmt.Errorf("%s: %w", i18n.T("序列化请求失败", "failed to marshal request"), err)
		}
		rd = bytes.NewReader(b)
	}
	req, err := http.NewRequestWithContext(ctx, method, c.BaseURL+path, rd)
	if err != nil {
		return fmt.Errorf("%s: %w", i18n.T("构造请求失败", "failed to build request"), err)
	}
	req.Header.Set("Authorization", "Bearer "+c.APIKey)
	req.Header.Set("User-Agent", UserAgent)
	req.Header.Set("Accept", "application/json")
	if body != nil {
		req.Header.Set("Content-Type", "application/json")
	}

	resp, err := c.HTTP.Do(req)
	if err != nil {
		// 归一传输层错误：超时可辨识（exit 4），其余网络错误 exit 5
		if IsTimeout(err) {
			return &TimeoutError{Err: err}
		}
		return fmt.Errorf("%s: %w", i18n.T("网络错误", "network error"), err)
	}
	defer resp.Body.Close()

	data, err := ReadAllLimited(resp.Body, 1<<20)
	if err != nil {
		return fmt.Errorf("%s: %w", i18n.T("读取响应失败", "failed to read response"), err)
	}
	if len(data) > 1<<20 {
		// 读满上限即止会把超限响应的前缀当成完整响应（issue #6）；错误体只截片段展示，成功体必须完整
		return fmt.Errorf("%s", i18n.T("网关响应超过 1 MiB 上限", "gateway response exceeds the 1 MiB limit"))
	}
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return &StatusError{Status: resp.StatusCode, Body: Truncate(string(data), 400), RetryAfter: RetryAfter(resp)}
	}
	if out != nil {
		if err := json.Unmarshal(data, out); err != nil {
			return fmt.Errorf("%s: %w（%s: %s）", i18n.T("解析网关响应失败", "failed to parse gateway response"), err, i18n.T("响应片段", "response snippet"), Truncate(string(data), 200))
		}
	}
	return nil
}

// RetryAfter 解析 Retry-After 头（秒数或 HTTP 日期；非法返回 0）。
func RetryAfter(resp *http.Response) time.Duration {
	v := strings.TrimSpace(resp.Header.Get("Retry-After"))
	if v == "" {
		return 0
	}
	if secs, err := strconv.Atoi(v); err == nil && secs >= 0 {
		return time.Duration(secs) * time.Second
	}
	if t, err := http.ParseTime(v); err == nil {
		if d := time.Until(t); d > 0 {
			return d
		}
	}
	return 0
}

// IsTimeout 判定传输层超时（net.Error 超时或 ctx deadline；不含主动取消 context.Canceled）。
func IsTimeout(err error) bool {
	var ne net.Error
	if errors.As(err, &ne) && ne.Timeout() {
		return true
	}
	return errors.Is(err, context.DeadlineExceeded)
}

// Truncate 按字节上限截断字符串，并严格对齐 UTF-8 字符边界（绝不切碎多字节汉字/emoji）；
// 同时清理潜在非法 UTF-8 字节，防止污染 stderr 或 --json。
func Truncate(s string, maxBytes int) string {
	if maxBytes <= 0 {
		return ""
	}
	s = strings.ToValidUTF8(s, "")
	if len(s) <= maxBytes {
		return s
	}
	cut := maxBytes
	for cut > 0 && !utf8.RuneStart(s[cut]) {
		cut--
	}
	return s[:cut] + "…"
}

// OneLine 折叠换行并按 UTF-8 字符边界截断，供单行日志与 JSON 错误摘要使用。
func OneLine(s string, maxBytes int) string {
	s = strings.ReplaceAll(strings.ReplaceAll(strings.TrimSpace(s), "\r\n", " "), "\n", " ")
	return Truncate(s, maxBytes)
}
