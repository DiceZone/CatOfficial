#pragma once

// 官方机器人的连接会话：AccessToken 获取与续期、Gateway 地址获取、WebSocket 连接、
// 鉴权（identify / resume）、心跳与断线重连。
//
// 会话只管连接本身。连上之后的事件（READY、RESUMED、业务事件）、断线与失败都通过
// Hooks 交给调用方；调用方据此维护自己的在线状态、名称缓存等。所有回调都在 drogon
// 事件循环或网络线程里触发，调用方不应在回调里阻塞。

#include "api.h"
#include "gateway_socket.h"
#include "log.h"
#include "protocol.h"

#include <drogon/HttpAppFramework.h>
#include <drogon/HttpClient.h>
#include <nlohmann/json.hpp>
#include <trantor/net/EventLoop.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <vector>
#include <stdexcept>
#include <string>
#include <utility>

namespace catofficial {

/// 会话里不依赖网络的判断，单独拿出来便于测试。
namespace session_rules {

struct TokenReply {
    std::string token;
    int expiresIn = 7200;
    std::string error;   // 取不到令牌时给人看的原因
};

/// getAppAccessToken 的回包。业务错误时 HTTP 仍是 200，错误放在 code / message 里。
inline TokenReply parseTokenReply(int httpStatus, const std::string& body) {
    TokenReply reply;
    const auto j = nlohmann::json::parse(body, nullptr, false);
    if (j.is_object()) {
        const auto token = j.find("access_token");
        if (httpStatus < 300 && token != j.end() && token->is_string() && !token->get<std::string>().empty()) {
            reply.token = token->get<std::string>();
            if (const auto e = j.find("expires_in"); e != j.end()) {
                if (e->is_number_integer()) reply.expiresIn = e->get<int>();
                else if (e->is_string()) try { reply.expiresIn = std::stoi(e->get<std::string>()); } catch (...) {}
            }
            if (reply.expiresIn <= 0) reply.expiresIn = 7200;
            return reply;
        }
        std::string code, message;
        if (const auto c = j.find("code"); c != j.end()) code = c->is_string() ? c->get<std::string>() : c->dump();
        if (const auto m = j.find("message"); m != j.end() && m->is_string()) message = m->get<std::string>();
        reply.error = "获取 AccessToken 失败：QQ 返回 HTTP " + std::to_string(httpStatus);
        if (!code.empty()) reply.error += "，错误码 " + code;
        if (!message.empty()) reply.error += "（" + message + "）";
        return reply;
    }
    reply.error = "获取 AccessToken 失败：QQ 返回 HTTP " + std::to_string(httpStatus) + "，内容无法解析";
    return reply;
}

/// 连续第 n 次取令牌失败之后，隔多少秒再试：30、60、120、240，之后每 10 分钟。
inline int tokenRetrySeconds(int failures) {
    if (failures <= 1) return 30;
    if (failures >= 5) return 600;
    return 30 << (failures - 1);
}

/// 连续第 n 次重连 Gateway 之前等多少秒：5、5、10、20、40，之后每分钟。
inline int reconnectSeconds(int streak) {
    if (streak <= 2) return 5;
    if (streak >= 6) return 60;
    return 5 << (streak - 2);
}

/// 连续重连失败时哪几次写日志：第 1、3 次，之后每 10 次。
inline bool reportReconnect(int streak) { return streak == 1 || streak == 3 || (streak > 0 && streak % 10 == 0); }

enum class CloseAction { resume, identify, stop };

/// 按 Gateway 关闭码决定下一步（官方文档「WebSocket 错误码」）。
/// 0 = 没收到关闭帧（网络断开）。
inline CloseAction closeAction(int code) {
    switch (code) {
    case 0: case 1000: case 1001: case 1006: case 4008: case 4009:
        return CloseAction::resume;
    case 4001: case 4002: case 4010: case 4011: case 4012: case 4013: case 4014:
    case 4914: case 4915:
        return CloseAction::stop;
    default:
        return CloseAction::identify;
    }
}

/// 不再重连的关闭码给人看的原因。
inline std::string closeReason(int code) {
    switch (code) {
    case 4914: return "机器人已下架，只能连接沙箱环境（关闭码 4914）";
    case 4915: return "机器人已被封禁，申诉通过前无法连接（关闭码 4915）";
    case 4013: return "订阅的事件（intents）无效（关闭码 4013）";
    case 4014: return "没有权限订阅所选事件（intents），请检查机器人权限或关闭群成员事件订阅（关闭码 4014）";
    case 4010: case 4011: return "分片设置无效（关闭码 " + std::to_string(code) + "）";
    default: return "QQ Gateway 拒绝了连接（关闭码 " + std::to_string(code) + "）";
    }
}

}  // namespace session_rules

class Session : public std::enable_shared_from_this<Session> {
public:
    using json = nlohmann::json;
    using LogLevel = catofficial::LogLevel;
    using Clock = std::chrono::steady_clock;

