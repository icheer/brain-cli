// 轻量 libcurl FFI 传输垫片：编译期使用官方 <curl/curl.h>，运行期仅动态依赖系统 libcurl.so.4。
// 通过 curl_multi 实现真正的增量流式读取（收到任意分片即刻交回 Blood SSE 解析器）与通用二进制 GET/POST；
// 首次初始化使用 pthread_once 保证多线程安全；
// 强制开启证书与主机名校验、强制禁止重定向与明文降级，解析实际 Retry-After 响应头，
// 且凭据与含查询串 URL 仅在内存中组装并及时清零，错误文案严格脱敏。

#if !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <curl/curl.h>
#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
    B_ERR_OK = 0,
    B_ERR_NETWORK = -1,
    B_ERR_TIMEOUT = -2,
    B_ERR_INVALID_HEADER = -3,
    B_ERR_INTERNAL = -4
};

#define B_MAX_PENDING_BYTES (4u * 1024u * 1024u)
#define B_MAX_RETRY_AFTER_SECS 86400ULL
#define B_MAX_LOCATION_BYTES 4096u

typedef struct {
    CURLM *multi;
    CURL *easy;
    struct curl_slist *headers;
    char *req_body;
    size_t req_body_len;
    uint8_t *buf;
    size_t buf_len;
    size_t buf_cap;
    size_t buf_pos;
    int got_headers;
    int done;
    int buf_overflow;
    long http_status;
    uint64_t retry_after_ms;
    char location[B_MAX_LOCATION_BYTES];
    size_t location_len;
    CURLcode final_code;
    char errbuf[CURL_ERROR_SIZE];
} BrainCurlStream;

static pthread_once_t g_curl_init_once = PTHREAD_ONCE_INIT;
static CURLcode g_curl_init_rc = CURLE_OK;

static void init_curl_global_once(void) {
    g_curl_init_rc = curl_global_init(CURL_GLOBAL_DEFAULT);
}

static int ensure_curl_global_init(void) {
    if (pthread_once(&g_curl_init_once, init_curl_global_once) != 0) {
        return 0;
    }
    return g_curl_init_rc == CURLE_OK;
}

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

static int is_err_token_delim(unsigned char c) {
    return c <= 32 || c == '"' || c == '\'' || c == ')' || c == ',' ||
           c == ';' || c == '<' || c == '>' || c == ']';
}

// 复制并脱敏错误文本，剥离任何 ?query 与 ://userinfo@ 片段防止凭据泄漏。
static void copy_err_sanitized(uint8_t *err_out, size_t err_cap, size_t *err_len_out, const char *msg) {
    if (!err_len_out) {
        return;
    }
    *err_len_out = 0;
    if (!err_out || err_cap == 0 || !msg) {
        return;
    }
    size_t out_i = 0;
    size_t i = 0;
    while (msg[i] != '\0' && out_i < err_cap) {
        if (msg[i] == ':' && msg[i + 1] == '/' && msg[i + 2] == '/') {
            const char *sep = "://";
            for (size_t r = 0; r < 3 && out_i < err_cap; r++) {
                err_out[out_i++] = (uint8_t)sep[r];
            }
            i += 3;
            size_t scan = i;
            size_t at_pos = 0;
            while (msg[scan] != '\0' && msg[scan] != '/' && msg[scan] != '?' &&
                   !is_err_token_delim((unsigned char)msg[scan])) {
                if (msg[scan] == '@') {
                    at_pos = scan;
                }
                scan++;
            }
            if (at_pos > i) {
                const char *rep = "[REDACTED]@";
                for (size_t r = 0; rep[r] != '\0' && out_i < err_cap; r++) {
                    err_out[out_i++] = (uint8_t)rep[r];
                }
                i = at_pos + 1;
            }
        } else if (msg[i] == '?') {
            const char *rep = "?[REDACTED]";
            for (size_t r = 0; rep[r] != '\0' && out_i < err_cap; r++) {
                err_out[out_i++] = (uint8_t)rep[r];
            }
            i++;
            while (msg[i] != '\0' && !is_err_token_delim((unsigned char)msg[i])) {
                i++;
            }
        } else {
            err_out[out_i++] = (uint8_t)msg[i++];
        }
    }
    *err_len_out = out_i;
}

