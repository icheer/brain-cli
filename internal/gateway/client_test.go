package gateway

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
	"unicode/utf8"
)

// emitSSE 向响应写一个 SSE data 事件并立即 flush。
func emitSSE(w http.ResponseWriter, v any) {
	b, _ := json.Marshal(v)
	fmt.Fprintf(w, "data: %s\n\n", b)
	if fl, ok := w.(http.Flusher); ok {
		fl.Flush()
	}
}

// sseChat 返回一段标准成功流：thinking + 两个 content 增量 + finish + usage + DONE。
func sseChat(w http.ResponseWriter) {
	w.Header().Set("Content-Type", "text/event-stream")
	w.WriteHeader(http.StatusOK)
	fmt.Fprint(w, ": keep-alive\n\n")
	emitSSE(w, map[string]any{"choices": []any{map[string]any{"delta": map[string]any{"reasoning_content": "思考"}}}})
	emitSSE(w, map[string]any{"choices": []any{map[string]any{"delta": map[string]any{"content": "你"}}}})
	emitSSE(w, map[string]any{"choices": []any{map[string]any{"delta": map[string]any{"content": "好"}}}})
	emitSSE(w, map[string]any{"choices": []any{map[string]any{"delta": map[string]any{}, "finish_reason": "stop"}}})
	emitSSE(w, map[string]any{"choices": []any{}, "usage": map[string]any{"prompt_tokens": 5, "completion_tokens": 2, "total_tokens": 7}})
	fmt.Fprint(w, "data: [DONE]\n\n")
}

func TestChatCompletionStreamSuccess(t *testing.T) {
	var gotAuth, gotModel string
	var streamFlag any
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		gotAuth = r.Header.Get("Authorization")
		var req map[string]any
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Errorf("解析请求: %v", err)
		}
		gotModel, _ = req["model"].(string)
		streamFlag = req["stream"]
		sseChat(w)
	}))
	defer srv.Close()

	var contentChars, reasoningChars int
	c := New(srv.URL, "test-key", 5*time.Second)
	res, err := c.ChatCompletionStream(context.Background(),
		ChatRequest{Model: "m-a", Messages: []Message{{Role: "user", Content: "hi"}}},
		func(content, reasoning string) {
			contentChars += len(content)
			reasoningChars += len(reasoning)
		})
	if err != nil {
		t.Fatal(err)
	}
	if gotAuth != "Bearer test-key" {
		t.Fatalf("Authorization: %q", gotAuth)
	}
	if gotModel != "m-a" || streamFlag != true {
		t.Fatalf("请求体不符: model=%q stream=%v", gotModel, streamFlag)
	}
	if res.Content != "你好" || res.Thinking != "思考" || res.FinishReason != "stop" {
		t.Fatalf("累积结果不符: %+v", res)
	}
	if res.Usage == nil || res.Usage.TotalTokens != 7 {
		t.Fatalf("usage: %+v", res.Usage)
	}
	if contentChars != len("你好") || reasoningChars != len("思考") {
		t.Fatalf("增量回调计数: %d/%d", contentChars, reasoningChars)
	}
}

func TestStreamStatusError(t *testing.T) {
	// 401 无 Retry-After
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.WriteHeader(401)
		_, _ = w.Write([]byte(`{"error":{"message":"bad key"}}`))
	}))
	c := New(srv.URL, "k", 5*time.Second)
	_, err := c.ChatCompletionStream(context.Background(), ChatRequest{Model: "m"}, nil)
	srv.Close()
	var se *StatusError
	if !errors.As(err, &se) || se.Status != 401 || se.RetryAfter != 0 {
		t.Fatalf("401 应得 StatusError: %v", err)
	}

	// 429 带 Retry-After: 2
	srv2 := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Retry-After", "2")
		w.WriteHeader(429)
		_, _ = w.Write([]byte(`{"error":{"message":"rate limit"}}`))
	}))
	defer srv2.Close()
	c2 := New(srv2.URL, "k", 5*time.Second)
	_, err = c2.ChatCompletionStream(context.Background(), ChatRequest{Model: "m"}, nil)
	if !errors.As(err, &se) || se.Status != 429 || se.RetryAfter != 2*time.Second {
		t.Fatalf("429 应携带 Retry-After=2s: %v", err)
	}
}

