#pragma once

// OneBot V11 的五类连接（与 NapCat 1:1 对齐）：
//   · http_server：HTTP API（/{action}、/ 健康检查、/_events SSE、流式 \r\n\r\n、JSON5、CORS）
//   · http_sse：HTTP + SSE 服务端（GET /_events 实时推送事件，动作流式帧转发 SSE）
//   · ws_server：正向 WebSocket（/api 与 /api/ 只收动作，其余路径通用：收发事件 + 动作）
//   · http_client：HTTP POST 上报，响应体支持 JSON5 快速操作
//   · ws_client：反向 WebSocket（Universal），每个机器人一条连接，带 X-Self-ID
// 正向 WS 用 IXWebSocket 监听，HTTP/SSE 用跨平台流式 TCP 监听：每个连接可随时启停与热重载。
// drogon 只负责管理面板、头像跳转与官方 Webhook 入口。

#include "hub.h"
#include "json5.h"
#include "platform/instance_guard.h"

#include <drogon/WebSocketClient.h>
#include <drogon/drogon.h>
#include <ixwebsocket/IXWebSocketServer.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <poll.h>
#endif

namespace catofficial::app {

struct ParsedEndpoint { std::string origin, path; };
/// scheme://host[:port]/path?query → {scheme://host[:port], /path?query}
inline ParsedEndpoint splitUrl(const std::string& url) {
    const auto scheme = url.find("://");
    const auto slash = scheme == std::string::npos ? std::string::npos : url.find('/', scheme + 3);
    if (slash == std::string::npos) return {url, "/"};
    return {url.substr(0, slash), url.substr(slash)};
}

inline std::string hmacSha1Hex(const std::string& key, const std::string& data) {
    unsigned char out[EVP_MAX_MD_SIZE]; unsigned int len = 0;
    HMAC(EVP_sha1(), key.data(), static_cast<int>(key.size()),
         reinterpret_cast<const unsigned char*>(data.data()), data.size(), out, &len);
    static const char kHex[] = "0123456789abcdef";
    std::string hex;
    for (unsigned int i = 0; i < len; ++i) { hex += kHex[out[i] >> 4]; hex += kHex[out[i] & 0xF]; }
    return hex;
}

/// 生成 11 位随机 base-36 字符串（对齐 NapCat HTTP 缺省 echo）。
inline std::string randomEcho() {
    static constexpr char kBase36[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    unsigned char buf[11]{};
    if (RAND_bytes(buf, sizeof(buf)) != 1) {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        for (std::size_t i = 0; i < sizeof(buf); ++i) buf[i] = static_cast<unsigned char>((now >> ((i % 8) * 8)) ^ (i * 47));
    }
    std::string out;
    out.reserve(11);
    for (unsigned char b : buf) out += kBase36[b % 36];
    return out;
}

inline std::string toLowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// URL 百分号解码（+ 视为空格）。
inline std::string urlDecode(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '+') out += ' ';
        else if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) && std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
            i += 2;
        } else out += s[i];
    }
    return out;
}

/// "/path?a=1&b=2" → path 与参数表
inline std::pair<std::string, std::map<std::string, std::string>> splitUri(const std::string& uri) {
    std::map<std::string, std::string> params;
    const auto q = uri.find('?');
    const std::string path = uri.substr(0, q);
    if (q != std::string::npos) {
        std::size_t p = q + 1;
        while (p <= uri.size()) {
            const auto amp = uri.find('&', p);
            const auto pair = uri.substr(p, amp == std::string::npos ? std::string::npos : amp - p);
            const auto eq = pair.find('=');
            if (!pair.empty()) params[urlDecode(pair.substr(0, eq))] = eq == std::string::npos ? std::string() : urlDecode(pair.substr(eq + 1));
            if (amp == std::string::npos) break;
            p = amp + 1;
        }
    }
    return {path, params};
}

/// 访问令牌校验（对齐 NapCat：非空查询参数 access_token 优先于 Authorization 头；
/// 头支持 Bearer <t> / Token <t> / 裸 <t>）。0 通过，401 缺失，403 不符。
inline int checkToken(const std::string& token, std::string header, const std::map<std::string, std::string>& params) {
    if (token.empty()) return 0;
    std::string candidate;
    if (auto it = params.find("access_token"); it != params.end() && !it->second.empty()) {
        candidate = it->second;
    } else if (!header.empty()) {
        const auto low = toLowerAscii(header);
        if (low.rfind("bearer ", 0) == 0) header = header.substr(7);
        else if (low.rfind("token ", 0) == 0) header = header.substr(6);
        candidate = header;
    }
    if (candidate.empty()) return 401;
    return candidate == token ? 0 : 403;
}

template <typename HeaderMap>
inline std::string findHeaderCI(const HeaderMap& headers, const std::string& name) {
    const auto target = toLowerAscii(name);
    for (const auto& [k, v] : headers) {
        if (toLowerAscii(k) == target) return v;
    }
    return {};
}

