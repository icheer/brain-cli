// Windows WinHTTP FFI 传输垫片：导出与 curl_shim.c 完全一致的三个函数 ABI，
// 供 slim 构建直接复用 transport_curl.blood（无需携带 libcurl DLL，仅链接系统 -lwinhttp）。
// 安全与流式基线：
// - 保持 WinHTTP 默认严格 TLS 证书与主机名校验（绝不设置 SECURITY_FLAG_IGNORE_*）；
// - 双重关闭自动重定向（WINHTTP_OPTION_REDIRECT_POLICY_NEVER + WINHTTP_DISABLE_REDIRECTS）；
// - 协议锁死：allow_http == 0 时强制 INTERNET_SCHEME_HTTPS + WINHTTP_FLAG_SECURE，杜绝明文降级；
// - 同步增量读采用 WinHttpQueryDataAvailable + WinHttpReadData，按实际到达字节增量读取；
// - 敏感 Authorization 头仅在内存中构造并立即清零，拒绝 CR/LF/NUL 注入，完整回收 WinHTTP 句柄。

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>

#ifndef WINHTTP_OPTION_REDIRECT_POLICY
#define WINHTTP_OPTION_REDIRECT_POLICY 88
#endif
#ifndef WINHTTP_OPTION_REDIRECT_POLICY_NEVER
#define WINHTTP_OPTION_REDIRECT_POLICY_NEVER 0
#endif

enum {
    B_ERR_OK = 0,
    B_ERR_NETWORK = -1,
    B_ERR_TIMEOUT = -2,
    B_ERR_INVALID_HEADER = -3,
    B_ERR_INTERNAL = -4
};

#define B_MAX_RETRY_AFTER_SECS 86400ULL

typedef struct {
    HINTERNET hSession;
    HINTERNET hConnect;
    HINTERNET hRequest;
    ULONGLONG deadline_ms;
    int eof;
} BrainWinHttpStream;

static void secure_zero(void *ptr, size_t len) {
    volatile unsigned char *p = (volatile unsigned char *)ptr;
    while (len--) {
        *p++ = 0;
    }
}

static int has_bad_header_or_nul(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        uint8_t b = p[i];
        if (b == 0 || b == '\r' || b == '\n') {
            return 1;
        }
    }
    return 0;
}

static void copy_err(uint8_t *err_out, size_t err_cap, uint64_t *err_len_out, const char *msg) {
    if (!err_len_out) {
        return;
    }
    *err_len_out = 0;
    if (!err_out || err_cap == 0 || !msg) {
        return;
    }
    size_t n = strlen(msg);
    if (n > err_cap) {
        n = err_cap;
    }
    memcpy(err_out, msg, n);
    *err_len_out = (uint64_t)n;
}

static int classify_winhttp_error(DWORD gle,
                                  ULONGLONG deadline_ms,
                                  uint8_t *err_out,
                                  size_t err_cap,
                                  uint64_t *err_len_out,
                                  const char *stage) {
    if (gle == ERROR_WINHTTP_TIMEOUT || GetTickCount64() >= deadline_ms) {
        copy_err(err_out, err_cap, err_len_out, "request timeout");
        return B_ERR_TIMEOUT;
    }
    char buf[160];
    snprintf(buf, sizeof(buf), "WinHTTP %s failed (error %lu)", stage, (unsigned long)gle);
    copy_err(err_out, err_cap, err_len_out, buf);
    return B_ERR_NETWORK;
}

// 将 UTF-8 字节串转为以 NUL 结尾的 UTF-16 宽字符串；调用方负责 free（敏感串需先 secure_zero）。
static wchar_t *utf8_to_wide(const uint8_t *src, size_t len, size_t *out_wlen) {
    if (out_wlen) {
        *out_wlen = 0;
    }
    if (len == 0) {
        wchar_t *empty = (wchar_t *)calloc(1, sizeof(wchar_t));
        return empty;
    }
    if (len > (size_t)INT_MAX) {
        return NULL;
    }
    int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)src, (int)len, NULL, 0);
    if (need <= 0) {
        return NULL;
    }
    wchar_t *w = (wchar_t *)malloc(((size_t)need + 1u) * sizeof(wchar_t));
    if (!w) {
        return NULL;
    }
    int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)src, (int)len, w, need);
    if (written <= 0) {
        free(w);
        return NULL;
    }
    w[written] = L'\0';
    if (out_wlen) {
        *out_wlen = (size_t)written;
    }
    return w;
}