static void copy_err(uint8_t *err_out, size_t err_cap, size_t *err_len_out, const char *msg) {
    copy_err_sanitized(err_out, err_cap, err_len_out, msg);
}

// 大小写不敏感匹配前缀（例如 "Retry-After:"、"Expect:"、"Content-Type:"）。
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
        if (url_len <= plen || memcmp(url_ptr, pfx, plen) != 0) {
            return 0;
        }
        size_t pos = plen;
        size_t digits = 0;
        unsigned long port = 0;
        while (pos < url_len && url_ptr[pos] >= '0' && url_ptr[pos] <= '9') {
            if (digits >= 5) {
                return 0;
            }
            port = port * 10UL + (unsigned long)(url_ptr[pos] - '0');
            digits++;
            pos++;
        }
        if (digits == 0 || port == 0 || port > 65535UL) {
            return 0;
        }
        return pos == url_len || url_ptr[pos] == '/' || url_ptr[pos] == '?';
    }
    const char *pfx = "https://";
    size_t plen = strlen(pfx);
    return url_len > plen && memcmp(url_ptr, pfx, plen) == 0;
}

static int parse_ipv4_octets(const char *s, size_t len, uint8_t out[4]) {
    size_t pos = 0;
    for (int part = 0; part < 4; part++) {
        if (pos >= len) {
            return 0;
        }
        unsigned int val = 0;
        size_t digits = 0;
        while (pos < len && s[pos] >= '0' && s[pos] <= '9') {
            if (digits >= 3) {
                return 0;
            }
            val = val * 10u + (unsigned int)(s[pos] - '0');
            digits++;
            pos++;
        }
        if (digits == 0 || val > 255u) {
            return 0;
        }
        out[part] = (uint8_t)val;
        if (part < 3) {
            if (pos >= len || s[pos] != '.') {
                return 0;
            }
            pos++;
        }
    }
    return pos == len;
}

static int is_ipv6_loopback_str(const char *s, size_t len) {
    if (len == 0) {
        return 0;
    }
    uint16_t groups[8];
    memset(groups, 0, sizeof(groups));
    int left_count = 0;
    int right_count = 0;
    uint16_t right_groups[8];
    int saw_double = 0;
    size_t i = 0;

    if (len >= 2 && s[0] == ':' && s[1] == ':') {
        saw_double = 1;
        i = 2;
        if (i == len) {
            return 0; // "::" is unspecified, not loopback
        }
    } else if (s[0] == ':') {
        return 0;
    }

    while (i < len) {
        if (s[i] == ':') {
            if (saw_double) {
                return 0;
            }
            saw_double = 1;
            i++;
            if (i == len) {
                break;
            }
            continue;
        }
        unsigned int val = 0;
        size_t digits = 0;
        while (i < len) {
            char c = s[i];
            unsigned int d;
            if (c >= '0' && c <= '9') {
                d = (unsigned int)(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                d = (unsigned int)(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                d = (unsigned int)(c - 'A' + 10);
            } else {
                break;
            }
            if (digits >= 4) {
                return 0;
            }
            val = (val << 4) | d;
            digits++;
            i++;
        }
        if (digits == 0) {
            return 0;
        }
        if (!saw_double) {
            if (left_count >= 8) {
                return 0;
            }
            groups[left_count++] = (uint16_t)val;
        } else {
            if (right_count >= 8) {
                return 0;
            }
            right_groups[right_count++] = (uint16_t)val;
        }
        if (i < len) {
            if (s[i] != ':') {
                return 0;
            }
            i++;
            if (i == len) {
                return 0;
            }
        }
    }

    if (saw_double) {
        if (left_count + right_count >= 8) {
            return 0;
        }
        int pad = 8 - left_count - right_count;
        for (int k = 0; k < right_count; k++) {
            groups[left_count + pad + k] = right_groups[k];
        }
    } else if (left_count != 8) {
        return 0;
    }

    for (int k = 0; k < 7; k++) {
        if (groups[k] != 0) {
            return 0;
        }
    }
    return groups[7] == 1;
}

static int eq_ci_n(const char *a, size_t len, const char *lit) {
    size_t l = strlen(lit);
    if (len != l) {
        return 0;
    }
    for (size_t i = 0; i < l; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)lit[i])) {
            return 0;
        }
    }
    return 1;
}

