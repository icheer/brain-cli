// 轻量 libcurl FFI 传输垫片：编译期使用官方 <curl/curl.h>，运行期仅动态依赖系统 libcurl.so.4。
// 通过 curl_multi 实现真正的增量流式读取（收到任意分片即刻交回 Blood SSE 解析器）；
// 强制开启证书与主机名校验、强制禁止重定向与明文降级，解析实际 Retry-After 响应头，
// 且 Authorization 凭据仅在内存中组装并及时清零，绝不经由 argv。

#include <curl/curl.h>
#include <ctype.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum {
    B_ERR_OK = 0,
    B_ERR_NETWORK = -1,
    B_ERR_TIMEOUT = -2,
    B_ERR_INVALID_HEADER = -3,
    B_ERR_INTERNAL = -4
};

#define B_MAX_PENDING_BYTES (4u * 1024u * 1024u)
#define B_MAX_RETRY_AFTER_SECS 86400ULL

typedef struct {
    CURLM *multi;
    CURL *easy;
    struct curl_slist *headers;
    char *req_body;
    uint8_t *buf;
    size_t buf_len;
    size_t buf_cap;
    size_t buf_pos;
    int got_headers;
    int done;
    int buf_overflow;
    long http_status;
    uint64_t retry_after_ms;
    CURLcode final_code;
    char errbuf[CURL_ERROR_SIZE];
} BrainCurlStream;

static int g_curl_inited = 0;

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

static void copy_err(uint8_t *err_out, size_t err_cap, size_t *err_len_out, const char *msg) {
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
    *err_len_out = n;
}

// 大小写不敏感匹配响应头前缀（例如 "Retry-After:"）。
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

// 解析非负整数秒格式的 Retry-After 响应头（支持 429 预算与退避控制）。
static uint64_t parse_retry_after_header_ms(const char *val, size_t len) {
    size_t i = 0;
    while (i < len && (val[i] == ' ' || val[i] == '\t')) {
        i++;
    }
    while (len > i && (val[len - 1] == '\r' || val[len - 1] == '\n' ||
                       val[len - 1] == ' ' || val[len - 1] == '\t')) {
        len--;
    }
    if (i == len) {
        return 0;
    }
    uint64_t secs = 0;
    for (; i < len; i++) {
        unsigned char c = (unsigned char)val[i];
        if (c < '0' || c > '9') {
            return 0;
        }
        if (secs <= B_MAX_RETRY_AFTER_SECS) {
            secs = secs * 10ULL + (uint64_t)(c - '0');
        }
    }
    if (secs > B_MAX_RETRY_AFTER_SECS) {
        secs = B_MAX_RETRY_AFTER_SECS;
    }
    return secs * 1000ULL;
}

static size_t header_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    BrainCurlStream *s = (BrainCurlStream *)userdata;
    size_t total = size * nmemb;
    if (header_starts_with_ci(ptr, total, "retry-after:")) {
        s->retry_after_ms = parse_retry_after_header_ms(ptr + 12, total - 12);
    }
    if ((total == 2 && ptr[0] == '\r' && ptr[1] == '\n') ||
        (total == 1 && ptr[0] == '\n')) {
        long code = 0;
        if (curl_easy_getinfo(s->easy, CURLINFO_RESPONSE_CODE, &code) == CURLE_OK && code >= 200) {
            s->http_status = code;
            s->got_headers = 1;
        }
    }
    return total;
}

static size_t write_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    BrainCurlStream *s = (BrainCurlStream *)userdata;
    size_t total = size * nmemb;
    if (!s->got_headers) {
        long code = 0;
        if (curl_easy_getinfo(s->easy, CURLINFO_RESPONSE_CODE, &code) == CURLE_OK && code > 0) {
            s->http_status = code;
            s->got_headers = 1;
        }
    }
    if (total == 0) {
        return 0;
    }
    if (s->buf_pos > 0) {
        size_t rem = s->buf_len - s->buf_pos;
        if (rem > 0) {
            memmove(s->buf, s->buf + s->buf_pos, rem);
        }
        s->buf_len = rem;
        s->buf_pos = 0;
    }
    if (total > B_MAX_PENDING_BYTES || s->buf_len > B_MAX_PENDING_BYTES - total) {
        s->buf_overflow = 1;
        return 0;
    }
    size_t need = s->buf_len + total;
    if (need > s->buf_cap) {
        size_t next_cap = s->buf_cap ? s->buf_cap : 16384u;
        while (next_cap < need) {
            next_cap *= 2u;
        }
        uint8_t *nb = (uint8_t *)realloc(s->buf, next_cap);
        if (!nb) {
            s->buf_overflow = 1;
            return 0;
        }
        s->buf = nb;
        s->buf_cap = next_cap;
    }
    memcpy(s->buf + s->buf_len, ptr, total);
    s->buf_len += total;
    return total;
}