func TestStreamMidTimeout(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		emitSSE(w, map[string]any{"choices": []any{map[string]any{"delta": map[string]any{"content": "半"}}}})
		time.Sleep(1 * time.Second)
		emitSSE(w, map[string]any{"choices": []any{map[string]any{"delta": map[string]any{"content": "截"}}}})
	}))
	defer srv.Close()

	ctx, cancel := context.WithTimeout(context.Background(), 100*time.Millisecond)
	defer cancel()
	c := New(srv.URL, "k", 5*time.Second)
	_, err := c.ChatCompletionStream(ctx, ChatRequest{Model: "m"}, nil)
	var te *TimeoutError
	if !errors.As(err, &te) {
		t.Fatalf("中途超时应得 TimeoutError，得到 %v", err)
	}
}

func TestStreamEmptyBody(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		fmt.Fprint(w, "data: [DONE]\n\n")
	}))
	defer srv.Close()
	c := New(srv.URL, "k", 5*time.Second)
	if _, err := c.ChatCompletionStream(context.Background(), ChatRequest{Model: "m"}, nil); err == nil {
		t.Fatal("空流应报错")
	}
}

func TestListModels(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		_, _ = w.Write([]byte(`{"data":[{"id":"b"},{"id":"a"},{"id":"c"}]}`))
	}))
	defer srv.Close()

	c := New(srv.URL, "k", 5*time.Second)
	ids, err := c.ListModels(context.Background())
	if err != nil {
		t.Fatal(err)
	}
	if len(ids) != 3 || ids[0] != "a" || ids[2] != "c" {
		t.Fatalf("应排序返回，得到 %v", ids)
	}
}

// 响应体上限（issue #6）：读满上限即止不得把超限响应的前缀当成完整列表。
func TestListModelsResponseLimit(t *testing.T) {
	const limit = 1 << 20
	for _, c := range []struct {
		name  string
		extra int // 恰好上限之外的填充字节（非法 JSON，前缀本身合法）
		ok    bool
	}{
		{"恰好 1 MiB", 0, true},
		{"1 MiB + 1", 1, false},
	} {
		srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
			body := `{"data":[{"id":"a"}]}` + strings.Repeat(" ", limit-len(`{"data":[{"id":"a"}]}`)+c.extra)
			_, _ = w.Write([]byte(body))
		}))
		c2 := New(srv.URL, "k", 5*time.Second)
		_, err := c2.ListModels(context.Background())
		srv.Close()
		if c.ok && err != nil {
			t.Errorf("%s: 应成功，得到 %v", c.name, err)
		}
		if !c.ok && (err == nil || !strings.Contains(err.Error(), "1 MiB")) {
			t.Errorf("%s: 超限应显式报错，得到 %v", c.name, err)
		}
	}
}

// 真实网关行为：HTTP 200 但错误藏在 SSE data 事件里，应转为 StatusError 参与分类。
func TestStreamErrorEvent(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		fmt.Fprint(w, "data: {\"error\":{\"message\":\"Requested entity was not found.\",\"type\":\"upstream_api_error\",\"code\":404}}\n\n")
		fmt.Fprint(w, "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":22,\"completion_tokens\":0,\"total_tokens\":22}}\n\n")
		fmt.Fprint(w, "data: [DONE]\n\n")
	}))
	defer srv.Close()

	c := New(srv.URL, "k", 5*time.Second)
	_, err := c.ChatCompletionStream(context.Background(), ChatRequest{Model: "m"}, nil)
	var se *StatusError
	if !errors.As(err, &se) || se.Status != 404 || !strings.Contains(se.Body, "not found") {
		t.Fatalf("流内 error 事件应映射 404 StatusError，得到 %v", err)
	}
}