static int ends_with_ci_n(const char *a, size_t len, const char *suffix) {
    size_t sl = strlen(suffix);
    if (len < sl) {
        return 0;
    }
    return eq_ci_n(a + (len - sl), sl, suffix);
}

// 判断目标 URL 的主机是否为本机回环（localhost / *.localhost / 127.0.0.0/8 / ::1），用于强制直连。
static int is_loopback_url(const uint8_t *url_ptr, size_t url_len) {
    const char *u = (const char *)url_ptr;
    size_t start = 0;
    if (url_len > 8 && memcmp(u, "https://", 8) == 0) {
        start = 8;
    } else if (url_len > 7 && memcmp(u, "http://", 7) == 0) {
        start = 7;
    } else {
        return 0;
    }
    size_t end = start;
    while (end < url_len && u[end] != '/' && u[end] != '?' && u[end] != '#') {
        end++;
    }
    for (size_t k = start; k < end; k++) {
        if (u[k] == '@') {
            start = k + 1;
        }
    }
    if (start >= end) {
        return 0;
    }
    const char *host = u + start;
    size_t host_len = end - start;
    if (host[0] == '[') {
        const char *close = (const char *)memchr(host, ']', host_len);
        if (!close || close == host + 1) {
            return 0;
        }
        return is_ipv6_loopback_str(host + 1, (size_t)(close - (host + 1)));
    }
    const char *colon = (const char *)memchr(host, ':', host_len);
    if (colon) {
        host_len = (size_t)(colon - host);
    }
    if (host_len == 0) {
        return 0;
    }
    if (eq_ci_n(host, host_len, "localhost") ||
        eq_ci_n(host, host_len, "localhost.") ||
        ends_with_ci_n(host, host_len, ".localhost") ||
        ends_with_ci_n(host, host_len, ".localhost.")) {
        return 1;
    }
    uint8_t ip4[4];
    if (parse_ipv4_octets(host, host_len, ip4)) {
        return ip4[0] == 127;
    }
    return 0;
}

static int parse_2digits_c(const char *s, int *out) {
    if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') {
        return 0;
    }
    *out = (s[0] - '0') * 10 + (s[1] - '0');
    return 1;
}

static int parse_4digits_c(const char *s, int *out) {
    int hi = 0, lo = 0;
    if (!parse_2digits_c(s, &hi) || !parse_2digits_c(s + 2, &lo)) {
        return 0;
    }
    *out = hi * 100 + lo;
    return 1;
}

static int is_short_weekday_c(const char *s) {
    static const char *const kDays[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    for (int i = 0; i < 7; i++) {
        if (memcmp(s, kDays[i], 3) == 0) {
            return 1;
        }
    }
    return 0;
}

static size_t match_long_weekday_len_c(const char *s, size_t len) {
    static const char *const kDays[7] = {
        "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"
    };
    for (int i = 0; i < 7; i++) {
        size_t dl = strlen(kDays[i]);
        if (len >= dl && memcmp(s, kDays[i], dl) == 0) {
            return dl;
        }
    }
    return 0;
}

static int parse_short_month_c(const char *s) {
    static const char *const kMonths[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    for (int i = 0; i < 12; i++) {
        if (memcmp(s, kMonths[i], 3) == 0) {
            return i + 1;
        }
    }
    return 0;
}

static int parse_hms_c(const char *s, int *hour, int *minute, int *second) {
    if (s[2] != ':' || s[5] != ':') {
        return 0;
    }
    if (!parse_2digits_c(s, hour) || !parse_2digits_c(s + 3, minute) || !parse_2digits_c(s + 6, second)) {
        return 0;
    }
    return *hour >= 0 && *hour <= 23 && *minute >= 0 && *minute <= 59 && *second >= 0 && *second <= 59;
}

static int civil_to_unix_secs_c(int year, int month, int day, int hour, int minute, int second, int64_t *out_secs) {
    if (month < 1 || month > 12) {
        return 0;
    }
    static const int kDim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int dim = kDim[month - 1];
    if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || (year % 400 == 0))) {
        dim = 29;
    }
    if (day < 1 || day > dim) {
        return 0;
    }
    int64_t y = (int64_t)year - (month <= 2 ? 1 : 0);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t m_adj = (int64_t)month + (month > 2 ? -3 : 9);
    int64_t doy = (153 * m_adj + 2) / 5 + (int64_t)day - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    *out_secs = days * 86400LL + (int64_t)hour * 3600LL + (int64_t)minute * 60LL + (int64_t)second;
    return 1;
}