/// 响应里可能带有客户端原样传来的文字（echo、动作名），无效的 UTF-8 换成 U+FFFD，不抛异常。
inline std::string dumpJson(const nlohmann::json& value) {
    return value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

/// 请求是否由其他网站的网页发出：带 Origin，且既不是本机页面，也不与本服务同主机。
template <typename HeaderMap>
inline bool fromOtherSite(const HeaderMap& headers) {
    const auto hostOf = [](std::string authority) {
        authority = toLowerAscii(authority.substr(0, authority.find('/')));
        const auto colon = authority.rfind(':');
        if (colon != std::string::npos && authority.find(']', colon) == std::string::npos) authority.resize(colon);
        return authority;
    };
    const auto origin = findHeaderCI(headers, "origin");
    if (origin.empty()) return false;
    const auto scheme = origin.find("://");
    if (scheme == std::string::npos) return true;
    const auto host = hostOf(origin.substr(scheme + 3));
    return host.empty() || (host != "localhost" && host != "127.0.0.1" && host != "[::1]" && host != hostOf(findHeaderCI(headers, "host")));
}

inline int64_t parseSelfId(const std::string& value) {
    return !value.empty() && value.size() <= 18 && value.find_first_not_of("0123456789") == std::string::npos ? std::stoll(value) : 0;
}

/// 各连接的当前状态，供管理面板显示。
struct ConnectionStats {
    std::mutex mu;
    std::map<std::string, int> wsClients;                          // 连接 id → 在线客户端数
    std::map<std::string, nlohmann::json> reverse;                 // 连接 id → {机器人 id → {connected, since, error}}
    std::map<std::string, nlohmann::json> posts;                   // 连接 id → {ok, status, at, error}
    std::map<std::string, std::string> listenErrors;               // 连接 id → 监听失败原因
    static ConnectionStats& get() { static ConnectionStats s; return s; }
    void clientDelta(const std::string& conn, int delta) { std::lock_guard lock(mu); wsClients[conn] += delta; }
    void setReverse(const std::string& conn, const std::string& bot, nlohmann::json state) { std::lock_guard lock(mu); reverse[conn][bot] = std::move(state); }
    void setPost(const std::string& conn, nlohmann::json state) { std::lock_guard lock(mu); posts[conn] = std::move(state); }
    void setListenError(const std::string& conn, const std::string& error) { std::lock_guard lock(mu); if (error.empty()) listenErrors.erase(conn); else listenErrors[conn] = error; }
    void forget(const std::string& conn) { std::lock_guard lock(mu); wsClients.erase(conn); reverse.erase(conn); posts.erase(conn); listenErrors.erase(conn); }
    nlohmann::json snapshot(const std::string& conn) {
        std::lock_guard lock(mu);
        nlohmann::json out = nlohmann::json::object();
        if (auto it = wsClients.find(conn); it != wsClients.end()) out["clients"] = it->second;
        if (auto it = reverse.find(conn); it != reverse.end()) out["reverse"] = it->second;
        if (auto it = posts.find(conn); it != posts.end()) out["last_post"] = it->second;
        if (auto it = listenErrors.find(conn); it != listenErrors.end()) out["error"] = it->second;
        return out;
    }
};

class Server;

/// WebSocket（正向与反向）动作分发：解析 JSON5，按 NapCat 规则映射 retcode / echo / stream-action。
/// onEventLoop：调用方在事件循环里，读写整个文件的动作改到另一个线程执行。
inline void dispatchAction(const std::shared_ptr<Hub>& hub, const ConnectionConfig& conn, int64_t selfHint, const std::string& message,
                           std::function<void(const std::string&)> reply, bool onEventLoop = false) {
    using json = nlohmann::json;
    const auto parsed = json5::parse(message);
    if (!parsed || !parsed->is_object()) {
        reply(dumpJson(Relay::failed(1400, "json解析失败,请检查数据格式", nullptr)));
        return;
    }
    const auto& request = *parsed;
    const json rawEcho = request.contains("echo") ? request["echo"] : json(nullptr);
    const json actionEcho = rawEcho.is_null() ? json("") : rawEcho;
    const std::string action = request.contains("action") && request["action"].is_string()
        ? request["action"].get<std::string>() : std::string();
    const json params = request.contains("params") && request["params"].is_object()
        ? request["params"] : json::object();
    const bool useStream = Relay::isStreamAction(action);

    Relay::StreamSink streamSink;
    if (useStream) {
        streamSink = [reply, actionEcho](const json& packet) {
            reply(dumpJson(Relay::ok(packet, actionEcho, true)));
        };
    }

    auto done = [reply, rawEcho, actionEcho, useStream](json response) {
            const int rc = response.value("retcode", 0);
            if (rc == 1404) {
                response["echo"] = rawEcho;
                response["stream"] = "normal-action";
            } else {
                if (rc == 100) response["retcode"] = 1200;
                response["echo"] = actionEcho;
                if (useStream) {
                    response["stream"] = "stream-action";
                    if (response.value("status", std::string()) == "failed")
                        response["data"] = json{{"type", "error"}, {"data_type", "error"}};
                } else if (!response.contains("stream")) {
                    response["stream"] = "normal-action";
                }
            }
            reply(dumpJson(response));
        };
    if (onEventLoop && Relay::isFileAction(action)) {
        std::thread([hub, conn, selfHint, action, params, done = std::move(done), streamSink = std::move(streamSink)] {
            hub->handle(conn, selfHint, action, params, done, streamSink);
        }).detach();
        return;
    }
    hub->handle(conn, selfHint, action, params, std::move(done), std::move(streamSink));
}

// ── HTTP OneBot 请求处理（与传输层解耦，便于单元测试与流式写出）──

struct HttpRequestData {
    std::string method;
    std::string uri;
    std::map<std::string, std::string> headers; // 小写键
    std::string body;
};

struct HttpResponseData {
    int status = 200;
    std::string statusText = "OK";
    std::map<std::string, std::string> headers;
    std::string body;
    bool alreadyStreamed = false;
};

inline void applyCorsHeaders(std::map<std::string, std::string>& headers) {
    headers["Access-Control-Allow-Origin"] = "*";
    headers["Access-Control-Allow-Headers"] = "*";
    headers["Access-Control-Allow-Methods"] = "GET, POST, OPTIONS";
}

inline HttpResponseData makeHttpJsonResponse(int status, const std::string& statusText, const std::string& body) {
    HttpResponseData res;
    res.status = status;
    res.statusText = statusText;
    applyCorsHeaders(res.headers);
    res.headers["Content-Type"] = "application/json; charset=utf-8";
    res.body = body;
    return res;
}

/// 未设令牌时不接受其他网站网页的请求：浏览器会替任何网页访问本机端口，它们不该能操作机器人。
inline bool refusesOtherSite(const ConnectionConfig& c, const HttpRequestData& request) {
    return c.token.empty() && fromOtherSite(request.headers);
}
inline HttpResponseData otherSiteResponse() {
    HttpResponseData res;
    res.status = 403;
    res.statusText = "Forbidden";
    res.headers["Content-Type"] = "application/json; charset=utf-8";
    res.body = dumpJson(Relay::failed(1403, "这个连接没有设置访问令牌，不接受其他网站的网页请求", nullptr));
    return res;
}

/// 统一处理 HTTP 动作、健康检查、CORS、鉴权与流式响应（对齐 NapCat http-server.ts & OneBotAction.ts）。
inline HttpResponseData handleHttpAction(
    const std::shared_ptr<Hub>& hub,
    const ConnectionConfig& c,
    const HttpRequestData& request,
    std::function<void(const std::string&)> streamFrameWriter = {},
    bool sseRouteStreamToEvents = false,
    std::function<void(const nlohmann::json&)> sseBroadcast = {}) {
    using json = nlohmann::json;

    if (request.method == "OPTIONS") {
        if (refusesOtherSite(c, request)) return otherSiteResponse();
        HttpResponseData res;
        res.status = 204;
        res.statusText = "No Content";
        applyCorsHeaders(res.headers);
        return res;
    }

    const auto [path, query] = splitUri(request.uri);
    auto header = [&](const std::string& name) { return findHeaderCI(request.headers, name); };

    // 头像跳转：/avatar/user/{user_id}?s=640
    if (request.method == "GET" && path.rfind("/avatar/user/", 0) == 0) {
        const auto n = parseSelfId(path.substr(13));
        int size = 640;
        if (auto it = query.find("s"); it != query.end()) size = static_cast<int>(parseSelfId(it->second));
        if (size != 40 && size != 100 && size != 140 && size != 640) size = 640;
        std::string url;
        if (n) for (const auto& r : hub->relays()) { url = r->userAvatar(n, size); if (!url.empty()) break; }
        HttpResponseData res;
        applyCorsHeaders(res.headers);
        if (url.empty()) { res.status = 404; res.statusText = "Not Found"; return res; }
        res.status = 302; res.statusText = "Found"; res.headers["Location"] = url;
        return res;
    }

    if (refusesOtherSite(c, request)) return otherSiteResponse();
    if (const int code = checkToken(c.token, header("authorization"), query); code != 0) {
        return makeHttpJsonResponse(code, code == 401 ? "Unauthorized" : "Forbidden",
            json{{"message", "token verify failed!"}}.dump());
    }

    // 根路径 / 健康检查（对齐 NapCat http-server.ts）
    if (path.empty() || path == "/") {
        json hello = Relay::ok(json::object(), nullptr);
        hello["message"] = "NapCat4 Is Running";
        hello["wording"] = "";
        return makeHttpJsonResponse(200, "OK", dumpJson(hello));
    }

    const auto secondSlash = path.find('/', 1);
    const std::string action = secondSlash == std::string::npos ? path.substr(1) : path.substr(1, secondSlash - 1);

    json params = json::object();
    const auto contentType = toLowerAscii(header("content-type"));
    if (request.method == "POST" && !request.body.empty()) {
        if (contentType.find("application/x-www-form-urlencoded") != std::string::npos) {
            for (const auto& [k, v] : splitUri("?" + request.body).second) params[k] = v;
        } else {
            const auto parsed = json5::parse(request.body);
            if (!parsed || !parsed->is_object()) {
                return makeHttpJsonResponse(400, "Bad Request", Relay::failed(400, "Invalid JSON", nullptr).dump());
            }
            params = *parsed;
        }
    }
    // 对齐 NapCat：POST 时 URL 查询参数覆盖同名请求体字段
    for (const auto& [key, value] : query) {
        if (key == "access_token") continue;
        params[key] = value;
    }

    const json realEcho = (params.contains("echo") && !params["echo"].is_null()) ? params["echo"] : json(randomEcho());
    const bool useStream = Relay::isStreamAction(action);

    // 透传的 OneBot 机器人在上游的网络线程里送来分片，可能晚于本函数因超时返回：用 closed 挡住之后的分片，
    // 否则会访问已经释放的局部变量。
    struct StreamState {
        std::mutex mu;
        bool closed = false;
        std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    };
    const auto stream = std::make_shared<StreamState>();
    const auto closeStream = [stream] { std::lock_guard lock(stream->mu); stream->closed = true; };
    struct CloseOnExit {
        const decltype(closeStream)& close;
        ~CloseOnExit() { close(); }
    } closeOnExit{closeStream};
    std::string streamBuffer;
    Relay::StreamSink streamSink;
    if (useStream) {
        streamSink = [&, stream](const json& packet) {
            std::lock_guard lock(stream->mu);
            if (stream->closed) return;
            stream->last = std::chrono::steady_clock::now();
            const json frame = Relay::ok(packet, realEcho, true);
            if (sseRouteStreamToEvents && sseBroadcast) {
                sseBroadcast(frame);
            } else if (streamFrameWriter) {
                streamFrameWriter(dumpJson(frame) + "\r\n\r\n");
            } else {
                streamBuffer += dumpJson(frame) + "\r\n\r\n";
            }
        };
    }

    auto promise = std::make_shared<std::promise<json>>();
    auto future = promise->get_future();
    hub->handle(c, parseSelfId(header("x-self-id")), action, params, [promise](json response) {
        try { promise->set_value(std::move(response)); } catch (...) {}
    }, std::move(streamSink));

    // 比上游动作的上限多等 30 秒，让上游的超时结果先回来；流式动作只要还在送分片就继续等。
    const auto limit = std::chrono::seconds(LegacyClient::actionTimeoutSec(action) + 30);
    const auto finished = [&] {
        for (;;) {
            std::chrono::steady_clock::time_point deadline;
            { std::lock_guard lock(stream->mu); deadline = stream->last + limit; }
            if (future.wait_until(deadline) == std::future_status::ready) return true;
            std::lock_guard lock(stream->mu);
            if (std::chrono::steady_clock::now() >= stream->last + limit) return false;
        }
    }();
    closeStream();

    json response;
    if (!finished) {
        response = Relay::failed(200, "动作超时", realEcho, useStream);
    } else {
        response = future.get();
        const int rc = response.value("retcode", 0);
        if (rc == 0) {
            response["echo"] = realEcho;
            response["stream"] = useStream ? "stream-action" : "normal-action";
        } else if (rc == 1400) {
            // NapCat HTTP 校验失败：retcode=400, echo=null, data=null, stream="normal-action"
            response["retcode"] = 400;
            response["echo"] = nullptr;
            response["data"] = nullptr;
            response["stream"] = "normal-action";
        } else if (rc == 1404) {
            response["retcode"] = 200;
            response["echo"] = realEcho;
            response["data"] = nullptr;
            response["stream"] = "normal-action";
        } else {
            response["retcode"] = 200;
            response["echo"] = realEcho;
            response["stream"] = useStream ? "stream-action" : "normal-action";
            if (useStream) response["data"] = json{{"type", "error"}, {"data_type", "error"}};
        }
    }

    if (useStream) {
        const std::string finalFrame = dumpJson(response) + "\r\n\r\n";
        if (streamFrameWriter) {
            streamFrameWriter(finalFrame);
            HttpResponseData res;
            res.status = 200;
            res.statusText = "OK";
            res.alreadyStreamed = true;
            return res;
        }
        return makeHttpJsonResponse(200, "OK", streamBuffer + finalFrame);
    }
    return makeHttpJsonResponse(200, "OK", dumpJson(response));
}

// ── 服务端连接基类 ──────────────────────────────────────────

class Listener {
public:
    using json = nlohmann::json;
    Listener(std::shared_ptr<Hub> hub, ConnectionConfig conn) : hub_(std::move(hub)), conn_(std::move(conn)) {}
    virtual ~Listener() = default;
    virtual bool start(std::string& error) = 0;
    virtual void stop() = 0;
    /// 令牌、消息格式、服务的机器人等可以就地更新；地址与端口变了要换新实例。
    void update(const ConnectionConfig& conn) { std::lock_guard lock(mu_); conn_ = conn; }
    ConnectionConfig conn() const { std::lock_guard lock(mu_); return conn_; }
    bool sameAddress(const ConnectionConfig& conn) const { auto c = this->conn(); return c.type == conn.type && c.host == conn.host && c.port == conn.port; }

protected:
    std::shared_ptr<Hub> hub_;
    mutable std::mutex mu_;
    ConnectionConfig conn_;
};

// ── 正向 WebSocket（IXWebSocket）────────────────────────────

class WsListener : public Listener, public std::enable_shared_from_this<WsListener> {
public:
    using Listener::Listener;
    ~WsListener() override { stop(); }

    bool start(std::string& error) override {
        const auto c = conn();
        server_ = std::make_unique<ix::WebSocketServer>(c.port, c.host, ix::SocketServer::kDefaultTcpBacklog, 256);
        server_->disablePerMessageDeflate();
        std::weak_ptr<WsListener> weak = weak_from_this();
        server_->setOnConnectionCallback([weak](std::weak_ptr<ix::WebSocket> socket, std::shared_ptr<ix::ConnectionState>) {
            auto ws = socket.lock(); auto self = weak.lock();
            if (!ws || !self) return;
            auto state = std::make_shared<Client>();
            ws->setOnMessageCallback([weak, socket, state](const ix::WebSocketMessagePtr& msg) {
                if (auto self = weak.lock()) self->onMessage(socket, state, msg);
            });
        });
        if (portInUse(c.port, c.host)) { error = "端口 " + std::to_string(c.port) + " 已被其他程序占用"; server_.reset(); return false; }
        const auto result = server_->listen();
        if (!result.first) { error = result.second; server_.reset(); return false; }
        server_->start();
        return true;
    }

    void stop() override {
        if (!server_) return;
        server_->stop();
        server_.reset();
    }

private:
    struct Client { bool open = false; bool api = false; bool events = false; int sink = 0; int64_t selfHint = 0; };

    void onMessage(const std::weak_ptr<ix::WebSocket>& socket, const std::shared_ptr<Client>& client, const ix::WebSocketMessagePtr& msg) {
        auto ws = socket.lock();
        if (!ws) return;
        if (msg->type == ix::WebSocketMessageType::Open) {
            const auto c = conn();
            const auto [path, params] = splitUri(msg->openInfo.uri);
            if (checkToken(c.token, findHeaderCI(msg->openInfo.headers, "Authorization"), params) != 0) {
                ws->sendText(Relay::failed(1403, "token验证失败", nullptr).dump());
                ws->close(1008, "unauthorized");
                return;
            }
            // 对齐 NapCat：/api 与 /api/ 只收动作不推事件；其余路径（/、/event 等）均为 Universal
            const bool isApiOnly = (path == "/api" || path == "/api/");
            client->open = true;
            client->api = true;
            client->events = !isApiOnly;
            client->selfHint = parseSelfId(findHeaderCI(msg->openInfo.headers, "X-Self-ID"));
            if (auto it = params.find("self_id"); !client->selfHint && it != params.end()) client->selfHint = parseSelfId(it->second);
            ConnectionStats::get().clientDelta(c.id, 1);
            if (client->events) {
                client->sink = hub_->addSink(c, c.bots, [socket](const json& event) { if (auto w = socket.lock()) w->sendText(event.dump()); });
                for (const auto& ep : hub_->endpointsFor(c)) ws->sendText(ep.lifecycle("connect").dump());
            }
        } else if (msg->type == ix::WebSocketMessageType::Message) {
            if (!client->open || !client->api) return;
            dispatchAction(hub_, conn(), client->selfHint, msg->str, [socket](const std::string& response) { if (auto w = socket.lock()) w->sendText(response); });
        } else if (msg->type == ix::WebSocketMessageType::Close) {
            if (!client->open) return;
            client->open = false;
            if (client->sink) hub_->removeSink(client->sink);
            ConnectionStats::get().clientDelta(conn().id, -1);
        }
    }

    std::unique_ptr<ix::WebSocketServer> server_;
};

// ── 流式 HTTP & SSE 服务端（http_server / http_sse）──────────

class HttpListener : public Listener, public std::enable_shared_from_this<HttpListener> {
public:
    using Listener::Listener;
    ~HttpListener() override { stop(); }

    uint16_t boundPort() const { return boundPort_.load(); }

    bool start(std::string& error) override {
        const auto c = conn();
        if (c.port != 0 && portInUse(c.port, c.host)) {
            error = "端口 " + std::to_string(c.port) + " 已被其他程序占用";
            return false;
        }
#ifdef _WIN32
        static bool wsaInited = false;
        if (!wsaInited) { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); wsaInited = true; }
#endif
        const bool ipv6 = c.host.find(':') != std::string::npos;
        const Sock fd = ::socket(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
        if (fd == kInvalidSock) { error = "创建监听套接字失败"; return false; }

        int yes = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));

        int bindRes = -1;
        if (ipv6) {
            sockaddr_in6 addr6{};
            addr6.sin6_family = AF_INET6;
            addr6.sin6_port = htons(c.port);
            if (c.host == "::") addr6.sin6_addr = in6addr_any;
            else if (inet_pton(AF_INET6, c.host.c_str(), &addr6.sin6_addr) != 1) { closeSock(fd); error = "无效的 IPv6 监听地址"; return false; }
            bindRes = ::bind(fd, reinterpret_cast<sockaddr*>(&addr6), sizeof(addr6));
        } else {
            sockaddr_in addr4{};
            addr4.sin_family = AF_INET;
            addr4.sin_port = htons(c.port);
            const std::string host = (c.host.empty() || c.host == "localhost") ? std::string("127.0.0.1") : c.host;
            if (host == "0.0.0.0") addr4.sin_addr.s_addr = INADDR_ANY;
            else if (inet_pton(AF_INET, host.c_str(), &addr4.sin_addr) != 1) { closeSock(fd); error = "无效的 IPv4 监听地址"; return false; }
            bindRes = ::bind(fd, reinterpret_cast<sockaddr*>(&addr4), sizeof(addr4));
        }
        if (bindRes != 0) { closeSock(fd); error = "绑定端口 " + std::to_string(c.port) + " 失败"; return false; }
        if (::listen(fd, 128) != 0) { closeSock(fd); error = "监听端口失败"; return false; }

        if (ipv6) {
            sockaddr_in6 bound{};
            socklen_t len = sizeof(bound);
            if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) == 0) boundPort_ = ntohs(bound.sin6_port);
        } else {
            sockaddr_in bound{};
            socklen_t len = sizeof(bound);
            if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) == 0) boundPort_ = ntohs(bound.sin_port);
        }

        listenSock_ = fd;
        stopping_ = false;
        acceptThread_ = std::thread([this] { acceptLoop(); });
        return true;
    }

    void stop() override {
        stopping_ = true;
        {
            std::lock_guard lock(sockMu_);
            if (listenSock_ != kInvalidSock) shutdownSock(listenSock_);
            for (const auto& s : activeSocks_) shutdownSock(s);
        }
        if (acceptThread_.joinable()) acceptThread_.join();
        // 接受线程退出后再关闭，避免它拿着已被系统分给别人的描述符。
        closeSock(listenSock_);
        listenSock_ = kInvalidSock;
        {
            std::lock_guard lock(sockMu_);
            for (const auto& s : activeSocks_) shutdownSock(s);
        }
        std::vector<Worker> workers;
        {
            std::lock_guard lock(workerMu_);
            workers.swap(workers_);
        }
        for (auto& w : workers) if (w.thread.joinable()) w.thread.join();
        boundPort_ = 0;
    }

