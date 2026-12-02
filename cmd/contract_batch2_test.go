package cmd

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"strings"
	"syscall"
	"testing"
)

// failingWriter 模拟写不出去的 stdout：先吞掉 accept 字节，之后每次写都返回 err（ENOSPC /dev/full 的形态）。
type failingWriter struct {
	accept int
	err    error
}

func (w *failingWriter) Write(p []byte) (int, error) {
	if w.accept > 0 {
		n := len(p)
		if n > w.accept {
			n = w.accept
		}
		w.accept -= n
		return n, nil
	}
	return 0, w.err
}

func runBrainOut(out interface{ Write([]byte) (int, error) }, args ...string) (code int, errStr string) {
	var errB strings.Builder
	code = runContext(context.Background(), args, out, &errB)
	return code, errB.String()
}

// stdout 写失败（issue #5）：结果没送到调用方，不得报 exit 0。
// 命令本身失败时保留原有退出码（写失败不掩盖真实原因）。
func TestStdoutWriteFailure(t *testing.T) {
	// 假网关：/models 列模型，chat 返回固定 SSE 且**不记录请求体**——compare 两腿并发时，
	// 记录型的 fakeGateway 共用一个 map 会有数据竞争（测试夹具自身的问题，与被测行为无关）
	dsrv, _ := fakeDecideGateway(t, 200)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if strings.HasSuffix(r.URL.Path, "/models") {
			_, _ = w.Write([]byte(`{"data":[{"id":"m-a"},{"id":"m-b"}]}`))
			return
		}
		w.Header().Set("Content-Type", "text/event-stream")
		_, _ = fmt.Fprint(w, "data: {\"choices\":[{\"delta\":{\"content\":\"ok-content-long-enough\"}}]}\n\n"+
			"data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n")
	}))
	t.Cleanup(srv.Close)
	base := setupConfig(t, srv.URL+"/v1")
	appendConfig(t, base, "decide:\n  model: jev-latest\n  base_url: "+dsrv.URL+"\n  api_key: decide-key\n")

	modes := []struct {
		name string
		args []string
	}{
		{"ask 纯文本", []string{"ask", "-m", "fast", "问个问题"}},
		{"ask --json", []string{"ask", "-m", "fast", "--json", "问个问题"}},
		{"ask --dry-run", []string{"ask", "-m", "fast", "--dry-run", "问个问题"}},
		{"ask --stream", []string{"ask", "-m", "fast", "--stream", "问个问题"}},
		{"compare", []string{"compare", "-m", "m-a,m-b", "问个问题"}},
		{"decide", []string{"decide", "--noul", "q=x?", "state"}},
		{"models", []string{"models"}},
	}
	for _, accept := range []int{0, 3} {
		for _, m := range modes {
			code, errStr := runBrainOut(&failingWriter{accept: accept, err: syscall.ENOSPC}, m.args...)
			if code != 1 {
				t.Errorf("%s（先收 %d 字节）: 写失败应 exit 1，得到 %d；stderr=%s", m.name, accept, code, errStr)
			}
			if !strings.Contains(errStr, "stdout") {
				t.Errorf("%s: stderr 应说明 stdout 写失败，得到 %s", m.name, errStr)
			}
		}
	}
	// 短写且不报错的 writer 同样算失败
	if code, _ := runBrainOut(shortWriter{w: &failingWriter{accept: 1 << 30}}, "ask", "-m", "fast", "--dry-run", "问个问题"); code != 1 {
		t.Errorf("短写应 exit 1，得到 %d", code)
	}

	// 对照：同样的命令在正常 writer 下全部 exit 0
	for _, m := range modes {
		if code, _, _ := runBrain(m.args...); code != 0 {
			t.Errorf("%s: 正常 writer 应 exit 0，得到 %d", m.name, code)
		}
	}
	// 命令自身失败（401）：保留 exit 2，不被输出裁决改写
	auth, _ := fakeGateway(t, 401, "")
	setupConfig(t, auth.URL+"/v1")
	if code, errStr := runBrainOut(&failingWriter{err: syscall.ENOSPC}, "ask", "-m", "fast", "--json", "问个问题"); code != 2 {
		t.Errorf("鉴权失败应保留 exit 2，得到 %d；stderr=%s", code, errStr)
	}
}

// 短写 writer：只写一半、不返回错误（违反 io.Writer 契约的坏实现，也要识别）。
type shortWriter struct{ w *failingWriter }

func (s shortWriter) Write(p []byte) (int, error) {
	if len(p) > 1 {
		p = p[:len(p)/2]
	}
	return s.w.Write(p)
}