    struct Options {
        std::string appId;
        std::string appSecret;
        bool subscribeGroupMemberEvents = false;
        std::string clientName = "CatOfficial";   // identify 里的 $os / $browser / $device
    };

    struct Hooks {
        /// 取得或续期 AccessToken 之后。client 是解析 api.bot.qq.com 后的 HTTPS 客户端，可复用。
        std::function<void(const drogon::HttpClientPtr& client)> token;
        /// Gateway READY（d 为原始数据，含 user / session_id）。心跳已由会话启动。
        std::function<void(const json& d)> ready;
        std::function<void()> resumed;
        /// 业务事件（op 0 且不是 READY / RESUMED）。
        std::function<void(const std::string& type, const json& d, const std::string& eventId)> dispatch;
        /// WebSocket 已断开；随后会自动安排重连（若未 stop）。
        std::function<void()> closed;
        /// 即将重连 Gateway。
        std::function<void()> reconnecting;
        /// 需要让人知道的失败：取不到可用的 Token、取 Gateway 地址失败、连接被拒、
        /// 连续重连失败。取 Token 与重连会按退避时间继续重试；只有 Gateway 明确拒绝
        /// （下架、封禁、intents 无权限等）时会话停止重连。
        std::function<void(const std::string& error)> failed;
        Logger log;
    };

    Session(Options options, Hooks hooks) : options_(std::move(options)), hooks_(std::move(hooks)) {}

    /// 整个重试过程复用原请求体（包括 msg_id、msg_seq 和流式分片序号）。
    void call(drogon::HttpMethod method, const std::string& path, const json& body, api::Callback done, double timeout = 0) {
        auto request = std::make_shared<Request>(Request{method, path, body, std::move(done), timeout, generation_.load()});
        attempt(request);
    }

    /// 更换配置。AppID 或密钥变化时作废已有 Token。
    void configure(Options options) {
        std::lock_guard lock(mu_);
        if (options.appId != options_.appId || options.appSecret != options_.appSecret) {
            ++generation_;
            accessToken_.clear(); tokenExpiresAt_ = {};
        }
        options_ = std::move(options);
    }

    std::string accessToken() const { std::lock_guard lock(mu_); return accessToken_; }
    void clearAccessToken() { std::lock_guard lock(mu_); accessToken_.clear(); tokenExpiresAt_ = {}; }

    /// 开始取 Token。成功后触发 hooks.token；连 Gateway 需另行调用 openGateway()。
    void start() {
        stopping_ = false;
        tokenFailures_ = 0;
        reconnectStreak_ = 0;
        fetchAccessToken();
    }