private:
#ifdef _WIN32
    using Sock = SOCKET;
    static constexpr Sock kInvalidSock = INVALID_SOCKET;
    static void closeSock(Sock s) { if (s != INVALID_SOCKET) ::closesocket(s); }
    static void shutdownSock(Sock s) { if (s != INVALID_SOCKET) ::shutdown(s, SD_BOTH); }
    static int pollSock(Sock s, short events, int timeoutMs) {
        WSAPOLLFD pfd{}; pfd.fd = s; pfd.events = events;
        return ::WSAPoll(&pfd, 1, timeoutMs);
    }
    static bool sendAll(Sock s, const char* data, std::size_t len) {
        std::size_t sent = 0;
        while (sent < len) {
            const int n = ::send(s, data + sent, static_cast<int>(std::min<std::size_t>(len - sent, 65536)), 0);
            if (n <= 0) return false;
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }
#else
    using Sock = int;
    static constexpr Sock kInvalidSock = -1;
    static void closeSock(Sock s) { if (s >= 0) ::close(s); }
    static void shutdownSock(Sock s) { if (s >= 0) ::shutdown(s, SHUT_RDWR); }
    static int pollSock(Sock s, short events, int timeoutMs) {
        pollfd pfd{}; pfd.fd = s; pfd.events = events;
        return ::poll(&pfd, 1, timeoutMs);
    }
    static bool sendAll(Sock s, const char* data, std::size_t len) {
        std::size_t sent = 0;
        while (sent < len) {
#ifdef MSG_NOSIGNAL
            const ssize_t n = ::send(s, data + sent, len - sent, MSG_NOSIGNAL);
#else
            const ssize_t n = ::send(s, data + sent, len - sent, 0);
#endif
            if (n <= 0) return false;
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }
#endif

    static constexpr std::size_t kMaxHeaderBytes = 64u * 1024u;
    static constexpr std::size_t kMaxBodyBytes = 128u * 1024u * 1024u;
    static constexpr std::size_t kMaxRefusedBodyBytes = 64u * 1024u;
    static constexpr std::size_t kMaxSseBacklog = 32u * 1024u * 1024u;
    static constexpr int kIoTimeoutMs = 30000;                 // 收不到数据或发不出去多久算断开

    /// 一个 SSE 客户端：事件先进队列，由它自己的连接线程写出，读得慢也不影响事件派发。
    struct SseClient {
        std::mutex mu;
        std::condition_variable changed;
        std::deque<std::string> queue;
        std::size_t backlog = 0;
        bool alive = true;

        /// wait：队列满时等客户端读走（动作的流式帧）；事件不等，直接断开这个客户端。
        void push(const json& ev, bool wait) {
            std::string frame = "data: " + dumpJson(ev) + "\n\n";
            std::unique_lock lock(mu);
            const auto fits = [&] { return !alive || backlog == 0 || backlog + frame.size() <= kMaxSseBacklog; };
            if (!fits() && (!wait || !changed.wait_for(lock, std::chrono::milliseconds(kIoTimeoutMs), fits))) alive = false;
            if (alive) { backlog += frame.size(); queue.push_back(std::move(frame)); }
            changed.notify_all();
        }
        /// 取下一帧；没有时最多等一会儿，返回空。
        std::string pop() {
            std::unique_lock lock(mu);
            changed.wait_for(lock, std::chrono::milliseconds(100), [&] { return !queue.empty() || !alive; });
            if (queue.empty() || !alive) return {};
            auto frame = std::move(queue.front());
            queue.pop_front();
            backlog -= frame.size();
            changed.notify_all();
            return frame;
        }
        bool open() { std::lock_guard lock(mu); return alive; }
        void close() { std::lock_guard lock(mu); alive = false; changed.notify_all(); }
    };

    void acceptLoop() {
        while (!stopping_.load()) {
            const Sock ls = listenSock_;
            if (ls == kInvalidSock) break;
            const int ready = pollSock(ls, POLLIN, 100);
            if (ready <= 0) continue;
            sockaddr_storage peerAddr{};
            socklen_t peerLen = sizeof(peerAddr);
            const Sock client = ::accept(ls, reinterpret_cast<sockaddr*>(&peerAddr), &peerLen);
            if (client == kInvalidSock) continue;
            if (stopping_.load()) { closeSock(client); break; }
#ifdef _WIN32
            const DWORD sendTimeout = kIoTimeoutMs;
#else
            const timeval sendTimeout{kIoTimeoutMs / 1000, 0};
#endif
            ::setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sendTimeout), sizeof(sendTimeout));
#ifdef SO_NOSIGPIPE
            int noSigPipe = 1;
            ::setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, sizeof(noSigPipe));
#endif
            {
                std::lock_guard lock(sockMu_);
                if (activeSocks_.size() >= 256) { closeSock(client); continue; }
                activeSocks_.insert(client);
            }
            std::weak_ptr<HttpListener> weak = weak_from_this();
            auto doneFlag = std::make_shared<std::atomic<bool>>(false);
            std::lock_guard lock(workerMu_);
            for (auto it = workers_.begin(); it != workers_.end();) {
                if (it->done->load()) {
                    if (it->thread.joinable()) it->thread.join();
                    it = workers_.erase(it);
                } else {
                    ++it;
                }
            }
            workers_.push_back(Worker{doneFlag, std::thread([weak, client, doneFlag] {
                if (auto self = weak.lock()) self->serveClient(client);
                else closeSock(client);
                doneFlag->store(true);
            })});
        }
    }

    /// 再收一段数据；对方断开、超时没有数据或正在停止时返回 false。
    static bool receiveMore(Sock sock, std::string& into, const std::atomic<bool>& stopping) {
        char chunk[16384];
        for (int waited = 0; waited < kIoTimeoutMs && !stopping.load(); waited += 200) {
            const int ready = pollSock(sock, POLLIN, 200);
            if (ready < 0) return false;
            if (ready == 0) continue;
            const auto n = ::recv(sock, chunk, sizeof(chunk), 0);
            if (n <= 0) return false;
            into.append(chunk, static_cast<std::size_t>(n));
            return true;
        }
        return false;
    }

    /// refused：看过请求头后判断这个请求会不会被拒绝。会被拒绝的请求不收下大的请求体。
    static bool readHttpRequest(Sock sock, HttpRequestData& out, const std::atomic<bool>& stopping,
                                const std::function<bool(const HttpRequestData&)>& refused) {
        std::string raw;
        raw.reserve(4096);
        std::size_t headerEnd = std::string::npos;
        const auto headerDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kIoTimeoutMs);
        while (std::chrono::steady_clock::now() < headerDeadline && receiveMore(sock, raw, stopping)) {
            headerEnd = raw.find("\r\n\r\n");
            if (headerEnd != std::string::npos) break;
            if (raw.size() > kMaxHeaderBytes) return false;
        }
        if (headerEnd == std::string::npos) return false;

        std::istringstream hs(raw.substr(0, headerEnd));
        std::string reqLine;
        if (!std::getline(hs, reqLine)) return false;
        if (!reqLine.empty() && reqLine.back() == '\r') reqLine.pop_back();
        std::istringstream rl(reqLine);
        std::string version;
        if (!(rl >> out.method >> out.uri >> version)) return false;

        std::string line;
        while (std::getline(hs, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto colon = line.find(':');
            if (colon == std::string::npos) continue;
            const auto key = toLowerAscii(onebot::trimSpaces(line.substr(0, colon)));
            const auto val = onebot::trimSpaces(line.substr(colon + 1));
            out.headers[key] = val;
        }

        const std::size_t maxBody = refused(out) ? kMaxRefusedBodyBytes : kMaxBodyBytes;
        if (toLowerAscii(findHeaderCI(out.headers, "expect")).find("100-continue") != std::string::npos) {
            const char* cont = "HTTP/1.1 100 Continue\r\n\r\n";
            sendAll(sock, cont, std::strlen(cont));
        }

        std::string body = raw.substr(headerEnd + 4);
        const auto te = toLowerAscii(findHeaderCI(out.headers, "transfer-encoding"));
        if (te.find("chunked") != std::string::npos) {
            // 解析 chunked 编码
            std::string decoded;
            std::size_t pos = 0;
            auto ensureMore = [&] { return receiveMore(sock, body, stopping); };
            for (;;) {
                std::size_t crlf = body.find("\r\n", pos);
                while (crlf == std::string::npos) {
                    if (body.size() - pos > kMaxHeaderBytes || !ensureMore()) return false;
                    crlf = body.find("\r\n", pos);
                }
                std::string sizeHex = body.substr(pos, crlf - pos);
                if (const auto semi = sizeHex.find(';'); semi != std::string::npos) sizeHex.resize(semi);
                std::size_t chunkLen = 0;
                try { chunkLen = std::stoull(sizeHex, nullptr, 16); } catch (...) { return false; }
                pos = crlf + 2;
                if (chunkLen == 0) break;
                if (chunkLen > maxBody - decoded.size()) return maxBody == kMaxRefusedBodyBytes;
                while (body.size() - pos < chunkLen + 2) {
                    if (!ensureMore()) return false;
                }
                decoded.append(body, pos, chunkLen);
                pos += chunkLen + 2;
                if (pos > (1u << 20)) { body.erase(0, pos); pos = 0; }   // 已取走的部分不留在内存里
            }
            out.body = std::move(decoded);
            return true;
        }

        const auto clStr = findHeaderCI(out.headers, "content-length");
        if (!clStr.empty()) {
            std::size_t contentLen = 0;
            try { contentLen = std::stoull(clStr); } catch (...) { return false; }
            if (contentLen > maxBody) return maxBody == kMaxRefusedBodyBytes;
            while (body.size() < contentLen) if (!receiveMore(sock, body, stopping)) return false;
            body.resize(contentLen);
        }
        out.body = std::move(body);
        return true;
    }

    static void writeHttpResponse(Sock sock, const HttpResponseData& res) {
        std::ostringstream ss;
        ss << "HTTP/1.1 " << res.status << " " << res.statusText << "\r\n";
        for (const auto& [k, v] : res.headers) ss << k << ": " << v << "\r\n";
        ss << "Content-Length: " << res.body.size() << "\r\n";
        ss << "Connection: close\r\n\r\n";
        const std::string head = ss.str();
        sendAll(sock, head.data(), head.size());
        if (!res.body.empty()) sendAll(sock, res.body.data(), res.body.size());
    }

    void broadcastSse(const json& ev) {
        std::vector<std::shared_ptr<SseClient>> clients;
        {
            std::lock_guard lock(sseMu_);
            clients = sseClients_;
        }
        for (auto& client : clients) client->push(ev, true);
    }

    void serveSse(Sock sock, const HttpRequestData& req) {
        const auto c = conn();
        const auto [path, query] = splitUri(req.uri);
        (void)path;
        if (refusesOtherSite(c, req)) { writeHttpResponse(sock, otherSiteResponse()); return; }
        if (const int code = checkToken(c.token, findHeaderCI(req.headers, "authorization"), query); code != 0) {
            writeHttpResponse(sock, makeHttpJsonResponse(code, code == 401 ? "Unauthorized" : "Forbidden",
                json{{"message", "token verify failed!"}}.dump()));
            return;
        }

        const std::string headers =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/event-stream\r\n"
            "Cache-Control: no-cache\r\n"
            "Connection: keep-alive\r\n"
            "Access-Control-Allow-Origin: *\r\n"
            "Access-Control-Allow-Headers: *\r\n"
            "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n\r\n";
        if (!sendAll(sock, headers.data(), headers.size())) return;

        auto client = std::make_shared<SseClient>();
        {
            std::lock_guard lock(sseMu_);
            sseClients_.push_back(client);
        }
        ConnectionStats::get().clientDelta(c.id, 1);
        const int sinkId = hub_->addSink(c, c.bots, [client](const json& event) {
            client->push(event, false);
        });

        char probe[16];
        while (!stopping_.load() && client->open()) {
            const auto frame = client->pop();
            if (!frame.empty() && !sendAll(sock, frame.data(), frame.size())) break;
            const int ready = pollSock(sock, POLLIN, 0);
            if (ready < 0 || (ready > 0 && ::recv(sock, probe, sizeof(probe), 0) <= 0)) break;
        }

        client->close();
        hub_->removeSink(sinkId);
        {
            std::lock_guard lock(sseMu_);
            sseClients_.erase(std::remove(sseClients_.begin(), sseClients_.end(), client), sseClients_.end());
        }
        ConnectionStats::get().clientDelta(c.id, -1);
    }

    void serveClient(Sock sock) {
        // 这里是线程的最外层，漏出的异常会让整个程序退出。
        try { answer(sock); }
        catch (const std::exception& e) { hub_->log(catofficial::LogLevel::warn, std::string("处理 HTTP 请求失败：") + e.what()); }
        finishSending(sock);
        {
            std::lock_guard lock(sockMu_);
            activeSocks_.erase(sock);
        }
        closeSock(sock);
    }

    /// 还有没读完的数据时直接关闭，系统会重置连接，对方可能收不到响应；先结束发送，再等对方关闭。
    void finishSending(Sock sock) {
#ifdef _WIN32
        ::shutdown(sock, SD_SEND);
#else
        ::shutdown(sock, SHUT_WR);
#endif
        char rest[16384];
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (!stopping_.load() && std::chrono::steady_clock::now() < deadline) {
            const int ready = pollSock(sock, POLLIN, 100);
            if (ready < 0 || (ready > 0 && ::recv(sock, rest, sizeof(rest), 0) <= 0)) return;
        }
    }

    void answer(Sock sock) {
        HttpRequestData req;
        const auto refused = [this](const HttpRequestData& r) {
            const auto c = conn();
            return refusesOtherSite(c, r) || checkToken(c.token, findHeaderCI(r.headers, "authorization"), splitUri(r.uri).second) != 0;
        };
        if (readHttpRequest(sock, req, stopping_, refused)) {
            const auto [path, query] = splitUri(req.uri);
            (void)query;
            if (req.method == "GET" && path == "/_events") {
                serveSse(sock, req);
            } else {
                const auto c = conn();
                bool streamHeadersSent = false;
                auto streamWriter = [&](const std::string& frame) {
                    if (!streamHeadersSent) {
                        const std::string head =
                            "HTTP/1.1 200 OK\r\n"
                            "Content-Type: application/json; charset=utf-8\r\n"
                            "Cache-Control: no-cache\r\n"
                            "Access-Control-Allow-Origin: *\r\n"
                            "Access-Control-Allow-Headers: *\r\n"
                            "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
                            "Connection: close\r\n\r\n";
                        sendAll(sock, head.data(), head.size());
                        streamHeadersSent = true;
                    }
                    sendAll(sock, frame.data(), frame.size());
                };
                const bool isSseMode = (c.type == "http_sse");
                const auto res = handleHttpAction(hub_, c, req, streamWriter, isSseMode,
                    [this](const json& ev) { broadcastSse(ev); });
                if (!res.alreadyStreamed && !streamHeadersSent) writeHttpResponse(sock, res);
            }
        }
    }

    std::atomic<bool> stopping_{false};
    std::atomic<uint16_t> boundPort_{0};
    Sock listenSock_ = kInvalidSock;
    std::mutex sockMu_;
    std::set<Sock> activeSocks_;
    std::mutex sseMu_;
    std::vector<std::shared_ptr<SseClient>> sseClients_;
    struct Worker {
        std::shared_ptr<std::atomic<bool>> done;
        std::thread thread;
    };
    std::thread acceptThread_;
    std::mutex workerMu_;
    std::vector<Worker> workers_;
};

