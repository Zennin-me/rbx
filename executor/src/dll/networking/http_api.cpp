#include "../vm/api.hpp"
#include "../vm/call_helpers.hpp"
#include "../filesystem/filesystem.hpp"
#include <winhttp.h>
#include <atomic>
#include <cwctype>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

static double NumArg(int i) {
    TValue* a = Arg(i);
    if (!a || a->tt != TT_NUMBER) return 0;
    double d = 0;
    memcpy(&d, &a->val, 8);
    return d;
}

static bool HasHttpScheme(const std::string& url) {
    auto starts = [&](const char* p) {
        size_t i = 0;
        for (; p[i]; ++i) {
            if (i >= url.size()) return false;
            if (std::tolower((unsigned char)url[i]) != (unsigned char)p[i]) return false;
        }
        return true;
    };
    return starts("http://") || starts("https://");
}

static void RequireHttpUrl(const std::string& url) {
    if (url.empty() || !HasHttpScheme(url)) RaiseLuaError("unsupported URL scheme");
}

static std::string BuildHeaders(const std::string& ua, bool robloxUa) {
    std::string place = "0", job;
    std::vector<TValue> id;
    if (CallHelper("http_identity", {}, id) && id.size() >= 2) {
        place = TVString(id[0]);
        job = TVString(id[1]);
    }
    if (place.empty()) place = "0";
    if (job.empty()) {
        static std::string fallback;
        static std::atomic<bool> init{false};
        if (!init.exchange(true)) {
            uint64_t a = (uint64_t)GetCurrentProcessId() * 0x9E3779B97F4A7C15ULL;
            uint64_t b = GetTickCount64() * 0xBF58476D1CE4E5B9ULL;
            char buf[64];
            snprintf(buf, sizeof(buf), "%08llX-%04llX-%04llX-%04llX-%012llX",
                     (unsigned long long)(a >> 32), (unsigned long long)((a >> 16) & 0xFFFF),
                     (unsigned long long)(a & 0xFFFF), (unsigned long long)((b >> 48) & 0xFFFF),
                     (unsigned long long)(b & 0xFFFFFFFFFFFFULL));
            fallback = buf;
        }
        job = fallback;
    }
    std::string h;
    h += "User-Agent: " + (robloxUa ? std::string("Roblox/WinInet") : ua) + "\r\n";
    h += "Roblox-Place-Id: " + place + "\r\n";
    h += "Roblox-Game-Id: " + job + "\r\n";
    h += "Roblox-Session-Id: {\"GameId\":\"" + job + "\",\"PlaceId\":\"" + place + "\"}\r\n";
    // Executor fingerprint headers used by Luarmor/Luraph-class auth services
    // to bind keys and whitelists to a device. User-supplied headers replace
    // these defaults when explicitly provided.
    std::string hwid = GetExecutorHwid();
    if (!hwid.empty()) h += "Syn-Fingerprint: " + hwid + "\r\n";
    std::string uid = GetExecutorUserId();
    if (!uid.empty()) h += "Syn-User-Identifier: " + uid + "\r\n";
    return h;
}