// 解析非负整数秒格式的 Retry-After 宽字符头值。
static uint64_t parse_retry_after_wide_ms(const wchar_t *w, size_t len) {
    size_t i = 0;
    while (i < len && (w[i] == L' ' || w[i] == L'\t')) {
        i++;
    }
    while (len > i && (w[len - 1] == L' ' || w[len - 1] == L'\t' ||
                       w[len - 1] == L'\r' || w[len - 1] == L'\n' || w[len - 1] == L'\0')) {
        len--;
    }
    if (i == len) {
        return 0;
    }
    uint64_t secs = 0;
    for (; i < len; i++) {
        wchar_t c = w[i];
        if (c < L'0' || c > L'9') {
            return 0;
        }
        if (secs <= B_MAX_RETRY_AFTER_SECS) {
            secs = secs * 10ULL + (uint64_t)(c - L'0');
        }
    }
    if (secs > B_MAX_RETRY_AFTER_SECS) {
        secs = B_MAX_RETRY_AFTER_SECS;
    }
    return secs * 1000ULL;
}

static void free_stream(BrainWinHttpStream *s) {
    if (!s) {
        return;
    }
    if (s->hRequest) {
        WinHttpCloseHandle(s->hRequest);
        s->hRequest = NULL;
    }
    if (s->hConnect) {
        WinHttpCloseHandle(s->hConnect);
        s->hConnect = NULL;
    }
    if (s->hSession) {
        WinHttpCloseHandle(s->hSession);
        s->hSession = NULL;
    }
    free(s);
}