// ── 反向 WebSocket ──────────────────────────────────────────

/// 反向 WebSocket：一个机器人一条连接（同时支持官方机器人与开启透传的 OneBot 机器人）。
class ReverseClient : public std::enable_shared_from_this<ReverseClient> {
public:
    ReverseClient(std::shared_ptr<Hub> hub, ConnectionConfig config, Hub::Endpoint endpoint)
        : hub_(std::move(hub)), config_(std::move(config)), endpoint_(std::move(endpoint)) {}

    void connect() {
        if (stopped_) return;
        auto self = shared_from_this();
        // 还不知道 self_id（机器人尚未上线）时稍后再连，应用端靠 X-Self-ID 区分账号。
        const auto selfId = endpoint_.selfId();
        if (selfId == 0) { state(false, "等待机器人上线"); retry(); return; }
        const auto target = splitUrl(config_.url);
        client_ = drogon::WebSocketClient::newWebSocketClient(target.origin);
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setPath(target.path);
        req->addHeader("X-Self-ID", std::to_string(selfId));
        req->addHeader("X-Client-Role", "Universal");
        req->addHeader("User-Agent", std::string("CatOfficial/") + kVersion);
        if (!config_.token.empty()) req->addHeader("Authorization", "Bearer " + config_.token);
        client_->setMessageHandler([self](std::string&& message, const drogon::WebSocketClientPtr& client, const drogon::WebSocketMessageType& type) {
            if (type != drogon::WebSocketMessageType::Text) return;
            std::weak_ptr<drogon::WebSocketClient> weak = client;
            dispatchAction(self->hub_, self->scoped(), self->endpoint_.selfId(), message, [weak](const std::string& response) {
                if (auto c = weak.lock()) if (auto conn = c->getConnection(); conn && conn->connected()) conn->send(response);
            }, true);
        });
        client_->setConnectionClosedHandler([self](const drogon::WebSocketClientPtr&) {
            if (self->stopped_) return;
            self->state(false, "连接已断开");
            self->retry();
        });
        client_->connectToServer(req, [self](drogon::ReqResult result, const drogon::HttpResponsePtr&, const drogon::WebSocketClientPtr& client) {
            if (self->stopped_) { client->stop(); return; }
            if (result != drogon::ReqResult::Ok) { self->state(false, drogon::to_string(result)); self->retry(); return; }
            self->state(true, {});
            std::weak_ptr<drogon::WebSocketClient> weak = client;
            self->sink_ = self->hub_->addSink(self->config_, {self->endpoint_.id()}, [weak](const nlohmann::json& event) {
                if (auto c = weak.lock()) if (auto conn = c->getConnection(); conn && conn->connected()) conn->send(event.dump());
            });
            if (auto conn = client->getConnection()) conn->send(self->endpoint_.lifecycle("connect").dump());
        });
    }