// --max-input-bytes 取上限值（issue #8）：limit+1 曾溢出成负数，stdin 被静默读成空、exit 0。
// flag 现钳制在 1 GiB 以内（见 TestNumericFlagClamps），这里取钳制上限；溢出点 int64 最大值
// 只能经 config 抵达，由 gateway.ReadAllLimited 的单测覆盖。
func TestMaxInputBytesInt64Max(t *testing.T) {
	srv, body := fakeGateway(t, 200, "ok")
	setupConfig(t, srv.URL+"/v1")
	stdin = strings.NewReader("SECRET_STDIN_TEXT")
	stdinPiped = true
	t.Cleanup(func() { stdin = os.Stdin; stdinPiped = false })

	code, out, errStr := runBrain("ask", "-m", "fast", "--dry-run", "--max-input-bytes", "1073741824", "问个问题")
	if code != 0 || !strings.Contains(out, "SECRET_STDIN_TEXT") {
		t.Fatalf("stdin 应保留: code=%d err=%s out=%s", code, errStr, out)
	}
	// 真实请求路径（非 dry-run）同样保留（上面的 dry-run 已读掉 reader，重新灌一份）
	stdin = strings.NewReader("SECRET_STDIN_TEXT")
	code, _, errStr = runBrain("ask", "-m", "fast", "--max-input-bytes", "1073741824", "问个问题")
	if code != 0 || !strings.Contains(fmt.Sprint(*body), "SECRET_STDIN_TEXT") {
		t.Fatalf("真实请求应带上 stdin: code=%d err=%s body=%s", code, errStr, *body)
	}
}

// update --check（issue #4 / #6 追加）：读失败的响应体与超限响应体都不得当成查到了版本。
func TestUpdateCheckBoundedBody(t *testing.T) {
	env := setupUpdateEnv(t, "v0.0.0", "#!/bin/bash\nexit 0\n")
	updateExePathFn = func() (string, error) { return env.binPath, nil }
	updateVersionFn = func() string { return "0.0.0" }

	// withAPI 把版本查询指向指定假服务，跑一次 update --check
	withAPI := func(url string) (int, string, string) {
		old := updateAPIBase
		updateAPIBase = url
		defer func() { updateAPIBase = old }()
		return runBrain("update", "--check")
	}
	truncated := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		// 声明的 Content-Length 比实际长：客户端读到 unexpected EOF
		conn, _, err := w.(http.Hijacker).Hijack()
		if err != nil {
			return
		}
		defer conn.Close()
		body := `{"tag_name":"v9.9.9"}`
		fmt.Fprintf(conn, "HTTP/1.1 200 OK\r\nContent-Length: %d\r\nContent-Type: application/json\r\n\r\n%s", len(body)+16, body)
	}))
	t.Cleanup(truncated.Close)
	if code, _, errStr := withAPI(truncated.URL); code != 5 || !strings.Contains(errStr, "读取响应失败") {
		t.Errorf("截断的响应体不得当成查到版本: code=%d stderr=%s", code, errStr)
	}

	// 超限 / 恰好上限共用同一份合法 JSON，只差末尾一个填充字节
	padded := func(total int) string {
		const prefix = `{"tag_name":"v9.9.9"}`
		return prefix + strings.Repeat(" ", total-len(prefix))
	}
	serve := func(body string) *httptest.Server {
		srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
			_, _ = w.Write([]byte(body))
		}))
		t.Cleanup(srv.Close)
		return srv
	}
	if code, _, _ := withAPI(serve(padded(1<<20 + 1)).URL); code != 5 {
		t.Errorf("超过 1 MiB 的响应体应显式失败: code=%d", code)
	}
	if code, out, errStr := withAPI(serve(padded(1 << 20)).URL); code != 0 || !strings.Contains(out, "v9.9.9") {
		t.Errorf("恰好 1 MiB 应成功: code=%d out=%s err=%s", code, out, errStr)
	}
}