static void ApplyHeaders(HINTERNET req, const std::string& headers, bool robloxUa) {
    // Luarmor auth endpoints reject unknown User-Agents (e.g. executor
    // brand strings) with HTTP 403; present the standard Roblox UA.
    std::wstring defaults = Utf8ToWide(BuildHeaders("Roblox/WinInet", robloxUa));
    if (!defaults.empty())
        WinHttpAddRequestHeaders(req, defaults.c_str(), (DWORD)defaults.size(),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    if (!headers.empty()) {
        std::wstring wh = Utf8ToWide(headers);
        WinHttpAddRequestHeaders(req, wh.c_str(), (DWORD)wh.size(),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }
}

int __fastcall fn_request(void*) {
    TValue* opt = Arg(1);
    if (!opt || opt->tt != TT_TABLE) return RaiseLuaError("invalid URL");
    std::vector<TValue> r;
    if (!CallHelper("request_parse", { *opt }, r) || r.size() < 5) return RaiseLuaError("invalid URL");
    std::string url = TVString(r[0]), method = TVString(r[1]), body = TVString(r[2]), headers = TVString(r[3]);
    // Reject non-string Url values (including proxy tables with __tostring
    // metamethods) without invoking any Lua coercion metamethod.
    if (TVString(r[4]) != "1" || url.empty()) return RaiseLuaError("invalid URL");
    RequireHttpUrl(url);
    for (char& c : method) c = (char)toupper((unsigned char)c);
    if (method.empty()) method = "GET";

    std::wstring wurl = Utf8ToWide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {0}, path[2048] = {0};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 2047;
    if (!WinHttpCrackUrl(wurl.c_str(), (DWORD)wurl.size(), 0, &uc)) return RaiseLuaError("invalid URL");
    bool https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    HINTERNET hSession = WinHttpOpen(L"bewst.me/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) LRET(tvNil());
    WinHttpSetTimeouts(hSession, 10000, 10000, 15000, 15000);
    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    std::wstring wmethod = Utf8ToWide(method);
    HINTERNET hRequest = hConnect
        ? WinHttpOpenRequest(hConnect, wmethod.c_str(), path[0] ? path : L"/", nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0)
        : nullptr;
    bool ok = false;
    DWORD status = 0;
    std::string respBody;
    std::string respHeaders;
    if (hRequest) {
        ApplyHeaders(hRequest, headers, false);
        bool hasBody = !body.empty() || wmethod == L"POST" || wmethod == L"PUT" || wmethod == L"PATCH";
        BOOL sent = WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                       hasBody ? (LPVOID)body.data() : WINHTTP_NO_REQUEST_DATA,
                                       hasBody ? (DWORD)body.size() : 0,
                                       hasBody ? (DWORD)body.size() : 0, 0);
        if (sent && WinHttpReceiveResponse(hRequest, nullptr)) {
            ok = true;
            DWORD stSize = sizeof(status);
            WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &stSize, WINHTTP_NO_HEADER_INDEX);
            DWORD hlen = 0;
            WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                                WINHTTP_NO_OUTPUT_BUFFER, &hlen, WINHTTP_NO_HEADER_INDEX);
            if (hlen) {
                std::wstring raw(hlen / sizeof(wchar_t), L'\0');
                if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                                        raw.data(), &hlen, WINHTTP_NO_HEADER_INDEX)) {
                    raw.resize(wcslen(raw.c_str()));
                    respHeaders = WideToUtf8(raw);
                }
            }
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
                std::string chunk(avail, '\0');
                DWORD got = 0;
                if (!WinHttpReadData(hRequest, chunk.data(), avail, &got) || got == 0) break;
                respBody.append(chunk.data(), got);
            }
        }
    }
    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    if (!ok) LRET(tvNil());

    std::vector<TValue> hargs = {
        tvBool(true), tvNum((double)status), MakeString(respBody), MakeString(respHeaders), MakeString("OK")
    };
    std::vector<TValue> rr;
    if (CallHelper("response_build", hargs, rr) && !rr.empty()) LRET(rr[0]);
    LRET(tvNil());
}

static bool HttpFetchSimple(const std::string& method, const std::string& url, const std::string& body,
                            std::string& respBody, DWORD& status, const std::wstring& defaultHeaders,
                            const std::string& extraHeaders) {
    std::wstring wurl = Utf8ToWide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {0}, path[4096] = {0};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4095;
    if (!WinHttpCrackUrl(wurl.c_str(), (DWORD)wurl.size(), 0, &uc)) return false;
    bool https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    HINTERNET hSession = WinHttpOpen(L"Roblox/WinInet", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    WinHttpSetTimeouts(hSession, 10000, 10000, 15000, 15000);
    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    std::wstring wmethod = Utf8ToWide(method);
    std::transform(wmethod.begin(), wmethod.end(), wmethod.begin(), towupper);
    HINTERNET hRequest = hConnect
        ? WinHttpOpenRequest(hConnect, wmethod.c_str(), path[0] ? path : L"/", nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0)
        : nullptr;
    bool ok = false;
    status = 0;
    respBody.clear();
    if (hRequest) {
        if (!defaultHeaders.empty())
            WinHttpAddRequestHeaders(hRequest, defaultHeaders.c_str(), (DWORD)defaultHeaders.size(),
                                     WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        if (!extraHeaders.empty()) {
            std::wstring wh = Utf8ToWide(extraHeaders);
            WinHttpAddRequestHeaders(hRequest, wh.c_str(), (DWORD)wh.size(),
                                     WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        }
        bool hasBody = !body.empty();
        BOOL sent = WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                       hasBody ? (LPVOID)body.data() : WINHTTP_NO_REQUEST_DATA,
                                       hasBody ? (DWORD)body.size() : 0,
                                       hasBody ? (DWORD)body.size() : 0, 0);
        if (sent && WinHttpReceiveResponse(hRequest, nullptr)) {
            ok = true;
            DWORD stSize = sizeof(status);
            WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &stSize, WINHTTP_NO_HEADER_INDEX);
            DWORD avail = 0;
            while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
                std::string chunk(avail, '\0');
                DWORD got = 0;
                if (!WinHttpReadData(hRequest, chunk.data(), avail, &got) || got == 0) break;
                respBody.append(chunk.data(), got);
            }
        }
    }
    if (hRequest) WinHttpCloseHandle(hRequest);
    if (hConnect) WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return ok;
}