    void stop() {
        stopped_ = true;
        if (sink_) { hub_->removeSink(sink_); sink_ = 0; }
        if (client_) client_->stop();
    }

    const Hub::Endpoint& endpoint() const { return endpoint_; }

private:
    ConnectionConfig scoped() const { auto c = config_; c.bots = {endpoint_.id()}; return c; }
    void state(bool connected, const std::string& error) {
        ConnectionStats::get().setReverse(config_.id, endpoint_.id(),
            nlohmann::json{{"connected", connected}, {"error", error}, {"since", std::time(nullptr)}});
    }
    void retry() {
        if (sink_) { hub_->removeSink(sink_); sink_ = 0; }
        if (stopped_) return;
        std::weak_ptr<ReverseClient> weak = shared_from_this();
        drogon::app().getLoop()->runAfter(std::max(config_.reconnectInterval, 500) / 1000.0, [weak] { if (auto self = weak.lock()) self->connect(); });
    }

    std::shared_ptr<Hub> hub_;
    ConnectionConfig config_;
    Hub::Endpoint endpoint_;
    drogon::WebSocketClientPtr client_;
    std::atomic<bool> stopped_{false};
    int sink_ = 0;
};

// ── 连接管理 ────────────────────────────────────────────────

inline bool sameConnection(const ConnectionConfig& a, const ConnectionConfig& b) {
    return std::tie(a.id, a.name, a.enabled, a.type, a.host, a.port, a.url, a.token, a.messageFormat, a.reportSelf,
                    a.heartbeatInterval, a.reconnectInterval, a.timeout, a.bots)
        == std::tie(b.id, b.name, b.enabled, b.type, b.host, b.port, b.url, b.token, b.messageFormat, b.reportSelf,
                    b.heartbeatInterval, b.reconnectInterval, b.timeout, b.bots);
}