// --json 的单对象承诺覆盖参数语义校验（issue #15）：选项校验失败此前 exit 1 且 stdout 为空，
// 调用方恰好在改错参数时无法按文档无条件解析。现与配置/输入错误同样输出一个 JSON 对象
// （error.code=1、type=usage），退出码不变，且零网关请求。
func TestJSONErrorEnvelopeEarlyValidation(t *testing.T) {
	srv, seen := fakeCouncilGateway(t, nil)
	setupConfig(t, srv.URL+"/v1")

	cases := []struct {
		name string
		args []string
	}{
		{"ask --max-output-tokens", []string{"ask", "--json", "--max-output-tokens=-1", "问"}},
		{"ask --extra-body", []string{"ask", "--json", "--extra-body=not-json", "问"}},
		{"compare --max-output-tokens", []string{"compare", "-m", "m-a,m-b", "--json", "--max-output-tokens=-1", "问"}},
		{"compare --extra-body", []string{"compare", "-m", "m-a,m-b", "--json", "--extra-body=not-json", "问"}},
		{"council --rounds", []string{"council", "-m", "m-a,m-b", "--json", "--rounds=0", "问"}},
		{"council --order", []string{"council", "-m", "m-a,m-b", "--json", "--order=invalid", "问"}},
		{"council --max-output-tokens", []string{"council", "-m", "m-a,m-b", "--json", "--max-output-tokens=-1", "问"}},
		{"council --extra-body", []string{"council", "-m", "m-a,m-b", "--json", "--extra-body=not-json", "问"}},
		{"ask --stream 与 --json 互斥", []string{"ask", "--json", "--stream", "问"}},
		{"council --dry-run 与 --json 互斥", []string{"council", "-m", "m-a,m-b", "--json", "--dry-run", "问"}},
	}
	for _, c := range cases {
		code, out, errStr := runBrain(c.args...)
		if code != 1 {
			t.Errorf("%s: code=%d want=1 (stderr=%q)", c.name, code, errStr)
			continue
		}
		if strings.Count(strings.TrimSpace(out), "\n") != 0 {
			t.Errorf("%s: stdout 应恰为一行，got %q", c.name, out)
			continue
		}
		var obj struct {
			Error *struct {
				Code int    `json:"code"`
				Type string `json:"type"`
				Msg  string `json:"message"`
			} `json:"error"`
		}
		if err := json.Unmarshal([]byte(out), &obj); err != nil {
			t.Errorf("%s: stdout 不是 JSON 对象: %v (%q)", c.name, err, out)
			continue
		}
		if obj.Error == nil || obj.Error.Code != 1 || obj.Error.Type != "usage" || obj.Error.Msg == "" {
			t.Errorf("%s: error 外壳不符: %s", c.name, out)
		}
		if errStr == "" {
			t.Errorf("%s: 诊断仍应走 stderr", c.name)
		}
	}
	if len(*seen) != 0 {
		t.Fatalf("参数校验失败不应发起请求: %d", len(*seen))
	}
}

// 数值 flag 钳制：越界一律 exit 1 并写明合法范围（--json 下同样落成单对象）。
// 此前 --timeout / --max-input-bytes 传负数被静默忽略（按「未设」走 config 默认），其余只拦下限。
func TestNumericFlagClamps(t *testing.T) {
	srv, seen := fakeCouncilGateway(t, nil)
	setupConfig(t, srv.URL+"/v1")

	two := []string{"-m", "m-a,m-b"}
	cases := []struct {
		args []string
		flag string
	}{
		{[]string{"ask", "--timeout=-1"}, "--timeout"},
		{[]string{"ask", "--timeout=86401"}, "--timeout"},
		{[]string{"ask", "--max-input-bytes=-1"}, "--max-input-bytes"},
		{[]string{"ask", "--max-input-bytes=1073741825"}, "--max-input-bytes"},
		{[]string{"ask", "--max-output-tokens=-1"}, "--max-output-tokens"},
		{[]string{"ask", "--max-output-tokens=1000001"}, "--max-output-tokens"},
		{append(append([]string{"compare"}, two...), "--timeout=-3"), "--timeout"},
		{append(append([]string{"compare"}, two...), "--max-output-tokens=-1"), "--max-output-tokens"},
		{append(append([]string{"council"}, two...), "--rounds=0"), "--rounds"},
		{append(append([]string{"council"}, two...), "--rounds=21"), "--rounds"},
		{append(append([]string{"council"}, two...), "--timeout=86401"), "--timeout"},
		{[]string{"decide", "--timeout=-1"}, "--timeout"},
		{[]string{"decide", "--max-input-bytes=-1"}, "--max-input-bytes"},
		{[]string{"draw", "--timeout=-1"}, "--timeout"},
		{[]string{"draw", "--max-input-bytes=-1"}, "--max-input-bytes"},
		{[]string{"ping", "--timeout=0"}, "--timeout"},
		{[]string{"ping", "--timeout=86401"}, "--timeout"},
	}
	for _, c := range cases {
		args := append([]string{}, c.args...)
		if args[0] != "ping" {
			args = append(args, "--json", "问")
		} else {
			args = append(args, "--json")
		}
		code, out, errStr := runBrain(args...)
		if code != 1 {
			t.Errorf("%v: code=%d want=1 (stderr=%q)", c.args, code, errStr)
			continue
		}
		if !strings.Contains(errStr, c.flag+" ") {
			t.Errorf("%v: stderr=%q 应点名 %s", c.args, errStr, c.flag)
		}
		var obj struct {
			Error struct {
				Code int `json:"code"`
			} `json:"error"`
		}
		if err := json.Unmarshal([]byte(out), &obj); err != nil || obj.Error.Code != 1 {
			t.Errorf("%v: --json 应输出 error.code=1 的单对象，got %q", c.args, out)
		}
	}
	if len(*seen) != 0 {
		t.Fatalf("参数越界不应发起请求: %d", len(*seen))
	}

	// 边界内放行：ask 的三个上限值经 --dry-run 核对请求形状（max_tokens 透传）
	for _, args := range [][]string{
		{"ask", "--max-output-tokens=1000000", "--max-input-bytes=1073741824", "--dry-run", "问"},
		{"ask", "--max-output-tokens=0", "--max-input-bytes=0", "--timeout=86400", "--dry-run", "问"},
	} {
		if code, out, errStr := runBrain(args...); code != 0 || !strings.Contains(out, `"messages"`) {
			t.Errorf("%v: 边界内应放行: code=%d stderr=%q", args, code, errStr)
		}
	}
	if code, _, errStr := runBrain("council", "-m", "m-a,m-b", "-r", "20", "--dry-run", "问"); code != 0 {
		t.Errorf("-r 20 应放行: code=%d stderr=%q", code, errStr)
	}
}