static void free_stream(BrainCurlStream *s) {
    if (!s) {
        return;
    }
    if (s->multi && s->easy) {
        curl_multi_remove_handle(s->multi, s->easy);
    }
    if (s->easy) {
        curl_easy_cleanup(s->easy);
    }
    if (s->multi) {
        curl_multi_cleanup(s->multi);
    }
    if (s->headers) {
        for (struct curl_slist *cur = s->headers; cur != NULL; cur = cur->next) {
            if (cur->data) {
                secure_zero(cur->data, strlen(cur->data));
            }
        }
        curl_slist_free_all(s->headers);
    }
    if (s->req_body) {
        free(s->req_body);
    }
    if (s->buf) {
        free(s->buf);
    }
    secure_zero(s->errbuf, sizeof(s->errbuf));
    free(s);
}

static int pump_multi(BrainCurlStream *s, int wait_ms) {
    int still_running = 0;
    CURLMcode mc = curl_multi_perform(s->multi, &still_running);
    if (mc != CURLM_OK) {
        s->done = 1;
        s->final_code = CURLE_RECV_ERROR;
        return -1;
    }
    int msgs = 0;
    CURLMsg *m;
    while ((m = curl_multi_info_read(s->multi, &msgs)) != NULL) {
        if (m->msg == CURLMSG_DONE) {
            s->done = 1;
            s->final_code = m->data.result;
            long code = 0;
            if (!s->got_headers &&
                curl_easy_getinfo(s->easy, CURLINFO_RESPONSE_CODE, &code) == CURLE_OK &&
                code > 0) {
                s->http_status = code;
                s->got_headers = 1;
            }
        }
    }
    if (!s->done && still_running == 0) {
        s->done = 1;
    }
    if (!s->done && wait_ms > 0) {
        int numfds = 0;
        mc = curl_multi_poll(s->multi, NULL, 0, wait_ms, &numfds);
        if (mc != CURLM_OK) {
            s->done = 1;
            s->final_code = CURLE_RECV_ERROR;
            return -1;
        }
    }
    return 0;
}

static int classify_curl_result(const BrainCurlStream *s,
                                uint8_t *err_out,
                                size_t err_cap,
                                size_t *err_len_out) {
    const char *msg = s->errbuf[0] ? s->errbuf : curl_easy_strerror(s->final_code);
    copy_err(err_out, err_cap, err_len_out, msg ? msg : "libcurl error");
    if (s->final_code == CURLE_OPERATION_TIMEDOUT) {
        return B_ERR_TIMEOUT;
    }
    return B_ERR_NETWORK;
}