class Server {
public:
    using json = nlohmann::json;

    static std::shared_ptr<Hub>& hub() { static std::shared_ptr<Hub> h; return h; }
    /// 管理面板的端口与单层路径的静态文件（如 /favicon.svg），由 WebUi 设置。
    static uint16_t& panelPort() { static uint16_t p = 0; return p; }
    static std::function<drogon::HttpResponsePtr(const std::string&)>& panelFile() {
        static std::function<drogon::HttpResponsePtr(const std::string&)> f; return f;
    }

    /// drogon 部分：官方 Webhook 入口与面板的单层静态文件。端口在启动时确定。
    static void setup(std::shared_ptr<Hub> h) {
        hub() = std::move(h);
        const auto cfg = hub()->config();
        if (cfg.webhookStandalone) {
            if (portInUse(cfg.webhookPort, cfg.webhookHost))
                hub()->log(catofficial::LogLevel::error, "Webhook 独立端口 " + std::to_string(cfg.webhookPort) + " 已被其他程序占用，Webhook 入口未启动");
            else
                drogon::app().addListener(cfg.webhookHost, cfg.webhookPort);
        }
        drogon::app().registerHandler("/{file}",
            [](const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& callback, const std::string& file) {
                if (panelFile() && panelPort() && req->getLocalAddr().toPort() == panelPort()) { callback(panelFile()(file)); return; }
                auto resp = drogon::HttpResponse::newHttpResponse();
                resp->setStatusCode(drogon::k404NotFound);
                callback(resp);
            }, {drogon::Get});
        // Webhook 入口默认挂在面板端口上，开启独立端口时只在那个端口响应。
        if (cfg.webhookStandalone || cfg.webuiEnabled) {
            const uint16_t port = cfg.webhookStandalone ? cfg.webhookPort : cfg.webuiPort;
            drogon::app().registerHandler(cfg.webhookPath,
                [port](const drogon::HttpRequestPtr& req, std::function<void(const drogon::HttpResponsePtr&)>&& callback) {
                    auto resp = drogon::HttpResponse::newHttpResponse();
                    if (req->getLocalAddr().toPort() != port) { resp->setStatusCode(drogon::k404NotFound); callback(resp); return; }
                    const auto reply = hub()->acceptWebhook(req->getHeader("X-Bot-Appid"), req->getHeader("X-Signature-Timestamp"),
                        req->getHeader("X-Signature-Ed25519"), std::string(req->getBody()));
                    resp->setStatusCode(static_cast<drogon::HttpStatusCode>(reply.status));
                    if (!reply.body.empty()) { resp->setContentTypeCode(drogon::CT_APPLICATION_JSON); resp->setBody(reply.body); }
                    callback(resp);
                }, {drogon::Post});
        }
    }