// 解析 Go http.ParseTime 支持的三种 HTTP-date 格式（IMF-fixdate / RFC 850 / ANSIC）。
static int parse_http_date_unix_secs_c(const char *s, size_t len, int64_t *out_secs) {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (len == 29) {
        if (!is_short_weekday_c(s) ||
            s[3] != ',' || s[4] != ' ' || s[7] != ' ' || s[11] != ' ' || s[16] != ' ' ||
            memcmp(s + 25, " GMT", 4) != 0) {
            return 0;
        }
        month = parse_short_month_c(s + 8);
        if (!month || !parse_2digits_c(s + 5, &day) || !parse_4digits_c(s + 12, &year) ||
            !parse_hms_c(s + 17, &hour, &minute, &second)) {
            return 0;
        }
        return civil_to_unix_secs_c(year, month, day, hour, minute, second, out_secs);
    }
    if (len == 24) {
        if (!is_short_weekday_c(s) ||
            s[3] != ' ' || s[7] != ' ' || s[10] != ' ' || s[19] != ' ') {
            return 0;
        }
        month = parse_short_month_c(s + 4);
        if (!month) {
            return 0;
        }
        if (s[8] == ' ') {
            if (s[9] < '0' || s[9] > '9') {
                return 0;
            }
            day = s[9] - '0';
        } else if (!parse_2digits_c(s + 8, &day)) {
            return 0;
        }
        if (!parse_hms_c(s + 11, &hour, &minute, &second) || !parse_4digits_c(s + 20, &year)) {
            return 0;
        }
        return civil_to_unix_secs_c(year, month, day, hour, minute, second, out_secs);
    }
    if (len >= 30 && len <= 33) {
        size_t wlen = match_long_weekday_len_c(s, len);
        if (wlen == 0 || len - wlen != 24) {
            return 0;
        }
        const char *p = s + wlen;
        if (p[0] != ',' || p[1] != ' ' || p[4] != '-' || p[8] != '-' || p[11] != ' ' ||
            memcmp(p + 20, " GMT", 4) != 0) {
            return 0;
        }
        int yy = 0;
        month = parse_short_month_c(p + 5);
        if (!month || !parse_2digits_c(p + 2, &day) || !parse_2digits_c(p + 9, &yy) ||
            !parse_hms_c(p + 12, &hour, &minute, &second)) {
            return 0;
        }
        year = (yy >= 69) ? (1900 + yy) : (2000 + yy);
        return civil_to_unix_secs_c(year, month, day, hour, minute, second, out_secs);
    }
    return 0;
}

static int64_t now_unix_ms_c(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) == 0) {
        return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
    }
    return (int64_t)time(NULL) * 1000LL;
}

// 解析非负整数秒或 HTTP-date 格式的 Retry-After 响应头（对齐 Go RetryAfter 语义）。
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
    const char *trimmed = val + i;
    size_t tlen = len - i;

    int all_digits = 1;
    uint64_t secs = 0;
    for (size_t k = 0; k < tlen; k++) {
        unsigned char c = (unsigned char)trimmed[k];
        if (c < '0' || c > '9') {
            all_digits = 0;
            break;
        }
        if (secs <= B_MAX_RETRY_AFTER_SECS) {
            secs = secs * 10ULL + (uint64_t)(c - '0');
        }
    }
    if (all_digits) {
        if (secs > B_MAX_RETRY_AFTER_SECS) {
            secs = B_MAX_RETRY_AFTER_SECS;
        }
        return secs * 1000ULL;
    }

    int64_t target_secs = 0;
    if (!parse_http_date_unix_secs_c(trimmed, tlen, &target_secs)) {
        return 0;
    }
    int64_t target_ms = target_secs * 1000LL;
    int64_t now_ms = now_unix_ms_c();
    if (target_ms <= now_ms) {
        return 0;
    }
    uint64_t diff_ms = (uint64_t)(target_ms - now_ms);
    uint64_t max_ms = B_MAX_RETRY_AFTER_SECS * 1000ULL;
    return (diff_ms > max_ms) ? max_ms : diff_ms;
}