// 发起流式 POST 请求并推进到响应头到达（或传输失败）；同时返回 HTTP 状态码与 Retry-After 毫秒数。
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
    size_t err_len = 0;
    *out_handle = 0;
    *out_status = 0;
    *out_retry_after_ms = 0;
    *err_len_out = 0;

    if (!g_curl_inited) {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
            copy_err(err_out, err_cap, &err_len, "curl_global_init failed");
            *err_len_out = (uint64_t)err_len;
            return B_ERR_INTERNAL;
        }
        g_curl_inited = 1;
    }

    if (url_len == 0 || key_len == 0 ||
        has_bad_header_or_nul(url_ptr, url_len) ||
        has_bad_header_or_nul(key_ptr, key_len) ||
        has_bad_header_or_nul(ua_ptr, ua_len)) {
        copy_err(err_out, err_cap, &err_len, "invalid URL or HTTP header");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INVALID_HEADER;
    }

    BrainCurlStream *s = (BrainCurlStream *)calloc(1, sizeof(BrainCurlStream));
    if (!s) {
        copy_err(err_out, err_cap, &err_len, "out of memory");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INTERNAL;
    }

    char *url_c = (char *)malloc(url_len + 1);
    char *ua_c = (char *)malloc(ua_len + 1);
    const char *auth_prefix = "Authorization: Bearer ";
    size_t auth_prefix_len = strlen(auth_prefix);
    char *auth_hdr = (char *)malloc(auth_prefix_len + key_len + 1);
    s->req_body = (char *)malloc(body_len + 1);
    if (!url_c || !ua_c || !auth_hdr || !s->req_body) {
        free(url_c);
        free(ua_c);
        if (auth_hdr) {
            secure_zero(auth_hdr, auth_prefix_len + key_len + 1);
            free(auth_hdr);
        }
        free_stream(s);
        copy_err(err_out, err_cap, &err_len, "out of memory");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INTERNAL;
    }

    memcpy(url_c, url_ptr, url_len);
    url_c[url_len] = '\0';
    if (ua_len > 0) {
        memcpy(ua_c, ua_ptr, ua_len);
    }
    ua_c[ua_len] = '\0';
    memcpy(auth_hdr, auth_prefix, auth_prefix_len);
    memcpy(auth_hdr + auth_prefix_len, key_ptr, key_len);
    auth_hdr[auth_prefix_len + key_len] = '\0';
    if (body_len > 0) {
        memcpy(s->req_body, body_ptr, body_len);
    }
    s->req_body[body_len] = '\0';

    s->multi = curl_multi_init();
    s->easy = curl_easy_init();
    if (!s->multi || !s->easy) {
        free(url_c);
        free(ua_c);
        secure_zero(auth_hdr, auth_prefix_len + key_len + 1);
        free(auth_hdr);
        free_stream(s);
        copy_err(err_out, err_cap, &err_len, "libcurl handle initialization failed");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INTERNAL;
    }

    s->headers = curl_slist_append(s->headers, "Content-Type: application/json");
    s->headers = curl_slist_append(s->headers, "Accept: text/event-stream");
    s->headers = curl_slist_append(s->headers, "Expect:");
    s->headers = curl_slist_append(s->headers, auth_hdr);
    secure_zero(auth_hdr, auth_prefix_len + key_len + 1);
    free(auth_hdr);

    if (!s->headers) {
        free(url_c);
        free(ua_c);
        free_stream(s);
        copy_err(err_out, err_cap, &err_len, "failed to allocate request headers");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INTERNAL;
    }

    long connect_ms = (timeout_ms > 10000ULL) ? 10000L : (long)timeout_ms;
    long total_ms = (timeout_ms > 2147483647ULL) ? 2147483647L : (long)timeout_ms;
    if (total_ms <= 0) {
        total_ms = 1;
    }
    if (connect_ms <= 0) {
        connect_ms = 1;
    }

    // 严格安全基线：
    // 1. 强制校验证书与主机名（SSL_VERIFYPEER=1, SSL_VERIFYHOST=2）；
    // 2. 强制禁止重定向跟随（FOLLOWLOCATION=0）；
    // 3. 协议白名单锁死：HTTPS 仅允许 https，显式回环明文仅允许 http，杜绝明文降级；
    // 4. 禁用环境代理覆盖（PROXY=""），避免本机回环被意外劫持。
    curl_easy_setopt(s->easy, CURLOPT_URL, url_c);
    curl_easy_setopt(s->easy, CURLOPT_POST, 1L);
    curl_easy_setopt(s->easy, CURLOPT_POSTFIELDS, s->req_body);
    curl_easy_setopt(s->easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body_len);
    curl_easy_setopt(s->easy, CURLOPT_HTTPHEADER, s->headers);
    curl_easy_setopt(s->easy, CURLOPT_USERAGENT, ua_len > 0 ? ua_c : "brain/blood-0.0.30-slim");
    curl_easy_setopt(s->easy, CURLOPT_PROXY, "");
    curl_easy_setopt(s->easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(s->easy, CURLOPT_TCP_NODELAY, 1L);
    curl_easy_setopt(s->easy, CURLOPT_BUFFERSIZE, 16384L);
    curl_easy_setopt(s->easy, CURLOPT_CONNECTTIMEOUT_MS, connect_ms);
    curl_easy_setopt(s->easy, CURLOPT_TIMEOUT_MS, total_ms);
    curl_easy_setopt(s->easy, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(s->easy, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(s->easy, CURLOPT_FOLLOWLOCATION, 0L);

#ifdef CURLOPT_PROTOCOLS_STR
    if (allow_http) {
        curl_easy_setopt(s->easy, CURLOPT_PROTOCOLS_STR, "http");
        curl_easy_setopt(s->easy, CURLOPT_REDIR_PROTOCOLS_STR, "http");
    } else {
        curl_easy_setopt(s->easy, CURLOPT_PROTOCOLS_STR, "https");
        curl_easy_setopt(s->easy, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    }
#else
    if (allow_http) {
        curl_easy_setopt(s->easy, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTP);
        curl_easy_setopt(s->easy, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTP);
    } else {
        curl_easy_setopt(s->easy, CURLOPT_PROTOCOLS, (long)CURLPROTO_HTTPS);
        curl_easy_setopt(s->easy, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
    }
#endif

    curl_easy_setopt(s->easy, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(s->easy, CURLOPT_HEADERDATA, s);
    curl_easy_setopt(s->easy, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(s->easy, CURLOPT_WRITEDATA, s);
    curl_easy_setopt(s->easy, CURLOPT_ERRORBUFFER, s->errbuf);

    free(url_c);
    free(ua_c);

    if (curl_multi_add_handle(s->multi, s->easy) != CURLM_OK) {
        free_stream(s);
        copy_err(err_out, err_cap, &err_len, "curl_multi_add_handle failed");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INTERNAL;
    }

    while (!s->got_headers && !s->done && (s->buf_len - s->buf_pos) == 0) {
        if (pump_multi(s, 50) != 0) {
            break;
        }
    }

    if (!s->got_headers && s->done && s->final_code != CURLE_OK) {
        int rc = classify_curl_result(s, err_out, err_cap, &err_len);
        *err_len_out = (uint64_t)err_len;
        free_stream(s);
        return rc;
    }

    if (!s->got_headers) {
        copy_err(err_out, err_cap, &err_len,
                 s->errbuf[0] ? s->errbuf : "empty reply from server");
        *err_len_out = (uint64_t)err_len;
        free_stream(s);
        return B_ERR_NETWORK;
    }

    *out_handle = (uint64_t)(uintptr_t)s;
    *out_status = (uint16_t)s->http_status;
    *out_retry_after_ms = s->retry_after_ms;
    return B_ERR_OK;
}

// 增量读取响应体分片：有数据即刻返回（不等待 EOF，不凑满 out_cap）。
int32_t brain_curl_read(uint64_t handle,
                        uint8_t *out_buf, size_t out_cap,
                        uint64_t *out_n,
                        uint8_t *out_done,
                        uint8_t *err_out, size_t err_cap,
                        uint64_t *err_len_out) {
    size_t err_len = 0;
    *out_n = 0;
    *out_done = 0;
    *err_len_out = 0;

    BrainCurlStream *s = (BrainCurlStream *)(uintptr_t)handle;
    if (!s) {
        *out_done = 1;
        return B_ERR_OK;
    }

    while ((s->buf_len - s->buf_pos) == 0 && !s->done) {
        if (pump_multi(s, 50) != 0) {
            break;
        }
    }

    size_t avail = s->buf_len - s->buf_pos;
    if (avail > 0) {
        size_t take = avail < out_cap ? avail : out_cap;
        memcpy(out_buf, s->buf + s->buf_pos, take);
        s->buf_pos += take;
        if (s->buf_pos == s->buf_len) {
            s->buf_pos = 0;
            s->buf_len = 0;
        }
        *out_n = (uint64_t)take;
        *out_done = (s->done && s->buf_pos == s->buf_len && s->final_code == CURLE_OK) ? 1 : 0;
        return B_ERR_OK;
    }

    if (s->buf_overflow) {
        copy_err(err_out, err_cap, &err_len, "response buffer exceeded 4 MiB pending cap");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_NETWORK;
    }

    if (s->final_code != CURLE_OK) {
        int rc = classify_curl_result(s, err_out, err_cap, &err_len);
        *err_len_out = (uint64_t)err_len;
        return rc;
    }

    *out_done = 1;
    return B_ERR_OK;
}

void brain_curl_close(uint64_t handle) {
    BrainCurlStream *s = (BrainCurlStream *)(uintptr_t)handle;
    free_stream(s);
}
