// Windows WinHTTP FFI 传输垫片：导出与 curl_shim.c 完全一致的四个函数 ABI，
// 供 slim 构建直接复用 transport_curl.blood（无需携带 libcurl DLL，仅链接系统 -lwinhttp）。
// 安全与流式基线：
// - 保持 WinHTTP 默认严格 TLS 证书与主机名校验（绝不设置 SECURITY_FLAG_IGNORE_*）；
// - 双重关闭自动重定向（WINHTTP_OPTION_REDIRECT_POLICY_NEVER + WINHTTP_DISABLE_REDIRECTS）；
// - 协议锁死：allow_http == 0 时强制 INTERNET_SCHEME_HTTPS + WINHTTP_FLAG_SECURE，杜绝明文降级；
// - 同步增量读采用 WinHttpQueryDataAvailable + WinHttpReadData，按实际到达字节增量读取；
// - 敏感请求头与含查询串 URL 仅在内存中构造并立即清零，拒绝 CR/LF/NUL 注入，完整回收 WinHTTP 句柄。

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <ctype.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>

static volatile LONG cancelled;
void brain_curl_cancel(void) {
    InterlockedExchange(&cancelled, 1);
}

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
#define B_MAX_LOCATION_BYTES 4096u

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

static int header_starts_with_ci(const char *line, size_t len, const char *prefix) {
    size_t plen = strlen(prefix);
    if (len < plen) {
        return 0;
    }
    for (size_t i = 0; i < plen; i++) {
        if (tolower((unsigned char)line[i]) != tolower((unsigned char)prefix[i])) {
            return 0;
        }
    }
    return 1;
}

