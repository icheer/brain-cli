package gateway

import (
	"context"
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"
)

// 三个标准事件（LF）：带正文的块、终止块、[DONE]。帧容错用例在它们之上做行终止 / BOM / 多行变形。
const (
	sseHello  = `data: {"choices":[{"delta":{"content":"hello"}}]}` + "\n\n"
	sseFinish = `data: {"choices":[{"delta":{},"finish_reason":"stop"}]}` + "\n\n"
	sseDone   = "data: [DONE]\n\n"
)

// streamBody 用固定 SSE 报文起一个假网关，走一次真实 HTTP 解析。
func streamBody(t *testing.T, body string) (*ChatResult, error) {
	t.Helper()
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.Header().Set("Content-Type", "text/event-stream")
		_, _ = fmt.Fprint(w, body)
	}))
	defer srv.Close()
	return New(srv.URL, "k", 5*time.Second).ChatCompletionStream(context.Background(), ChatRequest{Model: "m"}, nil)
}

// SSE 帧容错（issue #1 第二轮）：合法但不主流的帧形态不得把完整回答判成不完整，也不得静默丢首块正文。
// 行终止只支持 LF / CRLF——纯 CR 不在支持范围（见 TestStreamFramingCROnlyUnsupported）。
func TestStreamFramingTolerance(t *testing.T) {
	hello, finish, done := sseHello, sseFinish, sseDone
	cases := []struct {
		name, body string
		usage      bool // 是否应带回 usage
	}{
		// —— 主流单行方言（行为必须逐项不变）——
		{"LF", hello + finish + done, false},
		{"CRLF", strings.ReplaceAll(hello+finish+done, "\n", "\r\n"), false},
		{"事件之间没有空行", "data: {\"choices\":[{\"delta\":{\"content\":\"he\"}}]}\n" +
			"data: {\"choices\":[{\"delta\":{\"content\":\"llo\"}}]}\n" + strings.ReplaceAll(finish+done, "\n\n", "\n"), false},
		{"data: 后无空格", strings.ReplaceAll(hello+finish, "data: {", "data:{") + done, false},
		{"空 data 行与空块夹杂", "data:\n\n" + hello + "data:\n\ndata: {}\n\n" + finish + done, false},
		{"非 JSON data 行", hello + "data: ping\n\n" + finish + done, false},
		{"非 JSON data 行后无空行", hello + "data: ping\ndata: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n" + done, false},
		{"事件之间的注释行", hello + ": keep-alive\n\n" + finish + done, false},
		// —— 流首 UTF-8 BOM ——
		{"前导 BOM", "\uFEFF" + hello + finish + done, false},
		{"前导 BOM + 单块应答", "\uFEFF" + `data: {"choices":[{"delta":{"content":"hello"},"finish_reason":"stop"}]}` + "\n\n" + done, false},
		{"前导 BOM + CRLF", "\uFEFF" + strings.ReplaceAll(hello+finish+done, "\n", "\r\n"), false},
		// —— 同一事件的负载跨多个 data 行（WHATWG SSE：LF 拼接）——
		{"多行 data：终止块跨两行", hello + "data: {\"choices\":[\ndata: {\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n" + done, false},
		{"多行 data：终止块带 usage", hello + "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}],\n" +
			"data: \"usage\":{\"prompt_tokens\":3,\"completion_tokens\":2,\"total_tokens\":5}}\n\n" + done, true},
		{"多行 data：美化缩进（元素单行）", "data: {\ndata:   \"choices\": [\n" +
			"data:     {\"delta\": {\"content\": \"hello\"}, \"finish_reason\": \"stop\"}\ndata:   ]\ndata: }\n\n" + done, false},
		{"多行 data：美化缩进（逐层展开）", "data: {\ndata:   \"choices\": [\ndata:     {\ndata:       \"delta\": {\n" +
			"data:         \"content\": \"hello\"\ndata:       },\ndata:       \"finish_reason\": \"stop\"\ndata:     }\ndata:   ]\ndata: }\n\n" + done, false},
		{"多行 data：中间夹空 data 行", hello + "data: {\"choices\":[\ndata:\ndata: {\"delta\":{},\"finish_reason\":\"stop\"}]}\n\n" + done, false},
		{"多行 data：末事件无空行直接 EOF", hello + "data: {\"choices\":[\ndata: {\"delta\":{},\"finish_reason\":\"stop\"}]}\n", false},
	}
	for _, c := range cases {
		res, err := streamBody(t, c.body)
		if err != nil || res == nil || res.Incomplete || res.Content != "hello" || res.FinishReason != "stop" {
			t.Fatalf("%s: 应得完整结果 hello/stop，得到 err=%v res=%+v", c.name, err, res)
		}
		if (res.Usage != nil) != c.usage {
			t.Fatalf("%s: usage 应为 %v，得到 %+v", c.name, c.usage, res.Usage)
		}
	}
}