func TestStreamErrorEventStringModelNotFoundAndPlainJSON(t *testing.T) {
	// 流内 code="model_not_found"（中文消息无英文 model 词）：直映 404 且 Body 保留 code
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		fmt.Fprint(w, "data: {\"error\":{\"message\":\"当前分组无可用渠道\",\"type\":\"one_api_error\",\"code\":\"model_not_found\"}}\n\n")
		fmt.Fprint(w, "data: [DONE]\n\n")
	}))
	defer srv.Close()

	c := New(srv.URL, "k", 5*time.Second)
	_, err := c.ChatCompletionStream(context.Background(), ChatRequest{Model: "m"}, nil)
	var se *StatusError
	if !errors.As(err, &se) || se.Status != 404 || !strings.Contains(se.Body, "model_not_found") {
		t.Fatalf("字符串 model_not_found 应映射 404 且保留 code，得到 %v", err)
	}

	// 脏网关 HTTP 200 直接返回非 SSE 的纯 JSON error 体
	srv2 := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		w.WriteHeader(200)
		fmt.Fprint(w, `{"error":{"message":"Invalid token","type":"authentication_error","code":401}}`)
	}))
	defer srv2.Close()

	c2 := New(srv2.URL, "k", 5*time.Second)
	_, err = c2.ChatCompletionStream(context.Background(), ChatRequest{Model: "m"}, nil)
	if !errors.As(err, &se) || se.Status != 401 || !strings.Contains(se.Body, "Invalid token") {
		t.Fatalf("HTTP 200 纯 JSON error 应归一为 StatusError(401)，得到 %v", err)
	}
}

func TestStreamOpenRouterReasoningDelta(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		emitSSE(w, map[string]any{"choices": []any{map[string]any{"delta": map[string]any{"reasoning": "先推演"}}}})
		emitSSE(w, map[string]any{"choices": []any{map[string]any{"delta": map[string]any{"reasoning": "再收敛"}}}})
		emitSSE(w, map[string]any{"choices": []any{map[string]any{"delta": map[string]any{"content": "结论"}}}})
		emitSSE(w, map[string]any{"choices": []any{map[string]any{"delta": map[string]any{}, "finish_reason": "stop"}}})
		fmt.Fprint(w, "data: [DONE]\n\n")
	}))
	defer srv.Close()

	var gotReasoning string
	c := New(srv.URL, "k", 5*time.Second)
	res, err := c.ChatCompletionStream(context.Background(), ChatRequest{Model: "m"},
		func(_, reasoning string) { gotReasoning += reasoning })
	if err != nil {
		t.Fatal(err)
	}
	if res.Thinking != "先推演再收敛" || gotReasoning != "先推演再收敛" || res.Content != "结论" {
		t.Fatalf("OpenRouter delta.reasoning 累积不符: %+v callback=%q", res, gotReasoning)
	}
}

func TestTruncateAndOneLineUTF8Boundary(t *testing.T) {
	s := "网关通道不可用：请检查配置"
	for limit := 1; limit <= len(s)+3; limit++ {
		got := Truncate(s, limit)
		if !utf8.ValidString(got) {
			t.Fatalf("limit=%d 截出了非法 UTF-8: %q", limit, got)
		}
	}
	// 含非法字节与换行时同样保证合法单行 UTF-8
	dirty := "第一行\r\n第二行" + string([]byte{0xff, 0xfe}) + "尾部汉字"
	clean := OneLine(dirty, 16)
	if !utf8.ValidString(clean) || strings.Contains(clean, "\n") {
		t.Fatalf("OneLine 未清理非法字节或换行: %q", clean)
	}
}

