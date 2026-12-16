#include "update_http.h"

#include <cstring>
#include <mutex>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#else
#include <dlfcn.h>
#endif

namespace {

bool is_https(const std::string &url) {
    return url.compare(0, 8, "https://") == 0;
}

#ifdef _WIN32

std::wstring widen(const std::string &text) {
    if (text.empty())
        return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

std::string narrow(const wchar_t *text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1)
        return std::string();
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
    return out;
}

/* Closes a WinHTTP handle at the end of its scope. */
struct Handle {
    HINTERNET h = nullptr;
    ~Handle() {
        if (h)
            WinHttpCloseHandle(h);
    }
};

int request(const std::string &url, const std::string &user_agent, std::string *location, std::string *why) {
    const std::wstring wide = widen(url);
    wchar_t host[256] = {}, path[2048] = {};
    URL_COMPONENTS parts = {};
    parts.dwStructSize = sizeof(parts);
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS) {
        *why = "the address is not HTTPS";
        return 0;
    }
    Handle session{WinHttpOpen(widen(user_agent).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h) {
        *why = "WinHTTP cannot be opened";
        return 0;
    }
    WinHttpSetTimeouts(session.h, 10000, 10000, 10000, 10000);
    Handle connection{WinHttpConnect(session.h, host, parts.nPort, 0)};
    Handle req{connection.h ? WinHttpOpenRequest(connection.h, L"HEAD", path, nullptr, WINHTTP_NO_REFERER,
                                                 WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                            : nullptr};
    if (!req.h) {
        *why = "the request cannot be made";
        return 0;
    }
    DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    WinHttpSetOption(req.h, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof(off));
    if (!WinHttpSendRequest(req.h, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr)) {
        *why = "no answer came (error " + std::to_string(GetLastError()) + ")";
        return 0;
    }
    DWORD code = 0, size = sizeof(code);
    WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &code, &size, WINHTTP_NO_HEADER_INDEX);
    wchar_t where[2048] = {};
    DWORD where_size = sizeof(where);
    if (WinHttpQueryHeaders(req.h, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, where, &where_size,
                            WINHTTP_NO_HEADER_INDEX))
        *location = narrow(where);
    return static_cast<int>(code);
}

#else

/* libcurl's interface, as much of it as the check uses. The numbers are those of curl.h. */
typedef void CURL;
enum {
    ZCURLOPT_URL = 10002,
    ZCURLOPT_USERAGENT = 10018,
    ZCURLOPT_TIMEOUT = 13,
    ZCURLOPT_CONNECTTIMEOUT = 78,
    ZCURLOPT_NOBODY = 44,
    ZCURLOPT_FOLLOWLOCATION = 52,
    ZCURLOPT_NOSIGNAL = 99,
    ZCURLOPT_PROTOCOLS = 181,
    ZCURLOPT_PROTOCOLS_STR = 10318,
    ZCURLINFO_RESPONSE_CODE = 0x200002,
    ZCURLINFO_REDIRECT_URL = 0x100000 + 31,
    ZCURL_GLOBAL_DEFAULT = 3
};
constexpr long ZCURLPROTO_HTTPS = 2L;

struct Curl {
    void *library = nullptr;
    bool tried = false;
    int (*global_init)(long) = nullptr;
    CURL *(*easy_init)(void) = nullptr;
    int (*easy_setopt)(CURL *, int, ...) = nullptr;
    int (*easy_perform)(CURL *) = nullptr;
    int (*easy_getinfo)(CURL *, int, ...) = nullptr;
    void (*easy_cleanup)(CURL *) = nullptr;
    const char *(*easy_strerror)(int) = nullptr;
};
Curl g_curl;
std::mutex g_curl_lock;

/* Loads libcurl once, by the names the systems give it. False when none is there or one lacks a
 * function: the check then says so. libcurl stays loaded, as unloading it is not safe. */
bool curl_load(std::string *why) {
    std::lock_guard<std::mutex> hold(g_curl_lock);
    if (g_curl.tried) {
        if (!g_curl.library)
            *why = "libcurl is not installed";
        return g_curl.library != nullptr;
    }
    g_curl.tried = true;
#ifdef __APPLE__
    const char *names[] = {"libcurl.4.dylib", "libcurl.dylib", "/usr/lib/libcurl.4.dylib"};
#else
    const char *names[] = {"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so", "libcurl-nss.so.4"};
#endif
    void *library = nullptr;
    for (const char *name : names)
        if ((library = dlopen(name, RTLD_NOW | RTLD_LOCAL)) != nullptr)
            break;
    if (!library) {
        *why = "libcurl is not installed";
        return false;
    }
    Curl c;
    c.library = library;
    c.tried = true;
    bool complete = true;
#define ZCURL_FIND(field, symbol)                                                                                      \
    *reinterpret_cast<void **>(&c.field) = dlsym(library, symbol);                                                     \
    complete = complete && c.field;
    ZCURL_FIND(global_init, "curl_global_init")
    ZCURL_FIND(easy_init, "curl_easy_init")
    ZCURL_FIND(easy_setopt, "curl_easy_setopt")
    ZCURL_FIND(easy_perform, "curl_easy_perform")
    ZCURL_FIND(easy_getinfo, "curl_easy_getinfo")
    ZCURL_FIND(easy_cleanup, "curl_easy_cleanup")
    ZCURL_FIND(easy_strerror, "curl_easy_strerror")
#undef ZCURL_FIND
    if (!complete || c.global_init(ZCURL_GLOBAL_DEFAULT) != 0) {
        dlclose(library);
        *why = "libcurl cannot be used";
        return false;
    }
    g_curl = c;
    return true;
}

int request(const std::string &url, const std::string &user_agent, std::string *location, std::string *why) {
    if (!curl_load(why))
        return 0;
    CURL *curl = g_curl.easy_init();
    if (!curl) {
        *why = "libcurl cannot start a request";
        return 0;
    }
    /* libcurl 7.85 names the protocols, older ones take a mask: a request that neither limits is not sent. */
    if (g_curl.easy_setopt(curl, ZCURLOPT_PROTOCOLS_STR, "https") != 0 &&
        g_curl.easy_setopt(curl, ZCURLOPT_PROTOCOLS, ZCURLPROTO_HTTPS) != 0) {
        g_curl.easy_cleanup(curl);
        *why = "libcurl cannot be limited to HTTPS";
        return 0;
    }
    g_curl.easy_setopt(curl, ZCURLOPT_URL, url.c_str());
    g_curl.easy_setopt(curl, ZCURLOPT_USERAGENT, user_agent.c_str());
    g_curl.easy_setopt(curl, ZCURLOPT_NOBODY, 1L);
    g_curl.easy_setopt(curl, ZCURLOPT_FOLLOWLOCATION, 0L);
    g_curl.easy_setopt(curl, ZCURLOPT_NOSIGNAL, 1L);
    g_curl.easy_setopt(curl, ZCURLOPT_CONNECTTIMEOUT, 10L);
    g_curl.easy_setopt(curl, ZCURLOPT_TIMEOUT, 20L);
    long code = 0;
    const int result = g_curl.easy_perform(curl);
    if (result == 0) {
        g_curl.easy_getinfo(curl, ZCURLINFO_RESPONSE_CODE, &code);
        const char *where = nullptr;
        g_curl.easy_getinfo(curl, ZCURLINFO_REDIRECT_URL, &where);
        if (where)
            *location = where;
    } else {
        *why = std::string("no answer came: ") + (g_curl.easy_strerror ? g_curl.easy_strerror(result) : "");
    }
    g_curl.easy_cleanup(curl);
    return static_cast<int>(code);
}

#endif

} // namespace

int update_http_redirect(const std::string &url, const std::string &user_agent, std::string *location,
                         std::string *why) {
    location->clear();
    if (!is_https(url)) {
        *why = "the address is not HTTPS";
        return 0;
    }
    return request(url, user_agent, location, why);
}