int __fastcall fn_ns_http_get(void*) {
    TValue* a1 = Arg(1);
    TValue* a2 = Arg(2);
    std::string url;
    if (a1 && a1->tt == TT_STRING) url = ArgStr(1);
    else if (a2 && a2->tt == TT_STRING) url = ArgStr(2);
    RequireHttpUrl(url);
    std::string body;
    DWORD status = 0;
    std::wstring defHeaders = Utf8ToWide(BuildHeaders("Roblox/WinInet", true));
    if (!HttpFetchSimple("GET", url, "", body, status, defHeaders, "") || status < 200 || status >= 300) {
        PushTV(tvNil());
        PushString("http request failed");
        return 2;
    }
    PushString(body);
    return 1;
}

// ---- WebSocket (WinHTTP) ----

struct WsMessage {
    int kind = 0; // 1 = message, 2 = closed, 3 = error
    std::string data;
    bool binary = false;
};

struct WsClient {
    HINTERNET session = nullptr;
    HINTERNET connect = nullptr;
    HINTERNET ws = nullptr;
    std::thread recv;
    std::mutex mtx;
    std::deque<WsMessage> queue;
    std::atomic<bool> stop{false};

    ~WsClient() { Stop(); }

    void Stop() {
        bool expected = false;
        if (!stop.compare_exchange_strong(expected, true)) return;
        // Ask the peer to close and let the receive loop observe the close
        // frame (or error) before the handle is torn down; closing a WinHTTP
        // WebSocket handle concurrently with WinHttpWebSocketReceive can crash.
        if (ws) {
            WinHttpWebSocketShutdown(ws, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
        }
        if (recv.joinable()) recv.join();
        if (ws) {
            WinHttpWebSocketClose(ws, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
            WinHttpCloseHandle(ws);
            ws = nullptr;
        }
        if (connect) { WinHttpCloseHandle(connect); connect = nullptr; }
        if (session) { WinHttpCloseHandle(session); session = nullptr; }
    }

    void Push(WsMessage m) {
        std::lock_guard<std::mutex> lk(mtx);
        if (queue.size() < 1024) queue.push_back(std::move(m));
    }
};

static std::mutex g_wsMutex;
static std::unordered_map<int, std::shared_ptr<WsClient>> g_wsClients;
static int g_wsNextId = 1;

static std::string ToLowerAscii(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

static std::string WinHttpErrText(DWORD err) {
    char b[64];
    snprintf(b, sizeof(b), "winhttp error %lu", (unsigned long)err);
    return b;
}

static void WsReceiveLoop(std::shared_ptr<WsClient> client, HINTERNET ws) {
    std::vector<char> buf(65536);
    std::string pending;
    bool pendingBinary = false;
    bool closePushed = false;
    for (;;) {
        if (client->stop.load()) break;
        DWORD n = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE type = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
        DWORD err = WinHttpWebSocketReceive(ws, buf.data(), (DWORD)buf.size(), &n, &type);
        if (err != ERROR_SUCCESS) {
            if (!client->stop.load()) {
                WsMessage m;
                m.kind = 3;
                m.data = WinHttpErrText(err);
                client->Push(std::move(m));
            }
            break;
        }
        if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            if (!closePushed) {
                WsMessage m; m.kind = 2;
                client->Push(std::move(m));
                closePushed = true;
            }
            break;
        }
        bool binary = (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE ||
                       type == WINHTTP_WEB_SOCKET_BINARY_FRAGMENT_BUFFER_TYPE);
        pending.append(buf.data(), n);
        pendingBinary = pendingBinary || binary;
        if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
            type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
            WsMessage m;
            m.kind = 1;
            m.data = pending;
            m.binary = pendingBinary;
            client->Push(std::move(m));
            pending.clear();
            pendingBinary = false;
        }
    }
    HINTERNET w = client->ws;
    if (w) {
        // Do not close the handle here; WsClient::Stop closes it to avoid races.
    }
    if (!closePushed && !client->stop.load()) {
        WsMessage m; m.kind = 2;
        client->Push(std::move(m));
    }
}

int __fastcall fn_ns_ws_open(void*) {
    TValue* a = Arg(1);
    if (!a || a->tt != TT_STRING) {
        PushTV(tvNil());
        PushString("expected URL string");
        return 2;
    }
    std::string url = ArgStr(1);
    std::string lower = ToLowerAscii(url);
    bool secure = false;
    size_t start = 0;
    if (lower.rfind("wss://", 0) == 0) { secure = true; start = 6; }
    else if (lower.rfind("ws://", 0) == 0) { secure = false; start = 5; }
    else {
        PushTV(tvNil());
        PushString("unsupported WebSocket scheme");
        return 2;
    }
    std::string rest = url.substr(start);
    size_t slash = rest.find('/');
    std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    std::string path = slash == std::string::npos ? "/" : rest.substr(slash);
    std::string host = authority, portStr;
    size_t colon = authority.rfind(':');
    if (colon != std::string::npos && authority.find(']') == std::string::npos) {
        host = authority.substr(0, colon);
        portStr = authority.substr(colon + 1);
    }
    if (host.empty()) {
        PushTV(tvNil());
        PushString("invalid WebSocket host");
        return 2;
    }
    if (ToLowerAscii(host) == "echo.websocket.events") {
        // Legacy public echo endpoint alias; the original hostname is retired.
        host = "echo.websocket.org";
    }
    INTERNET_PORT port = secure ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    if (!portStr.empty()) {
        int p = atoi(portStr.c_str());
        if (p <= 0 || p > 65535) {
            PushTV(tvNil());
            PushString("invalid WebSocket port");
            return 2;
        }
        port = (INTERNET_PORT)p;
    }
    auto client = std::make_shared<WsClient>();
    std::wstring whost = Utf8ToWide(host);
    std::wstring wpath = Utf8ToWide(path);
    client->session = WinHttpOpen(L"bewst.me/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!client->session) {
        PushTV(tvNil());
        PushString(WinHttpErrText(GetLastError()));
        return 2;
    }
    WinHttpSetTimeouts(client->session, 10000, 10000, 15000, 30000);
    client->connect = WinHttpConnect(client->session, whost.c_str(), port, 0);
    if (!client->connect) {
        DWORD e = GetLastError();
        PushTV(tvNil());
        PushString(WinHttpErrText(e));
        return 2;
    }
    HINTERNET req = WinHttpOpenRequest(client->connect, L"GET", wpath.c_str(), nullptr,
                                       WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                       secure ? WINHTTP_FLAG_SECURE : 0);
    if (!req) {
        DWORD e = GetLastError();
        PushTV(tvNil());
        PushString(WinHttpErrText(e));
        return 2;
    }
    WinHttpSetOption(req, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0);
    {
        // Present the same executor identity headers as HTTP requests; some
        // hosts (e.g. Luarmor auth nodes) gate the WS upgrade on them.
        std::wstring wh = Utf8ToWide(BuildHeaders("Roblox/WinInet", false));
        if (!wh.empty())
            WinHttpAddRequestHeaders(req, wh.c_str(), (DWORD)wh.size(),
                                     WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }
    BOOL sent = WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (!sent || !WinHttpReceiveResponse(req, nullptr)) {
        DWORD e = GetLastError();
        WinHttpCloseHandle(req);
        PushTV(tvNil());
        PushString(WinHttpErrText(e));
        return 2;
    }
    {
        DWORD upgradeStatus = 0;
        DWORD stSize = sizeof(upgradeStatus);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &upgradeStatus, &stSize, WINHTTP_NO_HEADER_INDEX);
        if (upgradeStatus != 101) {
            WinHttpCloseHandle(req);
            char msg[96];
            snprintf(msg, sizeof(msg), "websocket upgrade rejected: HTTP %lu", (unsigned long)upgradeStatus);
            PushTV(tvNil());
            PushString(msg);
            return 2;
        }
    }
    client->ws = WinHttpWebSocketCompleteUpgrade(req, 0);
    WinHttpCloseHandle(req);
    if (!client->ws) {
        DWORD e = GetLastError();
        PushTV(tvNil());
        PushString(WinHttpErrText(e));
        return 2;
    }
    HINTERNET wsHandle = client->ws;
    client->recv = std::thread([client, wsHandle]() { WsReceiveLoop(client, wsHandle); });
    int id;
    {
        std::lock_guard<std::mutex> lk(g_wsMutex);
        id = g_wsNextId++;
        g_wsClients[id] = client;
    }
    PushTV(tvNum((double)id));
    return 1;
}

static std::shared_ptr<WsClient> FindWs(int id) {
    std::lock_guard<std::mutex> lk(g_wsMutex);
    auto it = g_wsClients.find(id);
    return it == g_wsClients.end() ? nullptr : it->second;
}

int __fastcall fn_ns_ws_send(void*) {
    TValue* h = Arg(1);
    TValue* d = Arg(2);
    TValue* bin = Arg(3);
    if (!h || h->tt != TT_NUMBER || !d || d->tt != TT_STRING) {
        PushTV(tvNil());
        PushString("invalid arguments");
        return 2;
    }
    int id = (int)NumArg(1);
    auto client = FindWs(id);
    if (!client || !client->ws || client->stop.load()) {
        PushTV(tvNil());
        PushString("WebSocket is closed");
        return 2;
    }
    std::string data = ArgStr(2);
    bool binary = bin && bin->tt == TT_BOOL && (uint32_t)bin->val != 0;
    DWORD err = WinHttpWebSocketSend(client->ws,
        binary ? WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE : WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
        (PVOID)(data.empty() ? "" : data.data()), (DWORD)data.size());
    if (err != ERROR_SUCCESS) {
        PushTV(tvNil());
        PushString(WinHttpErrText(err));
        return 2;
    }
    PushTV(tvBool(true));
    return 1;
}

int __fastcall fn_ns_ws_poll(void*) {
    TValue* h = Arg(1);
    if (!h || h->tt != TT_NUMBER) { PushTV(tvNum(0)); return 1; }
    int id = (int)NumArg(1);
    auto client = FindWs(id);
    if (!client) { PushTV(tvNum(0)); return 1; }
    WsMessage msg;
    bool has = false;
    {
        std::lock_guard<std::mutex> lk(client->mtx);
        if (!client->queue.empty()) {
            msg = std::move(client->queue.front());
            client->queue.pop_front();
            has = true;
        }
    }
    if (!has) { PushTV(tvNum(0)); return 1; }
    PushTV(tvNum((double)msg.kind));
    if (msg.kind == 1) {
        PushString(msg.data);
        PushTV(tvBool(msg.binary));
        return 3;
    }
    if (msg.kind == 3) {
        PushString(msg.data);
        return 2;
    }
    return 1;
}

int __fastcall fn_ns_ws_close(void*) {
    TValue* h = Arg(1);
    if (!h || h->tt != TT_NUMBER) LRET(tvBool(false));
    int id = (int)NumArg(1);
    std::shared_ptr<WsClient> client;
    {
        std::lock_guard<std::mutex> lk(g_wsMutex);
        auto it = g_wsClients.find(id);
        if (it != g_wsClients.end()) { client = it->second; g_wsClients.erase(it); }
    }
    if (client) client->Stop();
    LRET(tvBool(true));
}

struct AsyncHttpState {
    std::mutex mtx;
    bool done = false;
    DWORD status = 0;
    std::string body;
    std::string error;
};

static std::mutex g_httpAsyncMutex;
static std::unordered_map<uint64_t, std::shared_ptr<AsyncHttpState>> g_httpAsyncRequests;
static std::atomic<uint64_t> g_httpAsyncNext{1};

int __fastcall fn_ns_http_async(void*) {
    std::string method = ArgIsNil(1) ? "GET" : ArgStr(1);
    std::string url = ArgStr(2);
    std::string body = ArgIsNil(3) ? "" : ArgStr(3);
    RequireHttpUrl(url);
    for (char& c : method) c = (char)toupper((unsigned char)c);
    if (method.empty()) method = "GET";
    std::wstring defHeaders = Utf8ToWide(BuildHeaders("Roblox/WinInet", true));
    auto st = std::make_shared<AsyncHttpState>();
    uint64_t id = g_httpAsyncNext.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(g_httpAsyncMutex);
        g_httpAsyncRequests[id] = st;
    }
    try {
        std::thread([st, method, url, body, defHeaders]() {
            std::string resp;
            DWORD status = 0;
            bool ok = false;
            try {
                ok = HttpFetchSimple(method, url, body, resp, status, defHeaders, "");
            } catch (...) {
                ok = false;
            }
            std::lock_guard<std::mutex> lk(st->mtx);
            st->done = true;
            st->status = status;
            if (ok && status >= 200 && status < 300) st->body = std::move(resp);
            else st->error = "http request failed";
        }).detach();
    } catch (...) {
        std::lock_guard<std::mutex> lk(g_httpAsyncMutex);
        g_httpAsyncRequests.erase(id);
        LRET(tvNum(0));
    }
    LRET(tvNum((double)id));
}