// 拼不成 JSON 的片段不得被误当作事件，也不改变原有判定：
// 无正文仍是「没有任何内容」，有正文无终止块仍是 incomplete（修复前的判定逐项不变）。
// 多行事件里嵌套对象那一行单独也是合法 JSON（issue #1 第三轮）：不得先于拼接被当成独立事件分派，
// 否则外层事件丢失、完整回答被判 incomplete。单行等价形态必须得到相同结果。
func TestStreamFramingNestedObjectLine(t *testing.T) {
	nested := `data: {"choices":[{"delta":{"content":"hello"}}]}

data: {
data: "metadata":
data: {"usage":{"total_tokens":99}}
data: , "choices":[{"delta":{},"finish_reason":"stop"}]}

data: [DONE]

`
	res, err := streamBody(t, nested)
	if err != nil {
		t.Fatalf("多行嵌套对象事件应正常解析，得到 %v", err)
	}
	if res.Content != "hello" || res.FinishReason != "stop" {
		t.Fatalf("应得 hello/stop，得到 %q/%q", res.Content, res.FinishReason)
	}
	// 嵌套行出现在事件中部（后续还有多行）同样成立
	mid := "data: {\ndata: \"metadata\":\ndata: {\"usage\":{\"total_tokens\":1}}\ndata: , \"choices\": [{\ndata: \"delta\": {\"content\": \"hello\"}, \"finish_reason\": \"stop\"\ndata: }]\ndata: }\n\n" + sseDone
	res, err = streamBody(t, mid)
	if err != nil || res.Content != "hello" || res.FinishReason != "stop" {
		t.Fatalf("中部嵌套对象：应得 hello/stop，得到 %+v / %v", res, err)
	}
}

func TestStreamFramingFragments(t *testing.T) {
	_, err := streamBody(t, "data: {\"choices\":[\n\ndata: [DONE]\n\n")
	if err == nil {
		t.Fatal("残缺片段应报错")
	}
	var ie *IncompleteStreamError
	if errors.As(err, &ie) {
		t.Fatalf("无正文的残缺片段不应判为 incomplete: %v", err)
	}
	_, err = streamBody(t, "data: {\"choices\":[{\"delta\":{\"content\":\"半截\"}}]}\n\ndata: [DONE]\n\n")
	if !errors.As(err, &ie) || ie.End != "done" || ie.Chars != 2 {
		t.Fatalf("完整单行事件后的 incomplete 判定不应改变，得到 %v", err)
	}
	// 多行事件没拼完就遇到事件边界 / [DONE]：该事件作废，流按已收正文判 incomplete
	_, err = streamBody(t, sseHello+"data: {\ndata: \"choices\": [\ndata: {\"delta\": {\"content\": \"world\"}}\n\ndata: [DONE]\n\n")
	if !errors.As(err, &ie) || ie.Chars != 5 {
		t.Fatalf("多行片段未闭合时应按已收正文判 incomplete，得到 %v", err)
	}
}

// 跨多行的流内 error 事件同样要被识别并归类（修复前被当成「没有任何内容」）。
func TestStreamFramingMultilineError(t *testing.T) {
	_, err := streamBody(t, "data: {\ndata: \"error\": {\ndata: \"message\": \"upstream cut\",\n"+
		"data: \"type\": \"server_error\",\ndata: \"code\": 500\ndata: }\ndata: }\n\n")
	var se *StatusError
	if !errors.As(err, &se) || se.Status != 500 || !strings.Contains(se.Body, "upstream cut") {
		t.Fatalf("多行 error 事件应归为 HTTP 500 上游错误，得到 %v", err)
	}
}

// 纯 CR 行终止不在支持范围：整段报文被当成一行，解析不出任何内容——响亮失败（exit 5），不丢数据。
// 无已知网关使用这种行终止；若将来出现，再给 bufio.Scanner 换切行函数（会碰所有流的热路径）。
func TestStreamFramingCROnlyUnsupported(t *testing.T) {
	body := strings.ReplaceAll("data: {\"choices\":[{\"delta\":{\"content\":\"hello\"}}]}\n\ndata: [DONE]\n\n", "\n", "\r")
	_, err := streamBody(t, body)
	var ie *IncompleteStreamError
	if err == nil || errors.As(err, &ie) {
		t.Fatalf("纯 CR 行终止应报「没有任何内容」而非放行或判 incomplete，得到 %v", err)
	}
}

// compare/council 直接调用 err.Error()：超时原因为 nil 时不得 panic（曾致进程 exit 2）。
func TestTimeoutErrorNilCause(t *testing.T) {
	var err error = &TimeoutError{}
	msg := err.Error()
	if msg == "" || strings.Contains(msg, "PANIC") {
		t.Fatalf("无原因的超时错误应有可读消息，得到 %q", msg)
	}
}