    /// 停止计时器与 WebSocket；之后到达的回调全部丢弃。
    void stop() {
        stopping_ = true;
        ++generation_;
        reconnectAfterToken_ = false;
        if (heartbeatTimer_) { drogon::app().getLoop()->invalidateTimer(*heartbeatTimer_); heartbeatTimer_.reset(); }
        if (accessTokenTimer_) { drogon::app().getLoop()->invalidateTimer(*accessTokenTimer_); accessTokenTimer_.reset(); }
        if (gateway_) gateway_->stop();
        gateway_.reset();
    }

    bool stopping() const { return stopping_; }

    /// 取 Gateway 地址并连接。
    void openGateway() {
        auto self = shared_from_this();
        auto r = drogon::HttpRequest::newHttpRequest();
        r->setPath("/gateway/bot");
        r->addHeader("Host", api::kHost);
        r->addHeader("Authorization", "QQBot " + accessToken());
        api::httpsSend(api::kHost, r, [self](drogon::ReqResult rr, const drogon::HttpResponsePtr& resp) {
            try {
                if (rr != drogon::ReqResult::Ok || !resp)
                    throw std::runtime_error("获取 Gateway 地址失败（" + api::httpsFailure(rr) + "）");
                const auto body = resp->body();
                auto j = json::parse(body, nullptr, false);
                if (resp->statusCode() >= 300 || !j.is_object() || !j.contains("url") || !j["url"].is_string()) {
                    self->log(LogLevel::warn, "QQOfficial Gateway response: HTTP " + std::to_string(static_cast<int>(resp->statusCode())) + " " + std::string(body));
                    throw std::runtime_error("获取 Gateway 地址失败（请查看后台日志中的 Gateway 响应）");
                }
                self->connectGateway(j["url"].get<std::string>());
            } catch (const std::exception& e) { self->fail(e.what()); }
        });
    }

private:
    void log(LogLevel level, const std::string& message) const { if (hooks_.log) hooks_.log(level, message); }
    void fail(const std::string& error) { if (hooks_.failed) hooks_.failed(error); }

    /// 手上的令牌还能用（离过期至少 30 秒）。
    bool tokenUsable() const {
        std::lock_guard lock(mu_);
        return !accessToken_.empty() && Clock::now() + std::chrono::seconds(30) < tokenExpiresAt_;
    }

    struct Request {
        drogon::HttpMethod method;
        std::string path;
        json body;
        api::Callback done;
        double timeout;
        uint64_t generation;
        unsigned retries = 0;
        bool refreshed = false;
    };

    void attempt(const std::shared_ptr<Request>& request) {
        const auto token = accessToken();
        if (stopping_ || generation_ != request->generation || token.empty()) {
            request->done(api::result(false, 0, "QQ 连接已停止、配置已更换或尚未取得 AccessToken")); return;
        }
        api::call(request->method, request->path, request->body, token,
            [self = shared_from_this(), request, token](json result) {
                const auto retry = api::retryFor(result.value("error_code", int64_t(0)), request->method, request->path,
                                                 request->body, request->retries, request->refreshed);
                if (retry == api::Retry::stop || self->stopping_ || self->generation_ != request->generation) {
                    request->done(std::move(result)); return;
                }
                ++request->retries;
                if (retry == api::Retry::refresh) {
                    request->refreshed = true;
                    self->fetchAccessToken(token, [self, request, result = std::move(result)](bool ok) mutable {
                        if (ok) self->attempt(request); else request->done(std::move(result));
                    });
                    return;
                }
                static thread_local std::mt19937 rng(std::random_device{}());
                const double delay = (1u << (request->retries - 1)) + std::uniform_real_distribution<double>(0, 0.4)(rng);
                drogon::app().getLoop()->runAfter(delay, [self, request] { self->attempt(request); });
            }, request->timeout, hooks_.log);
    }

