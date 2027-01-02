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
#include <wchar.h>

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

static int parse_2digits_a(const char *s, int *out) {
    if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') {
        return 0;
    }
    *out = (s[0] - '0') * 10 + (s[1] - '0');
    return 1;
}

static int parse_4digits_a(const char *s, int *out) {
    int hi = 0, lo = 0;
    if (!parse_2digits_a(s, &hi) || !parse_2digits_a(s + 2, &lo)) {
        return 0;
    }
    *out = hi * 100 + lo;
    return 1;
}

static int is_short_weekday_a(const char *s) {
    static const char *const kDays[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    for (int i = 0; i < 7; i++) {
        if (memcmp(s, kDays[i], 3) == 0) {
            return 1;
        }
    }
    return 0;
}

static size_t match_long_weekday_len_a(const char *s, size_t len) {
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

static int parse_short_month_a(const char *s) {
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

static int parse_hms_a(const char *s, int *hour, int *minute, int *second) {
    if (s[2] != ':' || s[5] != ':') {
        return 0;
    }
    if (!parse_2digits_a(s, hour) || !parse_2digits_a(s + 3, minute) || !parse_2digits_a(s + 6, second)) {
        return 0;
    }
    return *hour >= 0 && *hour <= 23 && *minute >= 0 && *minute <= 59 && *second >= 0 && *second <= 59;
}

static int civil_to_unix_secs_a(int year, int month, int day, int hour, int minute, int second, int64_t *out_secs) {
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

static int parse_http_date_unix_secs_a(const char *s, size_t len, int64_t *out_secs) {
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (len == 29) {
        if (!is_short_weekday_a(s) ||
            s[3] != ',' || s[4] != ' ' || s[7] != ' ' || s[11] != ' ' || s[16] != ' ' ||
            memcmp(s + 25, " GMT", 4) != 0) {
            return 0;
        }
        month = parse_short_month_a(s + 8);
        if (!month || !parse_2digits_a(s + 5, &day) || !parse_4digits_a(s + 12, &year) ||
            !parse_hms_a(s + 17, &hour, &minute, &second)) {
            return 0;
        }
        return civil_to_unix_secs_a(year, month, day, hour, minute, second, out_secs);
    }
    if (len == 24) {
        if (!is_short_weekday_a(s) ||
            s[3] != ' ' || s[7] != ' ' || s[10] != ' ' || s[19] != ' ') {
            return 0;
        }
        month = parse_short_month_a(s + 4);
        if (!month) {
            return 0;
        }
        if (s[8] == ' ') {
            if (s[9] < '0' || s[9] > '9') {
                return 0;
            }
            day = s[9] - '0';
        } else if (!parse_2digits_a(s + 8, &day)) {
            return 0;
        }
        if (!parse_hms_a(s + 11, &hour, &minute, &second) || !parse_4digits_a(s + 20, &year)) {
            return 0;
        }
        return civil_to_unix_secs_a(year, month, day, hour, minute, second, out_secs);
    }
    if (len >= 30 && len <= 33) {
        size_t wlen = match_long_weekday_len_a(s, len);
        if (wlen == 0 || len - wlen != 24) {
            return 0;
        }
        const char *p = s + wlen;
        if (p[0] != ',' || p[1] != ' ' || p[4] != '-' || p[8] != '-' || p[11] != ' ' ||
            memcmp(p + 20, " GMT", 4) != 0) {
            return 0;
        }
        int yy = 0;
        month = parse_short_month_a(p + 5);
        if (!month || !parse_2digits_a(p + 2, &day) || !parse_2digits_a(p + 9, &yy) ||
            !parse_hms_a(p + 12, &hour, &minute, &second)) {
            return 0;
        }
        year = (yy >= 69) ? (1900 + yy) : (2000 + yy);
        return civil_to_unix_secs_a(year, month, day, hour, minute, second, out_secs);
    }
    return 0;
}

static int64_t win_now_unix_ms(void) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER uli;
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    const uint64_t kEpochDiff100ns = 116444736000000000ULL;
    if (uli.QuadPart <= kEpochDiff100ns) {
        return 0;
    }
    return (int64_t)((uli.QuadPart - kEpochDiff100ns) / 10000ULL);
}

// 解析非负整数秒或 HTTP-date 格式的 Retry-After 宽字符头值（对齐 Go RetryAfter 语义）。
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
    size_t n = len - i;
    if (n >= 128u) {
        return 0;
    }
    char ascii[128];
    int all_digits = 1;
    uint64_t secs = 0;
    for (size_t k = 0; k < n; k++) {
        wchar_t wc = w[i + k];
        if (wc == 0 || wc >= 128) {
            return 0;
        }
        char c = (char)wc;
        ascii[k] = c;
        if (c < '0' || c > '9') {
            all_digits = 0;
        } else if (all_digits && secs <= B_MAX_RETRY_AFTER_SECS) {
            secs = secs * 10ULL + (uint64_t)(c - '0');
        }
    }
    ascii[n] = '\0';
    if (all_digits) {
        if (secs > B_MAX_RETRY_AFTER_SECS) {
            secs = B_MAX_RETRY_AFTER_SECS;
        }
        return secs * 1000ULL;
    }
    int64_t target_secs = 0;
    if (!parse_http_date_unix_secs_a(ascii, n, &target_secs)) {
        return 0;
    }
    int64_t target_ms = target_secs * 1000LL;
    int64_t now_ms = win_now_unix_ms();
    if (target_ms <= now_ms) {
        return 0;
    }
    uint64_t diff_ms = (uint64_t)(target_ms - now_ms);
    uint64_t max_ms = B_MAX_RETRY_AFTER_SECS * 1000ULL;
    return (diff_ms > max_ms) ? max_ms : diff_ms;
}

static wchar_t win_ascii_lower(wchar_t c) {
    if (c >= L'A' && c <= L'Z') {
        return (wchar_t)(c + 32);
    }
    return c;
}

static int win_eq_ci_n(const wchar_t *a, size_t len, const wchar_t *lit) {
    size_t l = wcslen(lit);
    if (len != l) {
        return 0;
    }
    for (size_t i = 0; i < l; i++) {
        if (win_ascii_lower(a[i]) != win_ascii_lower(lit[i])) {
            return 0;
        }
    }
    return 1;
}

static int win_ends_with_ci_n(const wchar_t *a, size_t len, const wchar_t *suffix) {
    size_t sl = wcslen(suffix);
    if (len < sl) {
        return 0;
    }
    return win_eq_ci_n(a + (len - sl), sl, suffix);
}

static int win_parse_ipv4_u32(const wchar_t *s, size_t len, uint32_t *out_ip) {
    uint32_t acc = 0;
    size_t pos = 0;
    for (int part = 0; part < 4; part++) {
        if (pos >= len) {
            return 0;
        }
        unsigned int val = 0;
        size_t digits = 0;
        while (pos < len && s[pos] >= L'0' && s[pos] <= L'9') {
            if (digits >= 3) {
                return 0;
            }
            val = val * 10u + (unsigned int)(s[pos] - L'0');
            digits++;
            pos++;
        }
        if (digits == 0 || val > 255u) {
            return 0;
        }
        acc = (acc << 8) | (uint32_t)val;
        if (part < 3) {
            if (pos >= len || s[pos] != L'.') {
                return 0;
            }
            pos++;
        }
    }
    if (pos != len) {
        return 0;
    }
    *out_ip = acc;
    return 1;
}

static int win_is_ipv6_loopback(const wchar_t *s, size_t len) {
    if (len == 0) {
        return 0;
    }
    uint16_t groups[8];
    memset(groups, 0, sizeof(groups));
    uint16_t right_groups[8];
    int left_count = 0;
    int right_count = 0;
    int saw_double = 0;
    size_t i = 0;

    if (len >= 2 && s[0] == L':' && s[1] == L':') {
        saw_double = 1;
        i = 2;
        if (i == len) {
            return 0;
        }
    } else if (s[0] == L':') {
        return 0;
    }

    while (i < len) {
        if (s[i] == L':') {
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
            wchar_t c = s[i];
            unsigned int d;
            if (c >= L'0' && c <= L'9') {
                d = (unsigned int)(c - L'0');
            } else if (c >= L'a' && c <= L'f') {
                d = (unsigned int)(c - L'a' + 10);
            } else if (c >= L'A' && c <= L'F') {
                d = (unsigned int)(c - L'A' + 10);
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
            if (s[i] != L':') {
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

static int win_is_loopback_host(const wchar_t *host) {
    if (!host) {
        return 0;
    }
    size_t len = wcslen(host);
    if (len == 0) {
        return 0;
    }
    if (len >= 2 && host[0] == L'[' && host[len - 1] == L']') {
        host++;
        len -= 2;
    }
    if (win_is_ipv6_loopback(host, len)) {
        return 1;
    }
    if (win_eq_ci_n(host, len, L"localhost") ||
        win_eq_ci_n(host, len, L"localhost.") ||
        win_ends_with_ci_n(host, len, L".localhost") ||
        win_ends_with_ci_n(host, len, L".localhost.")) {
        return 1;
    }
    uint32_t ip4 = 0;
    if (win_parse_ipv4_u32(host, len, &ip4)) {
        return (ip4 >> 24) == 127u;
    }
    return 0;
}

static wchar_t *win_get_env_wide(const wchar_t *name) {
    DWORD need = GetEnvironmentVariableW(name, NULL, 0);
    if (need == 0 || need > 32768u) {
        return NULL;
    }
    wchar_t *buf = (wchar_t *)calloc((size_t)need + 1u, sizeof(wchar_t));
    if (!buf) {
        return NULL;
    }
    DWORD got = GetEnvironmentVariableW(name, buf, need);
    if (got == 0 || got >= need) {
        secure_zero(buf, ((size_t)need + 1u) * sizeof(wchar_t));
        free(buf);
        return NULL;
    }
    buf[got] = L'\0';
    return buf;
}

static int win_parse_port_w(const wchar_t *s, size_t len, unsigned int *out_port) {
    if (len == 0 || len > 5) {
        return 0;
    }
    unsigned int port = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < L'0' || s[i] > L'9') {
            return 0;
        }
        port = port * 10u + (unsigned int)(s[i] - L'0');
    }
    if (port == 0 || port > 65535u) {
        return 0;
    }
    *out_port = port;
    return 1;
}

static int win_no_proxy_entry_matches(const wchar_t *entry, size_t elen,
                                      const wchar_t *host, size_t hlen,
                                      INTERNET_PORT port) {
    while (elen > 0 && (*entry == L' ' || *entry == L'\t')) {
        entry++;
        elen--;
    }
    while (elen > 0 && (entry[elen - 1] == L' ' || entry[elen - 1] == L'\t')) {
        elen--;
    }
    if (elen == 0) {
        return 0;
    }
    if (elen == 1 && entry[0] == L'*') {
        return 1;
    }

    // IPv4 CIDR（如 10.0.0.0/8）
    const wchar_t *slash = wmemchr(entry, L'/', elen);
    if (slash) {
        uint32_t target_ip = 0, net_ip = 0;
        size_t net_len = (size_t)(slash - entry);
        size_t bits_len = elen - net_len - 1u;
        if (!win_parse_ipv4_u32(host, hlen, &target_ip) ||
            !win_parse_ipv4_u32(entry, net_len, &net_ip) ||
            bits_len == 0 || bits_len > 2) {
            return 0;
        }
        unsigned int bits = 0;
        for (size_t k = 0; k < bits_len; k++) {
            wchar_t c = slash[1u + k];
            if (c < L'0' || c > L'9') {
                return 0;
            }
            bits = bits * 10u + (unsigned int)(c - L'0');
        }
        if (bits > 32u) {
            return 0;
        }
        if (bits == 0u) {
            return 1;
        }
        uint32_t shift = 32u - bits;
        return (target_ip >> shift) == (net_ip >> shift);
    }

    const wchar_t *pat = entry;
    size_t plen = elen;
    if (plen >= 2 && pat[0] == L'[') {
        const wchar_t *close = wmemchr(pat, L']', plen);
        if (close) {
            size_t close_idx = (size_t)(close - pat);
            if (close_idx + 1u < plen && pat[close_idx + 1u] == L':') {
                unsigned int want_port = 0;
                if (!win_parse_port_w(pat + close_idx + 2u, plen - close_idx - 2u, &want_port) ||
                    want_port != (unsigned int)port) {
                    return 0;
                }
            }
            pat = pat + 1u;
            plen = close_idx - 1u;
        }
    } else {
        const wchar_t *colon = wmemchr(pat, L':', plen);
        if (colon) {
            size_t cidx = (size_t)(colon - pat);
            if (!wmemchr(colon + 1u, L':', plen - cidx - 1u)) {
                unsigned int want_port = 0;
                if (!win_parse_port_w(colon + 1u, plen - cidx - 1u, &want_port) ||
                    want_port != (unsigned int)port) {
                    return 0;
                }
                plen = cidx;
            }
        }
    }

    if (plen >= 2 && pat[0] == L'*' && pat[1] == L'.') {
        pat++;
        plen--;
    }
    if (plen == 0) {
        return 0;
    }

    if (pat[0] == L'.') {
        if (hlen < plen) {
            return 0;
        }
        for (size_t k = 0; k < plen; k++) {
            if (win_ascii_lower(host[hlen - plen + k]) != win_ascii_lower(pat[k])) {
                return 0;
            }
        }
        return 1;
    }

    if (hlen == plen) {
        for (size_t k = 0; k < plen; k++) {
            if (win_ascii_lower(host[k]) != win_ascii_lower(pat[k])) {
                return 0;
            }
        }
        return 1;
    }
    if (hlen > plen && host[hlen - plen - 1u] == L'.') {
        for (size_t k = 0; k < plen; k++) {
            if (win_ascii_lower(host[hlen - plen + k]) != win_ascii_lower(pat[k])) {
                return 0;
            }
        }
        return 1;
    }
    return 0;
}

static int win_no_proxy_matches(const wchar_t *host, INTERNET_PORT port, const wchar_t *no_proxy) {
    if (!host || !no_proxy) {
        return 0;
    }
    size_t hlen = wcslen(host);
    if (hlen >= 2 && host[0] == L'[' && host[hlen - 1] == L']') {
        host++;
        hlen -= 2;
    }
    const wchar_t *p = no_proxy;
    while (*p != L'\0') {
        const wchar_t *comma = wcschr(p, L',');
        size_t elen = comma ? (size_t)(comma - p) : wcslen(p);
        if (win_no_proxy_entry_matches(p, elen, host, hlen, port)) {
            return 1;
        }
        if (!comma) {
            break;
        }
        p = comma + 1;
    }
    return 0;
}

typedef struct {
    int use_proxy;
    wchar_t *proxy_server; // host:port 形式，供 WinHttpOpen
    wchar_t *proxy_user;   // 可选代理用户名，用后需 secure_zero
    wchar_t *proxy_pass;   // 可选代理密码，用后需 secure_zero
} WinProxyConfig;

static void free_win_proxy_config(WinProxyConfig *pc) {
    if (!pc) {
        return;
    }
    if (pc->proxy_server) {
        secure_zero(pc->proxy_server, (wcslen(pc->proxy_server) + 1u) * sizeof(wchar_t));
        free(pc->proxy_server);
        pc->proxy_server = NULL;
    }
    if (pc->proxy_user) {
        secure_zero(pc->proxy_user, (wcslen(pc->proxy_user) + 1u) * sizeof(wchar_t));
        free(pc->proxy_user);
        pc->proxy_user = NULL;
    }
    if (pc->proxy_pass) {
        secure_zero(pc->proxy_pass, (wcslen(pc->proxy_pass) + 1u) * sizeof(wchar_t));
        free(pc->proxy_pass);
        pc->proxy_pass = NULL;
    }
    pc->use_proxy = 0;
}

// 从 HTTPS_PROXY / ALL_PROXY / NO_PROXY 解析 WinHTTP 代理配置：
// - 回环目标（localhost / 127.0.0.0/8 / ::1）及命中 NO_PROXY 恒直连；
// - 仅支持 http:// 或无 scheme 的 host[:port] 代理（WinHTTP NAMED_PROXY 通过 HTTP CONNECT 隧道承载 HTTPS）；
// - 不支持的 scheme（如 socks5://、https://）显式报错且不回显代理凭据。
static int resolve_winhttp_proxy(const wchar_t *target_host,
                                 INTERNET_PORT target_port,
                                 uint8_t allow_http,
                                 WinProxyConfig *out_cfg,
                                 uint8_t *err_out, size_t err_cap,
                                 uint64_t *err_len_out) {
    memset(out_cfg, 0, sizeof(*out_cfg));
    if (allow_http || win_is_loopback_host(target_host)) {
        return B_ERR_OK;
    }

    wchar_t *no_proxy = win_get_env_wide(L"NO_PROXY");
    if (no_proxy) {
        int bypassed = win_no_proxy_matches(target_host, target_port, no_proxy);
        secure_zero(no_proxy, (wcslen(no_proxy) + 1u) * sizeof(wchar_t));
        free(no_proxy);
        if (bypassed) {
            return B_ERR_OK;
        }
    }

    wchar_t *raw = win_get_env_wide(L"HTTPS_PROXY");
    if (!raw) {
        raw = win_get_env_wide(L"ALL_PROXY");
    }
    if (!raw) {
        return B_ERR_OK;
    }
    size_t raw_cap = wcslen(raw) + 1u;
    size_t start = 0;
    size_t end = raw_cap - 1u;
    while (start < end && (raw[start] == L' ' || raw[start] == L'\t')) {
        start++;
    }
    while (end > start && (raw[end - 1] == L' ' || raw[end - 1] == L'\t' ||
                           raw[end - 1] == L'\r' || raw[end - 1] == L'\n')) {
        end--;
    }
    if (start == end) {
        secure_zero(raw, raw_cap * sizeof(wchar_t));
        free(raw);
        return B_ERR_OK;
    }

    const wchar_t *trimmed = raw + start;
    size_t tlen = end - start;
    for (size_t k = 0; k < tlen; k++) {
        if (trimmed[k] <= 32 || trimmed[k] == 127) {
            secure_zero(raw, raw_cap * sizeof(wchar_t));
            free(raw);
            copy_err(err_out, err_cap, err_len_out, "invalid proxy URL");
            return B_ERR_NETWORK;
        }
    }

    const wchar_t *scheme_sep = wcsstr(trimmed, L"://");
    int has_scheme = (scheme_sep != NULL && (size_t)(scheme_sep - trimmed) < tlen);
    if (has_scheme) {
        size_t slen = (size_t)(scheme_sep - trimmed);
        if (!win_eq_ci_n(trimmed, slen, L"http")) {
            secure_zero(raw, raw_cap * sizeof(wchar_t));
            free(raw);
            copy_err(err_out, err_cap, err_len_out,
                     "WinHTTP only supports http:// proxy (unsupported proxy scheme)");
            return B_ERR_NETWORK;
        }
    }

    size_t norm_len = has_scheme ? tlen : (7u + tlen);
    wchar_t *norm_url = (wchar_t *)calloc(norm_len + 1u, sizeof(wchar_t));
    if (!norm_url) {
        secure_zero(raw, raw_cap * sizeof(wchar_t));
        free(raw);
        copy_err(err_out, err_cap, err_len_out, "out of memory");
        return B_ERR_INTERNAL;
    }
    if (has_scheme) {
        memcpy(norm_url, trimmed, tlen * sizeof(wchar_t));
    } else {
        memcpy(norm_url, L"http://", 7u * sizeof(wchar_t));
        memcpy(norm_url + 7u, trimmed, tlen * sizeof(wchar_t));
    }
    norm_url[norm_len] = L'\0';
    secure_zero(raw, raw_cap * sizeof(wchar_t));
    free(raw);

    size_t comp_cap = norm_len + 1u;
    wchar_t *phost = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    wchar_t *puser = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    wchar_t *ppass = (wchar_t *)calloc(comp_cap, sizeof(wchar_t));
    if (!phost || !puser || !ppass) {
        secure_zero(norm_url, (norm_len + 1u) * sizeof(wchar_t));
        free(norm_url);
        free(phost);
        free(puser);
        free(ppass);
        copy_err(err_out, err_cap, err_len_out, "out of memory");
        return B_ERR_INTERNAL;
    }

    URL_COMPONENTSW puc;
    memset(&puc, 0, sizeof(puc));
    puc.dwStructSize = sizeof(puc);
    puc.lpszHostName = phost;
    puc.dwHostNameLength = (DWORD)comp_cap;
    puc.lpszUserName = puser;
    puc.dwUserNameLength = (DWORD)comp_cap;
    puc.lpszPassword = ppass;
    puc.dwPasswordLength = (DWORD)comp_cap;

    BOOL ok = WinHttpCrackUrl(norm_url, (DWORD)norm_len, 0, &puc);
    secure_zero(norm_url, (norm_len + 1u) * sizeof(wchar_t));
    free(norm_url);

    if (!ok || puc.dwHostNameLength == 0 || puc.nScheme != INTERNET_SCHEME_HTTP) {
        secure_zero(phost, comp_cap * sizeof(wchar_t));
        secure_zero(puser, comp_cap * sizeof(wchar_t));
        secure_zero(ppass, comp_cap * sizeof(wchar_t));
        free(phost);
        free(puser);
        free(ppass);
        copy_err(err_out, err_cap, err_len_out, "invalid proxy URL");
        return B_ERR_NETWORK;
    }

    INTERNET_PORT pport = (puc.nPort != 0) ? puc.nPort : INTERNET_DEFAULT_HTTP_PORT;
    int need_brackets = (wcschr(phost, L':') != NULL && phost[0] != L'[');
    size_t srv_cap = wcslen(phost) + 16u;
    wchar_t *srv = (wchar_t *)calloc(srv_cap, sizeof(wchar_t));
    if (!srv) {
        secure_zero(phost, comp_cap * sizeof(wchar_t));
        secure_zero(puser, comp_cap * sizeof(wchar_t));
        secure_zero(ppass, comp_cap * sizeof(wchar_t));
        free(phost);
        free(puser);
        free(ppass);
        copy_err(err_out, err_cap, err_len_out, "out of memory");
        return B_ERR_INTERNAL;
    }
    if (need_brackets) {
        _snwprintf(srv, srv_cap - 1u, L"[%ls]:%u", phost, (unsigned int)pport);
    } else {
        _snwprintf(srv, srv_cap - 1u, L"%ls:%u", phost, (unsigned int)pport);
    }
    secure_zero(phost, comp_cap * sizeof(wchar_t));
    free(phost);

    out_cfg->use_proxy = 1;
    out_cfg->proxy_server = srv;
    if (puc.dwUserNameLength > 0) {
        out_cfg->proxy_user = puser;
        out_cfg->proxy_pass = ppass;
    } else {
        secure_zero(puser, comp_cap * sizeof(wchar_t));
        secure_zero(ppass, comp_cap * sizeof(wchar_t));
        free(puser);
        free(ppass);
    }
    return B_ERR_OK;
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

    // 环境代理策略：本机回环与命中 NO_PROXY 恒直连；非回环 HTTPS 按 HTTPS_PROXY/ALL_PROXY 走 NAMED_PROXY（HTTP CONNECT 隧道）。
    WinProxyConfig proxy_cfg;
    int prc = resolve_winhttp_proxy(host_buf, uc.nPort, allow_http, &proxy_cfg,
                                    err_out, err_cap, err_len_out);
    if (prc != B_ERR_OK) {
        free(wua);
        secure_zero(full_path, full_path_cap * sizeof(wchar_t));
        free(full_path);
        free(host_buf);
        free_stream(s);
        return prc;
    }

    if (proxy_cfg.use_proxy) {
        s->hSession = WinHttpOpen(wua,
                                  WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                  proxy_cfg.proxy_server,
                                  L"localhost;127.0.0.1;[::1]",
                                  0);
    } else {
        s->hSession = WinHttpOpen(wua,
                                  WINHTTP_ACCESS_TYPE_NO_PROXY,
                                  WINHTTP_NO_PROXY_NAME,
                                  WINHTTP_NO_PROXY_BYPASS,
                                  0);
    }
    free(wua);
    if (!s->hSession) {
        DWORD gle = GetLastError();
        free_win_proxy_config(&proxy_cfg);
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
        free_win_proxy_config(&proxy_cfg);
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
        free_win_proxy_config(&proxy_cfg);
        free_stream(s);
        return classify_winhttp_error(gle, deadline_ms, err_out, err_cap, err_len_out, "open_request");
    }

    if (proxy_cfg.use_proxy && proxy_cfg.proxy_user && proxy_cfg.proxy_user[0] != L'\0') {
#ifdef WINHTTP_OPTION_PROXY_USERNAME
        WinHttpSetOption(s->hRequest, WINHTTP_OPTION_PROXY_USERNAME,
                         proxy_cfg.proxy_user, (DWORD)wcslen(proxy_cfg.proxy_user));
#endif
#ifdef WINHTTP_OPTION_PROXY_PASSWORD
        if (proxy_cfg.proxy_pass) {
            WinHttpSetOption(s->hRequest, WINHTTP_OPTION_PROXY_PASSWORD,
                             proxy_cfg.proxy_pass, (DWORD)wcslen(proxy_cfg.proxy_pass));
        }
#endif
    }
    free_win_proxy_config(&proxy_cfg);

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

    wchar_t ra_buf[128];
    DWORD ra_bytes = sizeof(ra_buf);
    if (WinHttpQueryHeaders(s->hRequest,
                            WINHTTP_QUERY_RETRY_AFTER,
                            WINHTTP_HEADER_NAME_BY_INDEX,
                            ra_buf,
                            &ra_bytes,
                            WINHTTP_NO_HEADER_INDEX)) {
        size_t ra_chars = ra_bytes / sizeof(wchar_t);
        if (ra_chars > 128u) {
            ra_chars = 128u;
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

    const char *default_ua = "brain/0.14.0";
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