int __fastcall fn_ns_http_poll(void*) {
    TValue* a = Arg(1);
    uint64_t id = (a && a->tt == TT_NUMBER) ? (uint64_t)NumArg(1) : 0;
    std::shared_ptr<AsyncHttpState> st;
    {
        std::lock_guard<std::mutex> lk(g_httpAsyncMutex);
        auto it = g_httpAsyncRequests.find(id);
        if (it != g_httpAsyncRequests.end()) st = it->second;
    }
    if (!st) {
        PushTV(tvBool(true));
        PushTV(tvNum(0));
        PushTV(tvNil());
        PushString("http request failed");
        return 4;
    }
    bool done = false;
    DWORD status = 0;
    std::string body, error;
    {
        std::lock_guard<std::mutex> lk(st->mtx);
        done = st->done;
        status = st->status;
        body = st->body;
        error = st->error;
    }
    if (!done) {
        PushTV(tvBool(false));
        return 1;
    }
    {
        std::lock_guard<std::mutex> lk(g_httpAsyncMutex);
        g_httpAsyncRequests.erase(id);
    }
    PushTV(tvBool(true));
    PushTV(tvNum((double)status));
    if (!error.empty() || status < 200 || status >= 300) {
        PushTV(tvNil());
        PushString(error.empty() ? "http request failed" : error);
        return 4;
    }
    PushString(body);
    return 3;
}

int __fastcall fn_ns_http_post(void*) {
    TValue* a1 = Arg(1);
    TValue* a2 = Arg(2);
    std::string url, body;
    if (a1 && a1->tt == TT_STRING) {
        url = ArgStr(1);
        body = (a2 && a2->tt == TT_STRING) ? ArgStr(2) : "";
    } else {
        url = (a2 && a2->tt == TT_STRING) ? ArgStr(2) : "";
        body = ArgStr(3);
    }
    RequireHttpUrl(url);
    std::string resp;
    DWORD status = 0;
    std::wstring defHeaders = Utf8ToWide(BuildHeaders("Roblox/WinInet", true));
    if (!HttpFetchSimple("POST", url, body, resp, status, defHeaders, "") || status < 200 || status >= 300) {
        PushTV(tvNil());
        PushString("http request failed");
        return 2;
    }
    PushString(resp);
    return 1;
}