    /// 启动时调用：按配置建立全部连接，并定时清理消息索引。
    static void startClients() {
        applyConnections(hub()->config().connections);
        std::weak_ptr<Hub> weak = hub();
        hub()->prune();
        drogon::app().getLoop()->runEvery(3600.0, [weak] { if (auto h = weak.lock()) h->prune(); });
    }

    /// 让运行中的连接与配置一致：新增的建立、删除或停用的关闭、改过的重建或就地更新。
    /// 机器人变了时，反向 WebSocket 会按新的机器人列表重建。
    static void applyConnections(const std::vector<ConnectionConfig>& wanted) {
        std::lock_guard lock(mu());
        auto h = hub();
        auto& rts = runtimes();
        // 先关掉不再需要的
        for (auto it = rts.begin(); it != rts.end();) {
            const auto found = std::find_if(wanted.begin(), wanted.end(), [&](const ConnectionConfig& c) { return c.id == it->first; });
            if (found == wanted.end() || !found->enabled || !reusable(it->second, *found)) {
                teardown(it->second);
                ConnectionStats::get().forget(it->first);
                it = rts.erase(it);
            } else ++it;
        }
        for (const auto& conn : wanted) {
            if (!conn.enabled) continue;
            auto it = rts.find(conn.id);
            if (it != rts.end()) {
                // 地址没变的服务端：就地更新令牌、格式与机器人范围
                if (it->second.listener) it->second.listener->update(conn);
                if (!sameConnection(it->second.conn, conn)) {
                    h->updateSinks(conn, conn.type == "ws_client");
                    it->second.conn = conn;
                    restartHeartbeat(it->second);
                }
                continue;
            }
            Runtime rt;
            rt.conn = conn;
            if (conn.server()) {
                std::shared_ptr<Listener> listener;
                if (conn.type == "ws_server") listener = std::make_shared<WsListener>(h, conn);
                else listener = std::make_shared<HttpListener>(h, conn);
                std::string error;
                if (listener->start(error)) {
                    rt.listener = listener;
                    ConnectionStats::get().setListenError(conn.id, {});
                    say(LogLevel::info, "OneBot 连接「" + conn.name + "」开始监听 " + conn.host + ":" + std::to_string(conn.port));
                } else {
                    ConnectionStats::get().setListenError(conn.id, error);
                    say(LogLevel::error, "OneBot 连接「" + conn.name + "」无法监听 " + conn.host + ":" + std::to_string(conn.port) + "：" + error);
                }
            } else if (conn.type == "http_client") {
                rt.sink = addPostSink(h, conn);
            } else if (conn.type == "ws_client") {
                for (const auto& ep : h->endpointsFor(conn)) {
                    auto client = std::make_shared<ReverseClient>(h, conn, ep);
                    client->connect();
                    rt.reverse.push_back(client);
                }
            }
            restartHeartbeat(rt);
            rts[conn.id] = std::move(rt);
        }
    }