    // 多条并发请求遇到同一个失效凭证时，只取一次新凭证。
    using RefreshDone = std::function<void(bool)>;
    void fetchAccessToken(const std::string& rejected = {}, RefreshDone done = {}) {
        auto self = shared_from_this();
        std::string appId, secret;
        uint64_t generation;
        {
            std::unique_lock lock(mu_);
            if (done && !accessToken_.empty() && accessToken_ != rejected) {
                lock.unlock(); done(true); return;
            }
            if (done) refreshWaiters_.push_back(std::move(done));
            if (fetchingToken_) return;
            fetchingToken_ = true;
            generation = generation_;
            appId = options_.appId;
            secret = options_.appSecret;
        }
        auto r = drogon::HttpRequest::newHttpRequest();
        r->setMethod(drogon::Post);
        r->setPath("/app/getAppAccessToken");
        r->setContentTypeCode(drogon::CT_APPLICATION_JSON);
        r->addHeader("Host", api::kHost);
        r->setBody(json{{"appId", appId}, {"clientSecret", secret}}.dump());
        api::httpsSend(api::kHost, r, [self, generation](drogon::ReqResult rr, const drogon::HttpResponsePtr& resp) {
            session_rules::TokenReply reply;
            if (rr != drogon::ReqResult::Ok || !resp) reply.error = "获取 AccessToken 失败（" + api::httpsFailure(rr) + "）";
            else reply = session_rules::parseTokenReply(static_cast<int>(resp->statusCode()), std::string(resp->body()));
            std::vector<RefreshDone> waiting;
            bool current;
            {
                std::lock_guard lock(self->mu_);
                self->fetchingToken_ = false;
                waiting.swap(self->refreshWaiters_);
                current = !self->stopping_ && generation == self->generation_;
                if (current && !reply.token.empty()) {
                    self->accessToken_ = reply.token;
                    self->tokenExpiresAt_ = Clock::now() + std::chrono::seconds(reply.expiresIn);
                }
            }
            for (auto& notify : waiting) notify(current && !reply.token.empty());
            if (!current) {
                if (!self->stopping_) self->fetchAccessToken();
                return;
            }
            if (reply.token.empty()) { self->tokenFailed(reply.error); return; }
            self->notifiedTokenFailure_ = false;
            if (self->tokenFailures_.exchange(0) > 0) self->log(LogLevel::info, "QQOfficial AccessToken 已重新取得");
            self->scheduleToken(reply.expiresIn > 300 ? reply.expiresIn - 300 : 60);
            if (self->hooks_.token) self->hooks_.token({});
            if (self->reconnectAfterToken_.exchange(false)) if (const auto url = self->gatewayUrl(); !url.empty()) self->connectGateway(url);
        });
    }

    /// 取令牌失败：按退避时间重试，不再放着令牌过期。手上的令牌还有效时只记日志，
    /// 一连串失败只通知调用方一次。
    void tokenFailed(const std::string& error) {
        const int failures = ++tokenFailures_;
        const int retry = session_rules::tokenRetrySeconds(failures);
        const std::string text = error + "，" + std::to_string(retry) + " 秒后重试";
        if (tokenUsable()) log(LogLevel::warn, "QQOfficial " + text + "（现有令牌仍可使用）");
        else if (!notifiedTokenFailure_.exchange(true)) fail(text);
        else log(LogLevel::warn, "QQOfficial " + text);
        scheduleToken(retry);
    }

    void scheduleToken(int seconds) {
        if (accessTokenTimer_) drogon::app().getLoop()->invalidateTimer(*accessTokenTimer_);
        auto self = shared_from_this();
        accessTokenTimer_ = drogon::app().getLoop()->runAfter(static_cast<double>(seconds), [self] {
            if (!self->stopping_) self->fetchAccessToken();
        });
    }

    std::string gatewayUrl() const { std::lock_guard lock(mu_); return gatewayUrl_; }
    void setGatewayUrl(std::string url) { std::lock_guard lock(mu_); gatewayUrl_ = std::move(url); }
    std::string takeGatewayError() { std::lock_guard lock(mu_); return std::exchange(gatewayError_, std::string()); }