// 盲评诊断脱敏（issue #13）：网关错误响应体常点名模型（"model xxx is not found"），
// --blind --json 下 speaker/model 字段已是 Model_B，逐腿 / 逐发言的 error.message 不得把真名带回去；
// 退出码、error.code / type / upstream_status 与非盲评下的原文均不变，stderr 仍保留真实诊断。
func TestBlindJSONErrorScrub(t *testing.T) {
	newSrv := func(t *testing.T, failModel string) *httptest.Server {
		srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			var parsed map[string]any
			_ = json.NewDecoder(r.Body).Decode(&parsed)
			model, _ := parsed["model"].(string)
			if model == failModel {
				w.WriteHeader(http.StatusNotFound)
				_, _ = fmt.Fprintf(w, `{"error":{"message":"model %s is not found or you do not have access (request id: req-1)"}}`, model)
				return
			}
			w.Header().Set("Content-Type", "text/event-stream")
			_, _ = fmt.Fprint(w, "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}]}\n\n"+
				"data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n\ndata: [DONE]\n\n")
		}))
		t.Cleanup(srv.Close)
		return srv
	}
	check := func(t *testing.T, name, out string) {
		t.Helper()
		if strings.Contains(out, "m-b") {
			t.Errorf("%s: --blind JSON 仍含真实模型名: %s", name, out)
		}
		if !strings.Contains(out, `"upstream_status":404`) || !strings.Contains(out, `"type":"model_not_found"`) || !strings.Contains(out, `"code":5`) {
			t.Errorf("%s: 应保留 code/type/upstream_status: %s", name, out)
		}
	}

	// council：m-b 全程 404，exit 0 partial
	setupConfig(t, newSrv(t, "m-b").URL+"/v1")
	code, out, errStr := runBrain("council", "-m", "m-a,m-b", "--blind", "--json", "问")
	if code != 0 {
		t.Fatalf("council code=%d stderr=%s", code, errStr)
	}
	check(t, "council", out)
	if !strings.Contains(out, `Model_B is not found`) {
		t.Errorf("council: 诊断应以席位名保留（便于定位是哪一席）: %s", out)
	}
	if !strings.Contains(errStr, "m-b is not found") {
		t.Errorf("council: stderr 应保留真实诊断: %q", errStr)
	}
	// 对照：非盲评 JSON 原样保留真名
	if _, out, _ := runBrain("council", "-m", "m-a,m-b", "--json", "问"); !strings.Contains(out, "m-b is not found") {
		t.Errorf("council 非盲评: 诊断不应被改写: %s", out)
	}

	// compare：m-b 腿 404，exit 0
	setupConfig(t, newSrv(t, "m-b").URL+"/v1")
	code, out, errStr = runBrain("compare", "-m", "m-a,m-b", "--blind", "--json", "问")
	if code != 0 {
		t.Fatalf("compare code=%d stderr=%s", code, errStr)
	}
	check(t, "compare", out)
	if !strings.Contains(out, `Model_B is not found`) {
		t.Errorf("compare: 诊断应以席位名保留: %s", out)
	}
	if _, out, _ := runBrain("compare", "-m", "m-a,m-b", "--json", "问"); !strings.Contains(out, "m-b is not found") {
		t.Errorf("compare 非盲评: 诊断不应被改写: %s", out)
	}

	// 单元：短名是长名前缀时长名先替换
	if got := scrubBlind("x gpt-4o-mini and gpt-4", map[string]string{"gpt-4": "Model_B", "gpt-4o-mini": "Model_A"}); got != "x Model_A and Model_B" {
		t.Errorf("scrubBlind 前缀顺序: %q", got)
	}
	if got := scrubBlind("x m-b", nil); got != "x m-b" {
		t.Errorf("非盲评应原样返回: %q", got)
	}
}