// 发起同步流式 POST 请求并推进到响应头到达；返回句柄、HTTP 状态码与 Retry-After 毫秒数。
int32_t brain_curl_open(const uint8_t *url_ptr, size_t url_len,
                        const uint8_t *key_ptr, size_t key_len,
                        const uint8_t *ua_ptr, size_t ua_len,
                        const uint8_t *body_ptr, size_t body_len,
                        uint64_t timeout_ms,
                        uint8_t allow_http,
                        uint64_t *out_handle,
                        uint16_t *out_status,
                        uint64_t *out_retry_after_ms,
                        uint8_t *err_out, size_t err_cap,
                        uint64_t *err_len_out) {
    *out_handle = 0;
    *out_status = 0;
    *out_retry_after_ms = 0;
    *err_len_out = 0;

    if (url_len == 0 || key_len == 0 ||
        has_bad_header_or_nul(url_ptr, url_len) ||
        has_bad_header_or_nul(key_ptr, key_len) ||
        has_bad_header_or_nul(ua_ptr, ua_len)) {
        copy_err(err_out, err_cap, err_len_out, "invalid URL or HTTP header");
        return B_ERR_INVALID_HEADER;
    }
    if (body_len > (size_t)0xFFFFFFFFu) {
        copy_err(err_out, err_cap, err_len_out, "request body exceeds WinHTTP 4 GiB limit");
        return B_ERR_INTERNAL;
    }

    uint64_t effective_timeout = timeout_ms > 0 ? timeout_ms : 1ULL;
    ULONGLONG start_ms = GetTickCount64();
    ULONGLONG deadline_ms = start_ms + (ULONGLONG)effective_timeout;

    size_t wurl_len = 0;
    wchar_t *wurl = utf8_to_wide(url_ptr, url_len, &wurl_len);
    if (!wurl) {
        copy_err(err_out, err_cap, err_len_out, "invalid UTF-8 URL");
        return B_ERR_INVALID_HEADER;
    }

    // 解析 URL 组件：二次确认无凭据、无查询串且 scheme 与 allow_http 严格匹配。
    size_t comp_cap = wurl_len + 1u;
    wchar_t *host_buf = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    wchar_t *path_buf = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    wchar_t *extra_buf = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    wchar_t *user_buf = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    wchar_t *pass_buf = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    if (!host_buf || !path_buf || !extra_buf || !user_buf || !pass_buf) {
        free(wurl);
        free(host_buf);
        free(path_buf);
        free(extra_buf);
        free(user_buf);
        free(pass_buf);
        copy_err(err_out, err_cap, err_len_out, "out of memory");
        return B_ERR_INTERNAL;
    }

    URL_COMPONENTSW uc;
    memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    uc.lpszHostName = host_buf;
    uc.dwHostNameLength = (DWORD)comp_cap;
    uc.lpszUrlPath = path_buf;
    uc.dwUrlPathLength = (DWORD)comp_cap;
    uc.lpszExtraInfo = extra_buf;
    uc.dwExtraInfoLength = (DWORD)comp_cap;
    uc.lpszUserName = user_buf;
    uc.dwUserNameLength = (DWORD)comp_cap;
    uc.lpszPassword = pass_buf;
    uc.dwPasswordLength = (DWORD)comp_cap;

    BOOL cracked = WinHttpCrackUrl(wurl, (DWORD)wurl_len, 0, &uc);
    DWORD crack_err = cracked ? 0 : GetLastError();
    free(wurl);
    secure_zero(user_buf, comp_cap * sizeof(wchar_t));
    secure_zero(pass_buf, comp_cap * sizeof(wchar_t));
    free(user_buf);
    free(pass_buf);

    if (!cracked) {
        free(host_buf);
        free(path_buf);
        free(extra_buf);
        return classify_winhttp_error(crack_err, deadline_ms, err_out, err_cap, err_len_out, "crack_url");
    }

    if (uc.dwUserNameLength > 0 || uc.dwPasswordLength > 0 || uc.dwExtraInfoLength > 0 || uc.dwHostNameLength == 0) {
        free(host_buf);
        free(path_buf);
        free(extra_buf);
        copy_err(err_out, err_cap, err_len_out, "URL credentials, query, or empty host rejected");
        return B_ERR_INVALID_HEADER;
    }
    free(extra_buf);

    if (!allow_http && uc.nScheme != INTERNET_SCHEME_HTTPS) {
        free(host_buf);
        free(path_buf);
        copy_err(err_out, err_cap, err_len_out, "plaintext HTTP refused when HTTPS is required");
        return B_ERR_NETWORK;
    }
    if (allow_http && uc.nScheme != INTERNET_SCHEME_HTTP) {
        free(host_buf);
        free(path_buf);
        copy_err(err_out, err_cap, err_len_out, "unexpected URL scheme");
        return B_ERR_NETWORK;
    }

    wchar_t *wua = NULL;
    if (ua_len > 0) {
        wua = utf8_to_wide(ua_ptr, ua_len, NULL);
        if (!wua) {
            free(host_buf);
            free(path_buf);
            copy_err(err_out, err_cap, err_len_out, "invalid UTF-8 User-Agent");
            return B_ERR_INVALID_HEADER;
        }
    }

    BrainWinHttpStream *s = (BrainWinHttpStream *)calloc(1, sizeof(BrainWinHttpStream));
    if (!s) {
        free(wua);
        free(host_buf);
        free(path_buf);
        copy_err(err_out, err_cap, err_len_out, "out of memory");
        return B_ERR_INTERNAL;
    }
    s->deadline_ms = deadline_ms;

    // 显式关闭代理（WINHTTP_ACCESS_TYPE_NO_PROXY），与 curl_shim.c 行为保持一致。
    s->hSession = WinHttpOpen(wua ? wua : L"brain/blood-0.0.30-slim",
                              WINHTTP_ACCESS_TYPE_NO_PROXY,
                              WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS,
                              0);
    free(wua);
    if (!s->hSession) {
        DWORD gle = GetLastError();
        free(host_buf);
        free(path_buf);
        free_stream(s);
        return classify_winhttp_error(gle, deadline_ms, err_out, err_cap, err_len_out, "open");
    }

    int total_i = (effective_timeout > 2147483647ULL) ? 2147483647 : (int)effective_timeout;
    int connect_i = (effective_timeout > 10000ULL) ? 10000 : (int)effective_timeout;
    WinHttpSetTimeouts(s->hSession, connect_i, connect_i, total_i, total_i);

    s->hConnect = WinHttpConnect(s->hSession, host_buf, uc.nPort, 0);
    free(host_buf);
    if (!s->hConnect) {
        DWORD gle = GetLastError();
        free(path_buf);
        free_stream(s);
        return classify_winhttp_error(gle, deadline_ms, err_out, err_cap, err_len_out, "connect");
    }

    DWORD req_flags = (!allow_http) ? WINHTTP_FLAG_SECURE : 0;
    const wchar_t *req_path = (uc.dwUrlPathLength > 0 && path_buf[0] != L'\0') ? path_buf : L"/";
    s->hRequest = WinHttpOpenRequest(s->hConnect,
                                     L"POST",
                                     req_path,
                                     NULL,
                                     WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     req_flags);
    free(path_buf);
    if (!s->hRequest) {
        DWORD gle = GetLastError();
        free_stream(s);
        return classify_winhttp_error(gle, deadline_ms, err_out, err_cap, err_len_out, "open_request");
    }

    // 严格安全基线：
    // 1. 不设置任何 SECURITY_FLAG_IGNORE_*，保持 WinHTTP 默认证书链与域名校验；
    // 2. 双重禁用重定向（REDIRECT_POLICY_NEVER + WINHTTP_DISABLE_REDIRECTS），绝不自动跳转或明文降级。
    DWORD redir_policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    BOOL no_redirect = WinHttpSetOption(s->hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redir_policy, sizeof(redir_policy));
    DWORD disable_flags = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    if (!WinHttpSetOption(s->hRequest, WINHTTP_OPTION_DISABLE_FEATURE, &disable_flags, sizeof(disable_flags)) && !no_redirect) {
        free_stream(s);
        copy_err(err_out, err_cap, err_len_out, "cannot disable redirects");
        return B_ERR_INTERNAL;
    }

    const wchar_t *base_hdrs = L"Content-Type: application/json\r\nAccept: text/event-stream\r\nConnection: close\r\n";
    if (!WinHttpAddRequestHeaders(s->hRequest, base_hdrs, (DWORD)-1L,
                                  WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
        DWORD gle = GetLastError();
        free_stream(s);
        return classify_winhttp_error(gle, deadline_ms, err_out, err_cap, err_len_out, "add_headers");
    }

    // 构造 Authorization: Bearer <key> 宽字符串并在写入请求头后立刻清零释放。
    size_t wkey_len = 0;
    wchar_t *wkey = utf8_to_wide(key_ptr, key_len, &wkey_len);
    if (!wkey) {
        free_stream(s);
        copy_err(err_out, err_cap, err_len_out, "invalid UTF-8 API key");
        return B_ERR_INVALID_HEADER;
    }
    const wchar_t *auth_prefix = L"Authorization: Bearer ";
    size_t ap_len = wcslen(auth_prefix);
    size_t auth_chars = ap_len + wkey_len + 3u;
    wchar_t *wauth = (wchar_t *)malloc(auth_chars * sizeof(wchar_t));
    if (!wauth) {
        secure_zero(wkey, (wkey_len + 1u) * sizeof(wchar_t));
        free(wkey);
        free_stream(s);
        copy_err(err_out, err_cap, err_len_out, "out of memory");
        return B_ERR_INTERNAL;
    }
    memcpy(wauth, auth_prefix, ap_len * sizeof(wchar_t));
    memcpy(wauth + ap_len, wkey, wkey_len * sizeof(wchar_t));
    wauth[ap_len + wkey_len] = L'\r';
    wauth[ap_len + wkey_len + 1u] = L'\n';
    wauth[ap_len + wkey_len + 2u] = L'\0';
    secure_zero(wkey, (wkey_len + 1u) * sizeof(wchar_t));
    free(wkey);

    BOOL hdr_ok = WinHttpAddRequestHeaders(s->hRequest, wauth, (DWORD)(ap_len + wkey_len + 2u),
                                           WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    DWORD hdr_gle = hdr_ok ? 0 : GetLastError();
    secure_zero(wauth, auth_chars * sizeof(wchar_t));
    free(wauth);
    if (!hdr_ok) {
        free_stream(s);
        return classify_winhttp_error(hdr_gle, deadline_ms, err_out, err_cap, err_len_out, "add_auth");
    }

    // 复制请求体到可写缓冲（WinHttpSendRequest 签名接收 LPVOID）。
    void *send_buf = WINHTTP_NO_REQUEST_DATA;
    if (body_len > 0) {
        send_buf = malloc(body_len);
        if (!send_buf) {
            free_stream(s);
            copy_err(err_out, err_cap, err_len_out, "out of memory");
            return B_ERR_INTERNAL;
        }
        memcpy(send_buf, body_ptr, body_len);
    }

    BOOL sent = WinHttpSendRequest(s->hRequest,
                                   WINHTTP_NO_ADDITIONAL_HEADERS,
                                   0,
                                   send_buf,
                                   (DWORD)body_len,
                                   (DWORD)body_len,
                                   0);
    // WinHTTP 可能在接收响应头前重用请求体，保持缓冲区有效。
    BOOL received = sent && WinHttpReceiveResponse(s->hRequest, NULL);
    DWORD gle_io = received ? 0 : GetLastError();
    if (!received) {
        free_stream(s);
        free(send_buf);
        return classify_winhttp_error(gle_io, deadline_ms, err_out, err_cap, err_len_out,
                                      sent ? "receive_response" : "send");
    }
    free(send_buf);

    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    if (!WinHttpQueryHeaders(s->hRequest,
                             WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX,
                             &status_code,
                             &status_size,
                             WINHTTP_NO_HEADER_INDEX)) {
        DWORD gle = GetLastError();
        free_stream(s);
        return classify_winhttp_error(gle, deadline_ms, err_out, err_cap, err_len_out, "query_status");
    }

    wchar_t ra_buf[64];
    DWORD ra_bytes = sizeof(ra_buf);
    if (WinHttpQueryHeaders(s->hRequest,
                            WINHTTP_QUERY_RETRY_AFTER,
                            WINHTTP_HEADER_NAME_BY_INDEX,
                            ra_buf,
                            &ra_bytes,
                            WINHTTP_NO_HEADER_INDEX)) {
        size_t ra_chars = ra_bytes / sizeof(wchar_t);
        if (ra_chars > 64u) {
            ra_chars = 64u;
        }
        *out_retry_after_ms = parse_retry_after_wide_ms(ra_buf, ra_chars);
    }

    *out_handle = (uint64_t)(uintptr_t)s;
    *out_status = (uint16_t)status_code;
    return B_ERR_OK;
}

// 同步增量读取响应体分片：先查 WinHttpQueryDataAvailable，仅读取当前已到达字节数与 out_cap 的较小值，
// 绝不等待填满 16KB 或整个缓冲，确保 SSE 增量握手及时交付。
int32_t brain_curl_read(uint64_t handle,
                        uint8_t *out_buf, size_t out_cap,
                        uint64_t *out_n,
                        uint8_t *out_done,
                        uint8_t *err_out, size_t err_cap,
                        uint64_t *err_len_out) {
    *out_n = 0;
    *out_done = 0;
    *err_len_out = 0;

    BrainWinHttpStream *s = (BrainWinHttpStream *)(uintptr_t)handle;
    if (!s || s->eof) {
        *out_done = 1;
        return B_ERR_OK;
    }

    ULONGLONG now = GetTickCount64();
    if (now >= s->deadline_ms) {
        copy_err(err_out, err_cap, err_len_out, "request timeout");
        return B_ERR_TIMEOUT;
    }
    ULONGLONG rem64 = s->deadline_ms - now;
    DWORD rem_ms = (rem64 > 2147483647ULL) ? 2147483647u : (DWORD)rem64;
    if (rem_ms == 0) {
        rem_ms = 1;
    }
    WinHttpSetOption(s->hRequest, WINHTTP_OPTION_RECEIVE_TIMEOUT, &rem_ms, sizeof(rem_ms));

    DWORD avail = 0;
    if (!WinHttpQueryDataAvailable(s->hRequest, &avail)) {
        DWORD gle = GetLastError();
        return classify_winhttp_error(gle, s->deadline_ms, err_out, err_cap, err_len_out, "query_data");
    }
    if (avail == 0) {
        s->eof = 1;
        *out_done = 1;
        return B_ERR_OK;
    }

    DWORD cap_dw = (out_cap > (size_t)0x7FFFFFFFu) ? (DWORD)0x7FFFFFFFu : (DWORD)out_cap;
    DWORD want = (avail < cap_dw) ? avail : cap_dw;
    // Wine 8 会在耗尽 HTTP chunk 时同步预读下一个 chunk 的头。
    // 先交付除末字节外的内容，让 SSE 可以在服务端暂停时处理已完整的行。
    if (want > 1 && want == avail) {
        --want;
    }
    if (want == 0) {
        return B_ERR_OK;
    }

    DWORD got = 0;
    if (!WinHttpReadData(s->hRequest, out_buf, want, &got)) {
        DWORD gle = GetLastError();
        return classify_winhttp_error(gle, s->deadline_ms, err_out, err_cap, err_len_out, "read_data");
    }
    if (got == 0) {
        s->eof = 1;
        *out_done = 1;
        return B_ERR_OK;
    }

    *out_n = (uint64_t)got;
    *out_done = 0;
    return B_ERR_OK;
}

void brain_curl_close(uint64_t handle) {
    BrainWinHttpStream *s = (BrainWinHttpStream *)(uintptr_t)handle;
    free_stream(s);
}