    void connectGateway(const std::string& url) {
        setGatewayUrl(url);
        const std::string prefix = "wss://";
        if (url.rfind(prefix, 0) != 0) { fail("QQ Gateway 地址格式无效"); return; }
        const auto slash = url.find('/', prefix.size());
        const std::string authority = url.substr(prefix.size(), slash == std::string::npos ? std::string::npos : slash - prefix.size());
        const auto colon = authority.rfind(':');
        const std::string host = colon == std::string::npos ? authority : authority.substr(0, colon);
        uint16_t port = 443;
        try { if (colon != std::string::npos) port = static_cast<uint16_t>(std::stoi(authority.substr(colon + 1))); }
        catch (...) { fail("QQ Gateway 端口无效"); return; }
        const std::string path = slash == std::string::npos ? "/" : url.substr(slash);
        auto self = shared_from_this();
        // QQ's Gateway CDN requires the hostname in TLS SNI.  This transport
        // resolves through the OS, avoiding c-ares VPN/CNAME failures without
        // sacrificing SNI by connecting to a bare IP address.
        if (gateway_) gateway_->stop();
        auto socket = std::make_shared<std::weak_ptr<GatewaySocket>>();
        gateway_ = std::make_shared<GatewaySocket>(host, port, path,
            [self](std::string raw) { if (!self->stopping_) self->onGateway(raw); },
            [self](const std::string& error) {
                // 随后必然触发关闭回调；由 onGatewayClosed 按连续次数汇报，避免每次重连都通知。
                std::lock_guard lock(self->mu_);
                self->gatewayError_ = error;
            },
            [self, socket] {
                if (self->stopping_) return;
                const auto current = socket->lock();
                self->onGatewayClosed(current ? current->closeCode() : 0);
            });
        *socket = gateway_;
        gateway_->start();
    }

    void onGatewayClosed(int code) {
        if (hooks_.closed) hooks_.closed();
        const auto action = session_rules::closeAction(code);
        if (action == session_rules::CloseAction::stop) {
            setGatewayUrl({});   // 不再重连；调用方重新连接 Gateway 才会再连
            fail(session_rules::closeReason(code));
            return;
        }
        if (action == session_rules::CloseAction::identify) forgetSession();
        const int streak = ++reconnectStreak_;
        const auto error = takeGatewayError();
        if (session_rules::reportReconnect(streak)) {
            const std::string why = code ? "关闭码 " + std::to_string(code) : error.empty() ? "连接中断" : error;
            const std::string text = "QQ Gateway 已断开（" + why + "），已连续 " + std::to_string(streak) +
                " 次未能恢复，" + std::to_string(session_rules::reconnectSeconds(streak)) + " 秒后重连";
            if (streak >= 10) fail(text); else log(LogLevel::warn, "QQOfficial " + text);
        }
        // 屡次重连都没恢复，可能是会话本身失效：下一次改为重新鉴权。
        if (streak >= 3) forgetSession();
        scheduleGatewayReconnect(session_rules::reconnectSeconds(streak));
    }

    void forgetSession() { sessionId_.clear(); seq_ = -1; }

    void onGateway(const std::string& raw) {
        try {
            auto p = json::parse(raw);
            if (p.contains("s") && !p["s"].is_null()) seq_ = protocol::asInteger(p["s"]).value_or(seq_);
            const int op = protocol::integer(p, "op", -1);
            if (op == 10) { if (!sessionId_.empty() && seq_ >= 0) resume(); else identify(); return; }
            if (op == 7) { scheduleGatewayReconnect(5); return; }
            if (op == 9) {
                // identify / resume 的参数有误（多半是会话或令牌已失效）：丢掉会话，必要时换令牌后重新鉴权。
                log(LogLevel::warn, "QQOfficial Gateway 回报会话无效（op 9），将重新鉴权");
                forgetSession();
                scheduleGatewayReconnect(5);
                return;
            }
            if (op != 0) return;
            const auto t = p.value("t", std::string());
            const auto d = p.value("d", json::object());
            if (t == "READY") {
                sessionId_ = d.value("session_id", std::string());
                connected();
                if (hooks_.ready) hooks_.ready(d);
                beginHeartbeat(protocol::integer(d, "heartbeat_interval", 45000));
            } else if (t == "RESUMED") {
                connected();
                if (hooks_.resumed) hooks_.resumed();
            } else if (hooks_.dispatch) {
                hooks_.dispatch(t, d, p.value("id", std::string()));
            }
        } catch (const std::exception& e) { log(LogLevel::warn, std::string("QQOfficial parse: ") + e.what()); }
    }