static size_t header_cb(char *ptr, size_t size, size_t nmemb, void *userdata) {
    BrainCurlStream *s = (BrainCurlStream *)userdata;
    size_t total = size * nmemb;
    if (header_starts_with_ci(ptr, total, "http/")) {
        s->retry_after_ms = 0;
        s->location_len = 0;
    }
    if (header_starts_with_ci(ptr, total, "retry-after:")) {
        s->retry_after_ms = parse_retry_after_header_ms(ptr + 12, total - 12);
    }
    if (header_starts_with_ci(ptr, total, "location:")) {
        const char *val = ptr + 9;
        size_t vlen = total - 9;
        size_t i = 0;
        while (i < vlen && (val[i] == ' ' || val[i] == '\t')) {
            i++;
        }
        while (vlen > i && (val[vlen - 1] == '\r' || val[vlen - 1] == '\n' ||
                            val[vlen - 1] == ' ' || val[vlen - 1] == '\t')) {
            vlen--;
        }
        size_t copy_len = vlen - i;
        if (copy_len > B_MAX_LOCATION_BYTES) {
            copy_len = B_MAX_LOCATION_BYTES;
        }
        if (copy_len > 0) {
            memcpy(s->location, val + i, copy_len);
        }
        s->location_len = copy_len;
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
        secure_zero(s->req_body, s->req_body_len);
        free(s->req_body);
    }
    if (s->buf) {
        free(s->buf);
    }
    secure_zero(s->location, sizeof(s->location));
    secure_zero(s->errbuf, sizeof(s->errbuf));
    free(s);
}

// CLI 进程只执行一条命令。主线程锁存中断后，所有正在等待的请求都需退出。
// 不在信号处理器或其他线程中销毁正在使用的 libcurl 句柄。
static atomic_int cancelled;
void brain_curl_cancel(void) {
    atomic_store(&cancelled, 1);
}

static int pump_multi(BrainCurlStream *s, int wait_ms) {
    if (atomic_load(&cancelled)) {
        s->done = 1;
        s->final_code = CURLE_ABORTED_BY_CALLBACK;
        return -1;
    }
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
    copy_err_sanitized(err_out, err_cap, err_len_out, msg ? msg : "libcurl error");
    if (s->final_code == CURLE_OPERATION_TIMEDOUT) {
        return B_ERR_TIMEOUT;
    }
    return B_ERR_NETWORK;
}

// 解析 CRLF 结尾的多行请求头并逐条加入 curl_slist（拒绝 NUL、裸 CR/LF、空行与无冒号行）。
static int append_crlf_headers(BrainCurlStream *s,
                               const uint8_t *hdrs_ptr, size_t hdrs_len,
                               int *has_expect, int *has_content_type) {
    *has_expect = 0;
    *has_content_type = 0;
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
        if (header_starts_with_ci(line, line_len, "expect:")) {
            *has_expect = 1;
        }
        if (header_starts_with_ci(line, line_len, "content-type:")) {
            *has_content_type = 1;
        }
        char *tmp = (char *)malloc(line_len + 1);
        if (!tmp) {
            return B_ERR_INTERNAL;
        }
        memcpy(tmp, line, line_len);
        tmp[line_len] = '\0';
        struct curl_slist *next = curl_slist_append(s->headers, tmp);
        secure_zero(tmp, line_len + 1);
        free(tmp);
        if (!next) {
            return B_ERR_INTERNAL;
        }
        s->headers = next;
        pos = saw_crlf ? (line_end + 2) : hdrs_len;
    }
    return B_ERR_OK;
}