static int url_matches_scheme_policy(const uint8_t *url_ptr, size_t url_len, uint8_t allow_http) {
    if (allow_http) {
        const char *pfx = "http://127.0.0.1:";
        size_t plen = strlen(pfx);
        return url_len > plen && memcmp(url_ptr, pfx, plen) == 0;
    }
    const char *pfx = "https://";
    size_t plen = strlen(pfx);
    return url_len > plen && memcmp(url_ptr, pfx, plen) == 0;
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

// 预检 CRLF 多行请求头并提取最后一条 User-Agent（若有）以及是否存在 Connection 头。
static int scan_crlf_headers(const uint8_t *hdrs_ptr, size_t hdrs_len,
                             const uint8_t **out_ua_ptr, size_t *out_ua_len,
                             int *out_has_connection) {
    *out_ua_ptr = NULL;
    *out_ua_len = 0;
    *out_has_connection = 0;

    size_t pos = 0;
    while (pos < hdrs_len) {
        size_t line_end = pos;
        int saw_crlf = 0;
        while (line_end < hdrs_len) {
            uint8_t b = hdrs_ptr[line_end];
            if (b == 0 || b == '\n') {
                return B_ERR_INVALID_HEADER;
            }
            if (b == '\r') {
                if (line_end + 1 >= hdrs_len || hdrs_ptr[line_end + 1] != '\n') {
                    return B_ERR_INVALID_HEADER;
                }
                saw_crlf = 1;
                break;
            }
            line_end++;
        }
        size_t line_len = line_end - pos;
        if (line_len == 0) {
            return B_ERR_INVALID_HEADER;
        }
        const char *line = (const char *)(hdrs_ptr + pos);
        const char *colon = (const char *)memchr(line, ':', line_len);
        if (!colon || colon == line) {
            return B_ERR_INVALID_HEADER;
        }
        if (header_starts_with_ci(line, line_len, "connection:")) {
            *out_has_connection = 1;
        }
        if (header_starts_with_ci(line, line_len, "user-agent:")) {
            size_t vs = 11;
            size_t ve = line_len;
            while (vs < ve && (line[vs] == ' ' || line[vs] == '\t')) {
                vs++;
            }
            while (ve > vs && (line[ve - 1] == ' ' || line[ve - 1] == '\t')) {
                ve--;
            }
            *out_ua_ptr = hdrs_ptr + pos + vs;
            *out_ua_len = ve - vs;
        }
        pos = saw_crlf ? (line_end + 2) : hdrs_len;
    }
    return B_ERR_OK;
}

static int apply_crlf_headers(HINTERNET hRequest,
                              const uint8_t *hdrs_ptr, size_t hdrs_len,
                              ULONGLONG deadline_ms,
                              uint8_t *err_out, size_t err_cap,
                              uint64_t *err_len_out) {
    size_t pos = 0;
    while (pos < hdrs_len) {
        size_t line_end = pos;
        int saw_crlf = 0;
        while (line_end < hdrs_len) {
            if (hdrs_ptr[line_end] == '\r') {
                saw_crlf = 1;
                break;
            }
            line_end++;
        }
        size_t line_len = line_end - pos;
        const char *line = (const char *)(hdrs_ptr + pos);
        if (!header_starts_with_ci(line, line_len, "user-agent:")) {
            size_t wlen = 0;
            wchar_t *wline = utf8_to_wide(hdrs_ptr + pos, line_len, &wlen);
            if (!wline) {
                copy_err(err_out, err_cap, err_len_out, "invalid UTF-8 HTTP header");
                return B_ERR_INVALID_HEADER;
            }
            wchar_t *wfull = (wchar_t *)malloc((wlen + 3u) * sizeof(wchar_t));
            if (!wfull) {
                secure_zero(wline, (wlen + 1u) * sizeof(wchar_t));
                free(wline);
                copy_err(err_out, err_cap, err_len_out, "out of memory");
                return B_ERR_INTERNAL;
            }
            memcpy(wfull, wline, wlen * sizeof(wchar_t));
            wfull[wlen] = L'\r';
            wfull[wlen + 1u] = L'\n';
            wfull[wlen + 2u] = L'\0';
            secure_zero(wline, (wlen + 1u) * sizeof(wchar_t));
            free(wline);

            BOOL ok = WinHttpAddRequestHeaders(hRequest, wfull, (DWORD)(wlen + 2u),
                                               WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            DWORD gle = ok ? 0 : GetLastError();
            secure_zero(wfull, (wlen + 3u) * sizeof(wchar_t));
            free(wfull);
            if (!ok) {
                return classify_winhttp_error(gle, deadline_ms, err_out, err_cap, err_len_out, "add_headers");
            }
        }
        pos = saw_crlf ? (line_end + 2) : hdrs_len;
    }
    return B_ERR_OK;
}

static int32_t open_winhttp_internal(int is_post,
                                     int allow_query,
                                     const uint8_t *url_ptr, size_t url_len,
                                     const uint8_t *headers_ptr, size_t headers_len,
                                     const uint8_t *ua_fallback_ptr, size_t ua_fallback_len,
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

    if (url_len == 0 ||
        has_bad_header_or_nul(url_ptr, url_len) ||
        !url_matches_scheme_policy(url_ptr, url_len, allow_http)) {
        copy_err(err_out, err_cap, err_len_out, "invalid URL or HTTP header");
        return B_ERR_INVALID_HEADER;
    }
    if (body_len > (size_t)0xFFFFFFFFu) {
        copy_err(err_out, err_cap, err_len_out, "request body exceeds WinHTTP 4 GiB limit");
        return B_ERR_INTERNAL;
    }

    const uint8_t *ua_ptr = NULL;
    size_t ua_len = 0;
    int has_connection = 0;
    if (headers_len > 0) {
        int sc = scan_crlf_headers(headers_ptr, headers_len, &ua_ptr, &ua_len, &has_connection);
        if (sc != B_ERR_OK) {
            copy_err(err_out, err_cap, err_len_out, "invalid HTTP header");
            return sc;
        }
    }
    if (!ua_ptr && ua_fallback_ptr && ua_fallback_len > 0) {
        ua_ptr = ua_fallback_ptr;
        ua_len = ua_fallback_len;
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

    size_t comp_cap = wurl_len + 1u;
    wchar_t *host_buf = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    wchar_t *path_buf = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    wchar_t *extra_buf = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    wchar_t *user_buf = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    wchar_t *pass_buf = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    if (!host_buf || !path_buf || !extra_buf || !user_buf || !pass_buf) {
        secure_zero(wurl, (wurl_len + 1u) * sizeof(wchar_t));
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
    secure_zero(wurl, (wurl_len + 1u) * sizeof(wchar_t));
    free(wurl);
    secure_zero(user_buf, comp_cap * sizeof(wchar_t));
    secure_zero(pass_buf, comp_cap * sizeof(wchar_t));
    free(user_buf);
    free(pass_buf);

    if (!cracked) {
        secure_zero(extra_buf, comp_cap * sizeof(wchar_t));
        free(host_buf);
        free(path_buf);
        free(extra_buf);
        return classify_winhttp_error(crack_err, deadline_ms, err_out, err_cap, err_len_out, "crack_url");
    }

    int has_fragment = (uc.dwExtraInfoLength > 0 && wcschr(extra_buf, L'#') != NULL);
    if (uc.dwUserNameLength > 0 || uc.dwPasswordLength > 0 || uc.dwHostNameLength == 0 ||
        has_fragment || (!allow_query && uc.dwExtraInfoLength > 0)) {
        secure_zero(extra_buf, comp_cap * sizeof(wchar_t));
        free(host_buf);
        free(path_buf);
        free(extra_buf);
        copy_err(err_out, err_cap, err_len_out, "URL credentials, fragment, or empty host rejected");
        return B_ERR_INVALID_HEADER;
    }

    if (!allow_http && uc.nScheme != INTERNET_SCHEME_HTTPS) {
        secure_zero(extra_buf, comp_cap * sizeof(wchar_t));
        free(host_buf);
        free(path_buf);
        free(extra_buf);
        copy_err(err_out, err_cap, err_len_out, "plaintext HTTP refused when HTTPS is required");
        return B_ERR_NETWORK;
    }
    if (allow_http && uc.nScheme != INTERNET_SCHEME_HTTP) {
        secure_zero(extra_buf, comp_cap * sizeof(wchar_t));
        free(host_buf);
        free(path_buf);
        free(extra_buf);
        copy_err(err_out, err_cap, err_len_out, "unexpected URL scheme");
        return B_ERR_NETWORK;
    }

    wchar_t *wua = NULL;
    if (ua_ptr && ua_len > 0) {
        wua = utf8_to_wide(ua_ptr, ua_len, NULL);
        if (!wua) {
            secure_zero(extra_buf, comp_cap * sizeof(wchar_t));
            free(host_buf);
            free(path_buf);
            free(extra_buf);
            copy_err(err_out, err_cap, err_len_out, "invalid UTF-8 User-Agent");
            return B_ERR_INVALID_HEADER;
        }
    }

    // 拼接路径与可选查询串（path_buf + extra_buf）。
    const wchar_t *base_path = (uc.dwUrlPathLength > 0 && path_buf[0] != L'\0') ? path_buf : L"/";
    size_t bp_len = wcslen(base_path);
    size_t ex_len = uc.dwExtraInfoLength > 0 ? wcslen(extra_buf) : 0u;
    size_t full_path_cap = bp_len + ex_len + 1u;
    wchar_t *full_path = (wchar_t *)malloc(full_path_cap * sizeof(wchar_t));
    if (!full_path) {
        free(wua);
        secure_zero(extra_buf, comp_cap * sizeof(wchar_t));
        free(host_buf);
        free(path_buf);
        free(extra_buf);
        copy_err(err_out, err_cap, err_len_out, "out of memory");
        return B_ERR_INTERNAL;
    }
    memcpy(full_path, base_path, bp_len * sizeof(wchar_t));
    if (ex_len > 0) {
        memcpy(full_path + bp_len, extra_buf, ex_len * sizeof(wchar_t));
    }
    full_path[bp_len + ex_len] = L'\0';
    secure_zero(extra_buf, comp_cap * sizeof(wchar_t));
    free(extra_buf);
    free(path_buf);

    BrainWinHttpStream *s = (BrainWinHttpStream *)calloc(1, sizeof(BrainWinHttpStream));
    if (!s) {
        free(wua);
        secure_zero(full_path, full_path_cap * sizeof(wchar_t));
        free(full_path);
        free(host_buf);
        copy_err(err_out, err_cap, err_len_out, "out of memory");
        return B_ERR_INTERNAL;
    }
    s->deadline_ms = deadline_ms;

    // 显式关闭代理（WINHTTP_ACCESS_TYPE_NO_PROXY），与 curl_shim.c 行为保持一致。
    s->hSession = WinHttpOpen(wua,
                              WINHTTP_ACCESS_TYPE_NO_PROXY,
                              WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS,
                              0);
    free(wua);
    if (!s->hSession) {
        DWORD gle = GetLastError();
        secure_zero(full_path, full_path_cap * sizeof(wchar_t));
        free(full_path);
        free(host_buf);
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
        secure_zero(full_path, full_path_cap * sizeof(wchar_t));
        free(full_path);
        free_stream(s);
        return classify_winhttp_error(gle, deadline_ms, err_out, err_cap, err_len_out, "connect");
    }

    DWORD req_flags = (!allow_http) ? WINHTTP_FLAG_SECURE : 0;
    s->hRequest = WinHttpOpenRequest(s->hConnect,
                                     is_post ? L"POST" : L"GET",
                                     full_path,
                                     NULL,
                                     WINHTTP_NO_REFERER,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     req_flags);
    secure_zero(full_path, full_path_cap * sizeof(wchar_t));
    free(full_path);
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

    if (!has_connection) {
        const wchar_t *conn_hdr = L"Connection: close\r\n";
        if (!WinHttpAddRequestHeaders(s->hRequest, conn_hdr, (DWORD)-1L,
                                      WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) {
            DWORD gle = GetLastError();
            free_stream(s);
            return classify_winhttp_error(gle, deadline_ms, err_out, err_cap, err_len_out, "add_headers");
        }
    }

    if (headers_len > 0) {
        int hrc = apply_crlf_headers(s->hRequest, headers_ptr, headers_len, deadline_ms,
                                     err_out, err_cap, err_len_out);
        if (hrc != B_ERR_OK) {
            free_stream(s);
            return hrc;
        }
    }

    void *send_buf = WINHTTP_NO_REQUEST_DATA;
    DWORD send_len = 0;
    if (is_post && body_len > 0) {
        send_buf = malloc(body_len);
        if (!send_buf) {
            free_stream(s);
            copy_err(err_out, err_cap, err_len_out, "out of memory");
            return B_ERR_INTERNAL;
        }
        memcpy(send_buf, body_ptr, body_len);
        send_len = (DWORD)body_len;
    }

    BOOL sent = WinHttpSendRequest(s->hRequest,
                                   WINHTTP_NO_ADDITIONAL_HEADERS,
                                   0,
                                   send_buf,
                                   send_len,
                                   send_len,
                                   0);
    BOOL received = sent && WinHttpReceiveResponse(s->hRequest, NULL);
    DWORD gle_io = received ? 0 : GetLastError();
    if (send_buf != WINHTTP_NO_REQUEST_DATA) {
        secure_zero(send_buf, body_len);
        free(send_buf);
    }
    if (!received) {
        free_stream(s);
        return classify_winhttp_error(gle_io, deadline_ms, err_out, err_cap, err_len_out,
                                      sent ? "receive_response" : "send");
    }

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

    const char *base_hdrs = "Content-Type: application/json\r\nAccept: text/event-stream\r\nAuthorization: Bearer ";
    size_t bh_len = strlen(base_hdrs);
    size_t hdr_len = bh_len + key_len + 2u;
    uint8_t *hdr_buf = (uint8_t *)malloc(hdr_len);
    if (!hdr_buf) {
        copy_err(err_out, err_cap, err_len_out, "out of memory");
        return B_ERR_INTERNAL;
    }
    memcpy(hdr_buf, base_hdrs, bh_len);
    memcpy(hdr_buf + bh_len, key_ptr, key_len);
    hdr_buf[bh_len + key_len] = '\r';
    hdr_buf[bh_len + key_len + 1u] = '\n';

    const char *default_ua = "brain/blood-0.0.30-slim";
    const uint8_t *use_ua = (ua_len > 0) ? ua_ptr : (const uint8_t *)default_ua;
    size_t use_ua_len = (ua_len > 0) ? ua_len : strlen(default_ua);

    int32_t rc = open_winhttp_internal(1, 0, url_ptr, url_len,
                                       hdr_buf, hdr_len,
                                       use_ua, use_ua_len,
                                       body_ptr, body_len,
                                       timeout_ms, allow_http,
                                       out_handle, out_status, out_retry_after_ms,
                                       err_out, err_cap, err_len_out);
    secure_zero(hdr_buf, hdr_len);
    free(hdr_buf);
    return rc;
}

// 发起通用 GET/POST 二进制请求（全部请求头由调用方以 CRLF 分隔传入，允许查询串）。
int32_t brain_curl_open_raw(const uint8_t *method_ptr, size_t method_len,
                            const uint8_t *url_ptr, size_t url_len,
                            const uint8_t *headers_ptr, size_t headers_len,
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

    int is_post = 0;
    if (method_len == 4 && memcmp(method_ptr, "POST", 4) == 0) {
        is_post = 1;
    } else if (method_len == 3 && memcmp(method_ptr, "GET", 3) == 0) {
        is_post = 0;
    } else {
        copy_err(err_out, err_cap, err_len_out, "unsupported HTTP method");
        return B_ERR_INVALID_HEADER;
    }

    return open_winhttp_internal(is_post, 1, url_ptr, url_len,
                                 headers_ptr, headers_len,
                                 NULL, 0,
                                 body_ptr, body_len,
                                 timeout_ms, allow_http,
                                 out_handle, out_status, out_retry_after_ms,
                                 err_out, err_cap, err_len_out);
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
    if (InterlockedCompareExchange(&cancelled, 0, 0) || now >= s->deadline_ms) {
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

void brain_curl_get_location(uint64_t handle,
                             uint8_t *out_buf, size_t out_cap,
                             uint64_t *out_len) {
    if (!out_len) {
        return;
    }
    *out_len = 0;
    BrainWinHttpStream *s = (BrainWinHttpStream *)(uintptr_t)handle;
    if (!s || !s->hRequest || !out_buf || out_cap == 0) {
        return;
    }
    DWORD loc_bytes = 0;
    WinHttpQueryHeaders(s->hRequest,
                        WINHTTP_QUERY_LOCATION,
                        WINHTTP_HEADER_NAME_BY_INDEX,
                        WINHTTP_NO_OUTPUT_BUFFER,
                        &loc_bytes,
                        WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || loc_bytes == 0 || loc_bytes > 65536u) {
        return;
    }
    size_t wcap = ((size_t)loc_bytes / sizeof(wchar_t)) + 2u;
    wchar_t *wloc = (wchar_t *)calloc(wcap, sizeof(wchar_t));
    if (!wloc) {
        return;
    }
    DWORD actual_bytes = (DWORD)(wcap * sizeof(wchar_t));
    if (!WinHttpQueryHeaders(s->hRequest,
                             WINHTTP_QUERY_LOCATION,
                             WINHTTP_HEADER_NAME_BY_INDEX,
                             wloc,
                             &actual_bytes,
                             WINHTTP_NO_HEADER_INDEX)) {
        secure_zero(wloc, wcap * sizeof(wchar_t));
        free(wloc);
        return;
    }
    size_t wlen = (size_t)actual_bytes / sizeof(wchar_t);
    if (wlen >= wcap) {
        wlen = wcap - 1u;
    }
    size_t i = 0;
    while (i < wlen && (wloc[i] == L' ' || wloc[i] == L'\t')) {
        i++;
    }
    while (wlen > i && (wloc[wlen - 1] == L' ' || wloc[wlen - 1] == L'\t' ||
                        wloc[wlen - 1] == L'\r' || wloc[wlen - 1] == L'\n' ||
                        wloc[wlen - 1] == L'\0')) {
        wlen--;
    }
    if (i < wlen) {
        int need = WideCharToMultiByte(CP_UTF8, 0, wloc + i, (int)(wlen - i), NULL, 0, NULL, NULL);
        if (need > 0) {
            uint8_t *utf8 = (uint8_t *)malloc((size_t)need);
            if (utf8) {
                int written = WideCharToMultiByte(CP_UTF8, 0, wloc + i, (int)(wlen - i),
                                                  (char *)utf8, need, NULL, NULL);
                if (written > 0) {
                    size_t take = (size_t)written;
                    if (take > out_cap) {
                        take = out_cap;
                    }
                    if (take > B_MAX_LOCATION_BYTES) {
                        take = B_MAX_LOCATION_BYTES;
                    }
                    memcpy(out_buf, utf8, take);
                    *out_len = (uint64_t)take;
                }
                secure_zero(utf8, (size_t)need);
                free(utf8);
            }
        }
    }
    secure_zero(wloc, wcap * sizeof(wchar_t));
    free(wloc);
}

void brain_curl_close(uint64_t handle) {
    BrainWinHttpStream *s = (BrainWinHttpStream *)(uintptr_t)handle;
    free_stream(s);
}