    /// 面板显示用：服务端连接是否在监听。
    static bool listening(const std::string& connId) {
        std::lock_guard lock(mu());
        auto it = runtimes().find(connId);
        return it != runtimes().end() && it->second.listener != nullptr;
    }

private:
    struct Runtime {
        ConnectionConfig conn;
        std::shared_ptr<Listener> listener;
        int sink = 0;
        std::vector<std::shared_ptr<ReverseClient>> reverse;
        std::optional<trantor::TimerId> heartbeat;
    };
    static std::mutex& mu() { static std::mutex m; return m; }
    static std::map<std::string, Runtime>& runtimes() { static std::map<std::string, Runtime> r; return r; }

    static void say(LogLevel level, const std::string& message) { LogBuffer::get().log(level, message); }

    /// 已有的运行实例能不能沿用到新配置。
    static bool reusable(const Runtime& rt, const ConnectionConfig& next) {
        if (rt.conn.type != next.type) return false;
        if (next.server()) return rt.listener && rt.listener->sameAddress(next);
        if (next.type == "http_client") return sameConnection(rt.conn, next);
        // 反向 WS：配置相同且服务的机器人实例没变（机器人被修改或开关透传会换新列表）
        if (!sameConnection(rt.conn, next)) return false;
        const auto eps = hub()->endpointsFor(next);
        if (eps.size() != rt.reverse.size()) return false;
        for (std::size_t i = 0; i < eps.size(); ++i) if (eps[i] != rt.reverse[i]->endpoint()) return false;
        return true;
    }

    static void teardown(Runtime& rt) {
        if (rt.listener) rt.listener->stop();
        if (rt.sink) hub()->removeSink(rt.sink);
        for (auto& c : rt.reverse) c->stop();
        if (rt.heartbeat) drogon::app().getLoop()->invalidateTimer(*rt.heartbeat);
        rt.heartbeat.reset();
    }

    static void restartHeartbeat(Runtime& rt) {
        if (rt.heartbeat) { drogon::app().getLoop()->invalidateTimer(*rt.heartbeat); rt.heartbeat.reset(); }
        const auto conn = rt.conn;
        if (conn.heartbeatInterval <= 0 || (conn.type != "ws_server" && conn.type != "ws_client" && conn.type != "http_sse")) return;
        std::weak_ptr<Hub> weak = hub();
        rt.heartbeat = drogon::app().getLoop()->runEvery(conn.heartbeatInterval / 1000.0, [weak, conn] {
            auto h = weak.lock(); if (!h) return;
            for (const auto& ep : h->endpointsFor(conn)) h->emitTo(conn.id, ep.id(), ep.heartbeat(conn.heartbeatInterval));
        });
    }

    static int addPostSink(const std::shared_ptr<Hub>& h, const ConnectionConfig& conn) {
        const auto endpoint = splitUrl(conn.url);
        auto client = drogon::HttpClient::newHttpClient(endpoint.origin);
        std::weak_ptr<Hub> weak = h;
        return h->addSink(conn, conn.bots, [client, endpoint, conn, weak](const json& event) {
            auto req = drogon::HttpRequest::newHttpRequest();
            req->setMethod(drogon::Post);
            req->setPath(endpoint.path);
            req->setContentTypeCode(drogon::CT_APPLICATION_JSON);
            const auto body = event.dump();
            req->setBody(body);
            req->addHeader("X-Self-ID", std::to_string(event.value("self_id", int64_t(0))));
            req->addHeader("User-Agent", std::string("CatOfficial/") + kVersion);
            if (!conn.token.empty()) req->addHeader("X-Signature", "sha1=" + hmacSha1Hex(conn.token, body));
            client->sendRequest(req, [weak, event, conn](drogon::ReqResult result, const drogon::HttpResponsePtr& resp) {
                const bool ok = result == drogon::ReqResult::Ok && resp && resp->statusCode() >= 200 && resp->statusCode() < 300;
                ConnectionStats::get().setPost(conn.id, json{{"ok", ok}, {"at", std::time(nullptr)},
                    {"status", resp ? static_cast<int>(resp->statusCode()) : 0},
                    {"error", result == drogon::ReqResult::Ok ? std::string() : drogon::to_string(result)}});
                auto hub = weak.lock();
                if (!hub || !ok || resp->statusCode() != drogon::k200OK) return;
                // 对齐 NapCat：HTTP POST 快速操作响应体使用 JSON5 解析
                const auto parsed = json5::parse(resp->body());
                if (!parsed || !parsed->is_object() || parsed->empty()) return;
                const auto selfId = onebot::number(event.value("self_id", json())).value_or(0);
                for (const auto& ep : hub->endpointsFor(conn)) if (ep.selfId() == selfId) { ep.quickOperation(event, *parsed); break; }
            }, conn.timeout);
        });
    }
};

}  // namespace catofficial::app