static int32_t open_common_setup_and_wait(BrainCurlStream *s,
                                          int is_post,
                                          const uint8_t *url_ptr, size_t url_len,
                                          const char *ua_override,
                                          const uint8_t *body_ptr, size_t body_len,
                                          uint64_t timeout_ms,
                                          uint8_t allow_http,
                                          uint64_t *out_handle,
                                          uint16_t *out_status,
                                          uint64_t *out_retry_after_ms,
                                          uint8_t *err_out, size_t err_cap,
                                          uint64_t *err_len_out) {
    size_t err_len = 0;
    char *url_c = (char *)malloc(url_len + 1);
    if (!url_c) {
        free_stream(s);
        copy_err(err_out, err_cap, &err_len, "out of memory");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INTERNAL;
    }
    memcpy(url_c, url_ptr, url_len);
    url_c[url_len] = '\0';

    if (is_post && body_len > 0) {
        s->req_body = (char *)malloc(body_len + 1);
        if (!s->req_body) {
            secure_zero(url_c, url_len + 1);
            free(url_c);
            free_stream(s);
            copy_err(err_out, err_cap, &err_len, "out of memory");
            *err_len_out = (uint64_t)err_len;
            return B_ERR_INTERNAL;
        }
        memcpy(s->req_body, body_ptr, body_len);
        s->req_body[body_len] = '\0';
        s->req_body_len = body_len;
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
    // 4. 本机回环（allow_http 或 localhost/127.0.0.0/8/::1）强制直连（PROXY=""）；
    //    非回环 HTTPS 恢复 libcurl 环境代理支持（HTTPS_PROXY/https_proxy/ALL_PROXY/NO_PROXY）。
    curl_easy_setopt(s->easy, CURLOPT_URL, url_c);
    if (is_post) {
        curl_easy_setopt(s->easy, CURLOPT_POST, 1L);
        curl_easy_setopt(s->easy, CURLOPT_POSTFIELDS, (body_len > 0) ? s->req_body : "");
        curl_easy_setopt(s->easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body_len);
    } else {
        curl_easy_setopt(s->easy, CURLOPT_HTTPGET, 1L);
    }
    if (s->headers) {
        curl_easy_setopt(s->easy, CURLOPT_HTTPHEADER, s->headers);
    }
    if (ua_override) {
        curl_easy_setopt(s->easy, CURLOPT_USERAGENT, ua_override);
    }
    if (allow_http || is_loopback_url(url_ptr, url_len)) {
        curl_easy_setopt(s->easy, CURLOPT_PROXY, "");
    } else {
#ifdef CURLOPT_SUPPRESS_CONNECT_HEADERS
        curl_easy_setopt(s->easy, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
#endif
#ifdef CURLOPT_PROXY_SSL_VERIFYPEER
        curl_easy_setopt(s->easy, CURLOPT_PROXY_SSL_VERIFYPEER, 1L);
#endif
#ifdef CURLOPT_PROXY_SSL_VERIFYHOST
        curl_easy_setopt(s->easy, CURLOPT_PROXY_SSL_VERIFYHOST, 2L);
#endif
    }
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

    secure_zero(url_c, url_len + 1);
    free(url_c);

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
        copy_err_sanitized(err_out, err_cap, &err_len,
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

    if (!ensure_curl_global_init()) {
        copy_err(err_out, err_cap, &err_len, "curl_global_init failed");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INTERNAL;
    }

    if (url_len == 0 || key_len == 0 ||
        has_bad_header_or_nul(url_ptr, url_len) ||
        has_bad_header_or_nul(key_ptr, key_len) ||
        has_bad_header_or_nul(ua_ptr, ua_len) ||
        !url_matches_scheme_policy(url_ptr, url_len, allow_http)) {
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

    char *ua_c = (char *)malloc(ua_len + 1);
    const char *auth_prefix = "Authorization: Bearer ";
    size_t auth_prefix_len = strlen(auth_prefix);
    char *auth_hdr = (char *)malloc(auth_prefix_len + key_len + 1);
    if (!ua_c || !auth_hdr) {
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

    if (ua_len > 0) {
        memcpy(ua_c, ua_ptr, ua_len);
    }
    ua_c[ua_len] = '\0';
    memcpy(auth_hdr, auth_prefix, auth_prefix_len);
    memcpy(auth_hdr + auth_prefix_len, key_ptr, key_len);
    auth_hdr[auth_prefix_len + key_len] = '\0';

    s->multi = curl_multi_init();
    s->easy = curl_easy_init();
    if (!s->multi || !s->easy) {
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
        free(ua_c);
        free_stream(s);
        copy_err(err_out, err_cap, &err_len, "failed to allocate request headers");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INTERNAL;
    }

    const char *ua_use = (ua_len > 0) ? ua_c : "brain/0.14.0";
    int32_t rc = open_common_setup_and_wait(s, 1, url_ptr, url_len, ua_use,
                                            body_ptr, body_len, timeout_ms, allow_http,
                                            out_handle, out_status, out_retry_after_ms,
                                            err_out, err_cap, err_len_out);
    free(ua_c);
    return rc;
}

// 发起通用 GET/POST 二进制请求（全部请求头由调用方以 CRLF 分隔传入）。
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
    size_t err_len = 0;
    *out_handle = 0;
    *out_status = 0;
    *out_retry_after_ms = 0;
    *err_len_out = 0;

    if (!ensure_curl_global_init()) {
        copy_err(err_out, err_cap, &err_len, "curl_global_init failed");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INTERNAL;
    }

    int is_post = 0;
    if (method_len == 4 && memcmp(method_ptr, "POST", 4) == 0) {
        is_post = 1;
    } else if (method_len == 3 && memcmp(method_ptr, "GET", 3) == 0) {
        is_post = 0;
    } else {
        copy_err(err_out, err_cap, &err_len, "unsupported HTTP method");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INVALID_HEADER;
    }

    if (url_len == 0 ||
        has_bad_header_or_nul(url_ptr, url_len) ||
        !url_matches_scheme_policy(url_ptr, url_len, allow_http)) {
        copy_err(err_out, err_cap, &err_len, "invalid URL");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INVALID_HEADER;
    }

    BrainCurlStream *s = (BrainCurlStream *)calloc(1, sizeof(BrainCurlStream));
    if (!s) {
        copy_err(err_out, err_cap, &err_len, "out of memory");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INTERNAL;
    }

    s->multi = curl_multi_init();
    s->easy = curl_easy_init();
    if (!s->multi || !s->easy) {
        free_stream(s);
        copy_err(err_out, err_cap, &err_len, "libcurl handle initialization failed");
        *err_len_out = (uint64_t)err_len;
        return B_ERR_INTERNAL;
    }

    int has_expect = 0;
    int has_content_type = 0;
    if (headers_len > 0) {
        int hrc = append_crlf_headers(s, headers_ptr, headers_len, &has_expect, &has_content_type);
        if (hrc != B_ERR_OK) {
            free_stream(s);
            copy_err(err_out, err_cap, &err_len,
                     hrc == B_ERR_INVALID_HEADER ? "invalid HTTP header" : "out of memory");
            *err_len_out = (uint64_t)err_len;
            return hrc;
        }
    }
    if (!has_expect) {
        struct curl_slist *next = curl_slist_append(s->headers, "Expect:");
        if (!next) {
            free_stream(s);
            copy_err(err_out, err_cap, &err_len, "out of memory");
            *err_len_out = (uint64_t)err_len;
            return B_ERR_INTERNAL;
        }
        s->headers = next;
    }
    if (is_post && !has_content_type) {
        const char *ct_hdr = (body_len > 0) ? "Content-Type: application/octet-stream" : "Content-Type:";
        struct curl_slist *next = curl_slist_append(s->headers, ct_hdr);
        if (!next) {
            free_stream(s);
            copy_err(err_out, err_cap, &err_len, "out of memory");
            *err_len_out = (uint64_t)err_len;
            return B_ERR_INTERNAL;
        }
        s->headers = next;
    }

    return open_common_setup_and_wait(s, is_post, url_ptr, url_len, NULL,
                                      body_ptr, body_len, timeout_ms, allow_http,
                                      out_handle, out_status, out_retry_after_ms,
                                      err_out, err_cap, err_len_out);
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

void brain_curl_get_location(uint64_t handle,
                             uint8_t *out_buf, size_t out_cap,
                             uint64_t *out_len) {
    if (!out_len) {
        return;
    }
    *out_len = 0;
    BrainCurlStream *s = (BrainCurlStream *)(uintptr_t)handle;
    if (!s || !out_buf || out_cap == 0 || s->location_len == 0) {
        return;
    }
    size_t take = s->location_len < out_cap ? s->location_len : out_cap;
    if (take > B_MAX_LOCATION_BYTES) {
        take = B_MAX_LOCATION_BYTES;
    }
    memcpy(out_buf, s->location, take);
    *out_len = (uint64_t)take;
}

void brain_curl_close(uint64_t handle) {
    BrainCurlStream *s = (BrainCurlStream *)(uintptr_t)handle;
    free_stream(s);
}