    void connected() {
        const int streak = reconnectStreak_.exchange(0);
        if (streak >= 3) log(LogLevel::info, "QQOfficial 已重新连上 QQ Gateway（之前连续 " + std::to_string(streak) + " 次重连失败）");
    }

    void identify() {
        bool members; std::string client;
        { std::lock_guard lock(mu_); members = options_.subscribeGroupMemberEvents; client = options_.clientName; }
        if (gateway_) gateway_->sendText(json{{"op", 2}, {"d", {
            {"token", "QQBot " + accessToken()}, {"intents", protocol::intents(members)},
            {"shard", json::array({0, 1})},
            {"properties", {{"$os", client}, {"$browser", client}, {"$device", client}}}}}}.dump());
    }
    void resume() {
        if (gateway_) gateway_->sendText(json{{"op", 6}, {"d", {
            {"token", "QQBot " + accessToken()}, {"session_id", sessionId_}, {"seq", seq_}}}}.dump());
    }
    void scheduleGatewayReconnect(int seconds) {
        if (stopping_ || gatewayUrl().empty()) return;
        if (reconnectScheduled_.exchange(true)) return;   // op 7 / op 9 之后服务端通常还会关连接，只排一次
        if (hooks_.reconnecting) hooks_.reconnecting();
        auto self = shared_from_this();
        drogon::app().getLoop()->runAfter(static_cast<double>(seconds), [self] {
            self->reconnectScheduled_ = false;
            const auto url = self->gatewayUrl();
            if (self->stopping_ || url.empty()) return;
            // 令牌已过期就先换令牌，否则 identify / resume 只会一再被拒。
            if (!self->tokenUsable()) { self->reconnectAfterToken_ = true; self->fetchAccessToken(); return; }
            self->connectGateway(url);
        });
    }
    void beginHeartbeat(int ms) {
        if (heartbeatTimer_) drogon::app().getLoop()->invalidateTimer(*heartbeatTimer_);
        auto self = shared_from_this();
        const int intervalMs = ms > 0 ? ms : 1000;
        heartbeatTimer_ = drogon::app().getLoop()->runEvery(static_cast<double>(intervalMs) / 1000.0, [self] {
            if (self->gateway_) self->gateway_->sendText(json{{"op", 1}, {"d", self->seq_ >= 0 ? json(self->seq_) : json(nullptr)}}.dump());
        });
    }

    mutable std::mutex mu_;
    Options options_;
    Hooks hooks_;
    std::string accessToken_;
    std::atomic<uint64_t> generation_{0};
    bool fetchingToken_ = false;
    std::vector<RefreshDone> refreshWaiters_;
    Clock::time_point tokenExpiresAt_{};
    std::atomic<bool> stopping_{false};
    std::atomic<int> tokenFailures_{0}, reconnectStreak_{0};
    std::atomic<bool> notifiedTokenFailure_{false}, reconnectAfterToken_{false}, reconnectScheduled_{false};
    std::string sessionId_, gatewayUrl_, gatewayError_;
    int64_t seq_ = -1;
    std::shared_ptr<GatewaySocket> gateway_;
    std::optional<trantor::TimerId> heartbeatTimer_, accessTokenTimer_;
};

}  // namespace catofficial