func TestOpenAIBaseJoin(t *testing.T) {
	for in, want := range map[string]string{
		"https://api.openai.com":                                   "https://api.openai.com/v1",
		"https://api.openai.com/":                                  "https://api.openai.com/v1",
		"https://api.openai.com/v1":                                "https://api.openai.com/v1",
		"https://open.bigmodel.cn/api/paas/v4":                     "https://open.bigmodel.cn/api/paas/v4",
		"https://generativelanguage.googleapis.com/v1beta/openai/": "https://generativelanguage.googleapis.com/v1beta/openai",
	} {
		if got := OpenAIBase(in); got != want {
			t.Errorf("OpenAIBase(%q)=%q want %q", in, got, want)
		}
	}
}

// 流终止判定（DESIGN.md 第 0 节「流终止判定」）：完整性信号只有非空 finish_reason。
func TestStreamCompletionClassification(t *testing.T) {
	content := `data: {"choices":[{"delta":{"content":"半截"},"finish_reason":null}]}` + "\n\n"
	finish := "data: " + `{"choices":[{"delta":{},"finish_reason":"stop"}]}` + "\n\n"
	usage := "data: " + `{"choices":[],"usage":{"prompt_tokens":3,"completion_tokens":2,"total_tokens":5}}` + "\n\n"
	cases := []struct {
		name, body string
		wantErr    bool // 严格模式下应报 IncompleteStreamError
		end        string
	}{
		{"干净EOF无finish", content, true, "eof"},
		{"DONE无finish", content + "data: [DONE]\n\n", true, "done"},
		{"new-api断流形态（合成usage+DONE）", content + usage + "data: [DONE]\n\n", true, "done"},
		{"finish后EOF（无DONE）", content + finish, false, ""},
		{"finish+usage+DONE", content + finish + usage + "data: [DONE]\n\n", false, ""},
	}
	for _, c := range cases {
		for _, allow := range []bool{false, true} {
			srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
				w.Header().Set("Content-Type", "text/event-stream")
				_, _ = fmt.Fprint(w, c.body)
			}))
			cl := New(srv.URL, "k", 5*time.Second)
			cl.AllowIncomplete = allow
			res, err := cl.ChatCompletionStream(context.Background(), ChatRequest{Model: "m"}, nil)
			srv.Close()
			switch {
			case c.wantErr && !allow:
				var ie *IncompleteStreamError
				if !errors.As(err, &ie) || res != nil {
					t.Fatalf("%s: 应得 IncompleteStreamError，得到 err=%v res=%+v", c.name, err, res)
				}
				if ie.End != c.end || ie.Chars != 2 {
					t.Fatalf("%s: End/Chars 不符: %+v", c.name, ie)
				}
			case c.wantErr && allow:
				if err != nil || res == nil || !res.Incomplete || res.Content != "半截" || res.FinishReason != "" {
					t.Fatalf("%s（放行）: 应得带 Incomplete 标记的结果，得到 err=%v res=%+v", c.name, err, res)
				}
			default:
				if err != nil || res == nil || res.Incomplete || res.FinishReason != "stop" {
					t.Fatalf("%s: 应为完整结果，得到 err=%v res=%+v", c.name, err, res)
				}
			}
		}
	}
}

// 只有思维链、无正文的截断流同样不完整。
func TestStreamThinkingOnlyTruncated(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		_, _ = fmt.Fprint(w, "data: "+`{"choices":[{"delta":{"reasoning_content":"想到一半"},"finish_reason":null}]}`+"\n\n")
	}))
	defer srv.Close()
	res, err := New(srv.URL, "k", 5*time.Second).ChatCompletionStream(context.Background(), ChatRequest{Model: "m"}, nil)
	var ie *IncompleteStreamError
	if !errors.As(err, &ie) || res != nil {
		t.Fatalf("应得 IncompleteStreamError，得到 err=%v res=%+v", err, res)
	}
}
