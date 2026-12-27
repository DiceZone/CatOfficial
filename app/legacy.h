#pragma once

// 普通 QQ 号上的 OneBot 实现（如 NapCat / openopq / 上游 OneBot v11 网关）：
//   · 默认（relay = false）：只读取群消息供官民绑定认出真实 QQ 号与群号；
//   · 开启透传中继（relay = true）：
//       - 保留全部上游业务事件（message / message_sent / notice / request 及扩展字段）并交由中枢转发给下游连接；
//       - 拦截上游 meta_event（heartbeat / lifecycle）避免双份心跳，由下游连接按各自配置统一产生；
//       - 下游动作原样转发给上游（保留 rawAction 与 params），通过内部 echo 隔离与流式分片透传回写下游；
//       - 断线、重连切换与超时均立即清理挂起请求并返回 1200，不阻塞下游。
// 两种连接方式：
//   · 反向（默认）：CatOfficial 监听 host:port，在 NapCat 里添加 WebSocket 客户端连过来；
//   · 正向：CatOfficial 连 NapCat 的 WebSocket 服务端。

#include "config.h"
#include "json5.h"
#include "onebot.h"
#include "platform/instance_guard.h"

#include <catofficial/log.h>

#include <drogon/WebSocketClient.h>
#include <drogon/drogon.h>
#include <ixwebsocket/IXWebSocketServer.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace catofficial::app {

struct LegacyMessage {
    std::string botId;
    int64_t groupId = 0;
    int64_t userId = 0;
    std::string role;    // owner / admin / member
    std::string text;    // 去掉 @ 与引用后的纯文本
};

class LegacyClient : public std::enable_shared_from_this<LegacyClient> {
public:
    using json = nlohmann::json;
    using Handler = std::function<void(const LegacyMessage&)>;
    using Done = std::function<void(json response)>;
    using StreamSink = std::function<void(const json& packet)>;

    struct Hooks {
        Handler onBindMessage;                                            // 官民绑定（始终生效）
        std::function<void(const json& event)> onEvent;                   // 透传业务事件（relay = true）
        std::function<bool(LegacyClient&, const json& event)> intercept;  // 自定义回复拦截；返回 true 则不再转发给下游
    };

    static constexpr std::size_t kMaxPendingActions = 1024;
    static constexpr int kDefaultActionTimeoutSec = 60;
    static constexpr int kUploadTimeoutSec = 600;

    LegacyClient(BotConfig config, Handler handler, Logger log)
        : LegacyClient(std::move(config), Hooks{std::move(handler), {}, {}}, std::move(log)) {}

    LegacyClient(BotConfig config, Hooks hooks, Logger log)
        : config_(std::move(config)), hooks_(std::move(hooks)), log_(std::move(log)),
          relayEnabled_(config_.relay) {}

    ~LegacyClient() { stop(); }

    void start() {
        stopping_ = false;
        if (auto* loop = drogon::app().getLoop()) {
            std::weak_ptr<LegacyClient> weak = weak_from_this();
            std::lock_guard lock(timerMu_);
            if (!sweepTimer_) {
                sweepTimer_ = loop->runEvery(1.0, [weak] {
                    if (auto self = weak.lock()) self->sweepTimeouts();
                });
            }
        }
        if (config_.reverse()) listen(); else connect();
    }

    void stop() {
        stopping_ = true;
        {
            std::lock_guard lock(timerMu_);
            if (sweepTimer_) {
                if (auto* loop = drogon::app().getLoop()) loop->invalidateTimer(*sweepTimer_);
                sweepTimer_.reset();
            }
        }
        {
            std::lock_guard lock(sendMu_);
            activeSession_ = 0;
            activeSend_ = {};
        }
        connected_ = false;
        listening_ = false;
        failAllPending("OneBot 机器人已停止");
        if (client_) client_->stop();
        if (server_) { server_->stop(); server_.reset(); }
    }

    const BotConfig& config() const { return config_; }
    const std::string& id() const { return config_.id; }
    bool relayEnabled() const { return relayEnabled_.load(); }
    bool online() const { return connected_.load(); }
    uint64_t received() const { return received_.load(); }
    uint64_t sent() const { return sent_.load(); }

    int64_t selfId() const {
        std::lock_guard lock(mu_);
        return selfId_;
    }

    std::string displayName() const {
        std::lock_guard lock(mu_);
        if (!config_.name.empty()) return config_.name;
        if (!nickname_.empty()) return nickname_;
        return config_.id;
    }

    /// 名称与透传开关可就地更新，无需断开重连上游 WS。
    void update(const BotConfig& config) {
        {
            std::lock_guard lock(mu_);
            config_.name = config.name;
            config_.relay = config.relay;
        }
        const bool wasRelay = relayEnabled_.exchange(config.relay);
        if (wasRelay && !config.relay) failAllPending("该 OneBot 机器人已关闭透传中继");
    }

    json status() const {
        std::lock_guard lock(mu_);
        const std::string disp = !config_.name.empty() ? config_.name : (!nickname_.empty() ? nickname_ : config_.id);
        return json{
            {"online", connected_.load()},
            {"self_id", selfId_},
            {"nickname", nickname_},
            {"display_name", disp},
            {"error", connected_ ? std::string() : error_},
            {"listening", listening_.load()},
            {"relay", relayEnabled_.load()},
            {"received", received_.load()},
            {"sent", sent_.load()}
        };
    }

    json lifecycle(const std::string& subType) const {
        return json{
            {"time", std::time(nullptr)},
            {"self_id", selfId()},
            {"post_type", "meta_event"},
            {"meta_event_type", "lifecycle"},
            {"sub_type", subType}
        };
    }

    json heartbeat(int interval) const {
        const bool up = connected_.load();
        return json{
            {"time", std::time(nullptr)},
            {"self_id", selfId()},
            {"post_type", "meta_event"},
            {"meta_event_type", "heartbeat"},
            {"status", {{"online", up}, {"good", up}, {"stat", json::object()}}},
            {"interval", interval}
        };
    }

    /// 等待动作结果的上限。上传要等文件传完才有回应，按普通动作的上限会误报失败，应用收到失败再传一次，群里就有两份文件。
    /// upload_file_stream 每片单独回应，按普通动作算。
    static int actionTimeoutSec(const std::string& rawAction) {
        const bool upload = stripActionSuffix(rawAction).rfind("upload_", 0) == 0 && !isStreamAction(rawAction);
        return upload ? kUploadTimeoutSec : kDefaultActionTimeoutSec;
    }

    /// 原样转发一个 OneBot 动作到上游 WS（含自定义 / NapCat 扩展动作与流式分片）。timeoutSec 为 0 时按动作决定。
    void handle(const std::string& rawAction, const json& rawParams, Done done, StreamSink streamSink = {},
                int timeoutSec = 0) {
        if (!done) return;
        const bool useStream = isStreamAction(rawAction);
        if (!relayEnabled()) {
            done(failedEnvelope(1400, "该 OneBot 机器人未开启透传中继", useStream));
            return;
        }
        std::function<bool(const std::string&)> sender;
        uint64_t session = 0;
        {
            std::lock_guard lock(sendMu_);
            sender = activeSend_;
            session = activeSession_;
        }
        if (!sender || session == 0 || !connected_.load()) {
            done(failedEnvelope(1200, "上游 OneBot 机器人未连接", useStream));
            return;
        }

        const std::string internalEcho = "co_relay:" + std::to_string(++echoSeq_);
        const bool isSend = isSendAction(rawAction);
        const bool multiFrame = isMultiFrameStreamAction(rawAction);
        const auto now = std::chrono::steady_clock::now();
        bool full = false;
        {
            std::lock_guard lock(pendingMu_);
            full = pending_.size() >= kMaxPendingActions;
            if (!full) pending_.emplace(internalEcho, Pending{
                session,
                std::move(done),
                std::move(streamSink),
                useStream,
                multiFrame,
                isSend,
                now,
                std::chrono::seconds(timeoutSec > 0 ? timeoutSec : actionTimeoutSec(rawAction))
            });
        }
        if (full) { done(failedEnvelope(1200, "上游 OneBot 并发动作数已达上限", useStream)); return; }

        const json params = rawParams.is_object() ? rawParams : json::object();
        const json req{
            {"action", rawAction},
            {"params", params},
            {"echo", internalEcho}
        };
        bool ok = false;
        try { ok = sender(req.dump()); } catch (...) { ok = false; }
        if (!ok) {
            std::optional<Pending> dropped;
            {
                std::lock_guard lock(pendingMu_);
                if (auto it = pending_.find(internalEcho); it != pending_.end()) {
                    dropped = std::move(it->second);
                    pending_.erase(it);
                }
            }
            if (dropped && dropped->done)
                dropped->done(failedEnvelope(1200, "发送动作到上游 OneBot 失败", dropped->useStream));
        }
    }

    /// HTTP POST 快速操作透传给上游的 `.handle_quick_operation`。
    void quickOperation(const json& event, const json& op) {
        if (!relayEnabled() || !op.is_object() || op.empty() || !event.is_object()) return;
        handle(".handle_quick_operation", json{{"context", event}, {"operation", op}}, [weak = weak_from_this()](json r) {
            if (auto self = weak.lock(); self && r.value("status", std::string()) != "ok")
                self->say(LogLevel::warn, "透传快速操作失败：" + protocol::text(r, "message"));
        });
    }

    /// 扫描并失败已超时的上游挂起动作（供定时器与单元测试调用）。
    void sweepTimeouts(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
        std::vector<Pending> expired;
        {
            std::lock_guard lock(pendingMu_);
            for (auto it = pending_.begin(); it != pending_.end();) {
                if (now - it->second.lastActivity >= it->second.timeout) {
                    expired.push_back(std::move(it->second));
                    it = pending_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& p : expired) {
            if (p.done) p.done(failedEnvelope(1200, "上游 OneBot 动作超时", p.useStream));
        }
    }

    /// 挂载一个自定义上游会话（测试或内部适配器使用）；返回会话 ID。
    uint64_t attachSession(std::function<bool(const std::string&)> sender, int64_t knownSelfId = 0) {
        uint64_t prev = 0;
        uint64_t next = 0;
        {
            std::lock_guard lock(sendMu_);
            prev = activeSession_;
            next = ++nextSession_;
            activeSession_ = next;
            activeSend_ = std::move(sender);
        }
        if (knownSelfId > 0) {
            std::lock_guard lock(mu_);
            selfId_ = knownSelfId;
        }
        connected_ = true;
        setError({});
        if (prev != 0) failPendingForSession(prev, "上游 OneBot 连接已切换");
        return next;
    }

    /// 断开指定上游会话并立即清理其挂起请求。
    void detachSession(uint64_t sessionId, const std::string& reason = "连接已断开") {
        bool wasActive = false;
        {
            std::lock_guard lock(sendMu_);
            if (activeSession_ == sessionId) {
                activeSession_ = 0;
                activeSend_ = {};
                wasActive = true;
            }
        }
        if (wasActive) {
            connected_ = false;
            setError(reason);
        }
        failPendingForSession(sessionId, "上游 OneBot " + reason);
    }

    /// 处理一条来自上游 WS 的原始文本帧（测试可直接注入）。
    void receiveRaw(const std::string& raw) { onMessage(raw); }

    /// 消息段或字符串 → 纯文本（去掉 @、引用与其他非文字段）。
    static std::string plainText(const json& message) {
        if (message.is_string()) {
            std::string s = message.get<std::string>(), out;
            for (std::size_t i = 0; i < s.size();) {
                if (s.compare(i, 4, "[CQ:") == 0) {
                    const auto end = s.find(']', i);
                    if (end != std::string::npos) { i = end + 1; continue; }
                }
                out += s[i++];
            }
            return unescape(out);
        }
        std::string out;
        if (message.is_array())
            for (const auto& seg : message)
                if (protocol::text(seg, "type") == "text") out += protocol::text(protocol::object(seg, "data"), "text");
        return out;
    }

    static std::string stripActionSuffix(const std::string& rawAction) {
        for (const char* suffix : {"_async", "_rate_limited"}) {
            const std::string_view s(suffix);
            if (rawAction.size() > s.size() && rawAction.compare(rawAction.size() - s.size(), s.size(), s) == 0)
                return rawAction.substr(0, rawAction.size() - s.size());
        }
        return rawAction;
    }

    static bool isMultiFrameStreamAction(const std::string& rawAction) {
        const auto action = stripActionSuffix(rawAction);
        return action == "download_file_stream"
            || action == "download_file_image_stream"
            || action == "download_file_record_stream"
            || action == "test_download_stream";
    }

    static bool isStreamAction(const std::string& rawAction) {
        const auto action = stripActionSuffix(rawAction);
        return action == "upload_file_stream" || isMultiFrameStreamAction(rawAction);
    }

    static bool isSendAction(const std::string& rawAction) {
        const auto action = stripActionSuffix(rawAction);
        return action == "send_msg" || action == "send_private_msg" || action == "send_group_msg"
            || action == "send_forward_msg" || action == "send_group_forward_msg" || action == "send_private_forward_msg";
    }

private:
    struct Pending {
        uint64_t session = 0;
        Done done;
        StreamSink streamSink;
        bool useStream = false;
        bool multiFrameStream = false;
        bool isSend = false;
        std::chrono::steady_clock::time_point lastActivity;
        std::chrono::seconds timeout{kDefaultActionTimeoutSec};
    };

    static json failedEnvelope(int retcode, const std::string& message, bool useStream) {
        json data = useStream ? json{{"type", "error"}, {"data_type", "error"}} : json(nullptr);
        return json{
            {"status", "failed"},
            {"retcode", retcode},
            {"data", std::move(data)},
            {"message", message},
            {"wording", message},
            {"echo", nullptr},
            {"stream", useStream ? "stream-action" : "normal-action"}
        };
    }

    static std::string toLowerAscii(std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    static std::string urlDecodeQuery(const std::string& s) {
        std::string out;
        for (std::size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '+') out += ' ';
            else if (s[i] == '%' && i + 2 < s.size()
                && std::isxdigit(static_cast<unsigned char>(s[i + 1]))
                && std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
                out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
                i += 2;
            } else {
                out += s[i];
            }
        }
        return out;
    }

    static std::string unescape(std::string s) {
        for (const auto& [from, to] : {std::pair<std::string, std::string>{"&#91;", "["}, {"&#93;", "]"}, {"&#44;", ","}, {"&amp;", "&"}}) {
            for (std::size_t p = 0; (p = s.find(from, p)) != std::string::npos;) { s.replace(p, from.size(), to); p += to.size(); }
        }
        return s;
    }

    std::string label() const { std::lock_guard lock(mu_); return config_.name.empty() ? config_.id : config_.name; }
    void say(LogLevel level, const std::string& message) const { if (log_) log_(level, "OneBot 机器人「" + label() + "」：" + message); }
    void setError(const std::string& e) { std::lock_guard lock(mu_); error_ = e; }

    void failPendingForSession(uint64_t sessionId, const std::string& reason) {
        std::vector<Pending> failed;
        {
            std::lock_guard lock(pendingMu_);
            for (auto it = pending_.begin(); it != pending_.end();) {
                if (it->second.session == sessionId) {
                    failed.push_back(std::move(it->second));
                    it = pending_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& p : failed) {
            if (p.done) p.done(failedEnvelope(1200, reason, p.useStream));
        }
    }

    void failAllPending(const std::string& reason) {
        std::vector<Pending> failed;
        {
            std::lock_guard lock(pendingMu_);
            for (auto& [k, v] : pending_) failed.push_back(std::move(v));
            pending_.clear();
        }
        for (auto& p : failed) {
            if (p.done) p.done(failedEnvelope(1200, reason, p.useStream));
        }
    }

    // ── 反向：CatOfficial 监听 ─────────────────────────────

    void listen() {
        server_ = std::make_unique<ix::WebSocketServer>(config_.port, config_.host, ix::SocketServer::kDefaultTcpBacklog, 8);
        server_->disablePerMessageDeflate();
        std::weak_ptr<LegacyClient> weak = weak_from_this();
        server_->setOnConnectionCallback([weak](std::weak_ptr<ix::WebSocket> socket, std::shared_ptr<ix::ConnectionState>) {
            auto ws = socket.lock(); if (!ws) return;
            auto state = std::make_shared<std::pair<bool, uint64_t>>(false, 0);
            ws->setOnMessageCallback([weak, socket, state](const ix::WebSocketMessagePtr& msg) {
                auto self = weak.lock(); auto ws = socket.lock();
                if (!self || !ws) return;
                if (msg->type == ix::WebSocketMessageType::Open) {
                    auto headerCI = [&](const std::string& name) {
                        const auto target = toLowerAscii(name);
                        for (const auto& [k, v] : msg->openInfo.headers)
                            if (toLowerAscii(k) == target) return v;
                        return std::string();
                    };
                    std::string given;
                    const auto& uri = msg->openInfo.uri;
                    if (const auto q = uri.find('?'); q != std::string::npos) {
                        std::size_t p = q + 1;
                        while (p <= uri.size()) {
                            const auto amp = uri.find('&', p);
                            const auto part = uri.substr(p, amp == std::string::npos ? std::string::npos : amp - p);
                            const auto eq = part.find('=');
                            if (eq != std::string::npos && urlDecodeQuery(part.substr(0, eq)) == "access_token") {
                                const auto val = urlDecodeQuery(part.substr(eq + 1));
                                if (!val.empty()) { given = val; break; }
                            }
                            if (amp == std::string::npos) break;
                            p = amp + 1;
                        }
                    }
                    if (given.empty()) {
                        given = headerCI("Authorization");
                        const auto low = toLowerAscii(given);
                        if (low.rfind("bearer ", 0) == 0) given = given.substr(7);
                        else if (low.rfind("token ", 0) == 0) given = given.substr(6);
                    }
                    if (!self->config_.token.empty() && given != self->config_.token) {
                        self->say(LogLevel::warn, "拒绝了令牌不正确的连接");
                        ws->sendText(failedEnvelope(1403, "token验证失败", false).dump());
                        ws->close(1008, "unauthorized");
                        return;
                    }
                    int64_t hintedSelf = 0;
                    if (const auto id = headerCI("X-Self-ID"); !id.empty()) {
                        if (const auto n = onebot::number(json(id))) hintedSelf = *n;
                    }
                    state->first = true;
                    state->second = self->attachSession([socket](const std::string& text) {
                        auto w = socket.lock();
                        if (!w) return false;
                        return w->sendText(text).success;
                    }, hintedSelf);
                    self->say(LogLevel::info, "已连入");
                    ws->sendText(json{{"action", "get_login_info"}, {"params", json::object()}, {"echo", "catofficial-login"}}.dump());
                } else if (msg->type == ix::WebSocketMessageType::Message) {
                    if (state->first) self->onMessage(msg->str);
                } else if (msg->type == ix::WebSocketMessageType::Close) {
                    if (state->first) {
                        state->first = false;
                        self->detachSession(state->second, "连接已断开");
                        self->say(LogLevel::warn, "连接已断开");
                    }
                }
            });
        });
        // Windows 上 SO_REUSEADDR 让两个进程能同时绑同一端口，先探测有没有人在监听。
        const auto result = portInUse(config_.port, config_.host)
            ? std::pair<bool, std::string>{false, "端口已被其他程序占用"} : server_->listen();
        if (!result.first) {
            listening_ = false;
            setError("无法监听 " + config_.host + ":" + std::to_string(config_.port) + "：" + result.second);
            say(LogLevel::error, "无法监听 " + config_.host + ":" + std::to_string(config_.port) + "：" + result.second);
            server_.reset();
            return;
        }
        server_->start();
        listening_ = true;
        setError("等待连入");
        say(LogLevel::info, "等待连入 ws://" + config_.host + ":" + std::to_string(config_.port) + "/");
    }

    // ── 正向：CatOfficial 连出去 ───────────────────────────

    void connect() {
        if (stopping_) return;
        const auto scheme = config_.url.find("://");
        const auto slash = scheme == std::string::npos ? std::string::npos : config_.url.find('/', scheme + 3);
        const std::string origin = slash == std::string::npos ? config_.url : config_.url.substr(0, slash);
        const std::string path = slash == std::string::npos ? "/" : config_.url.substr(slash);
        client_ = drogon::WebSocketClient::newWebSocketClient(origin);
        auto req = drogon::HttpRequest::newHttpRequest();
        req->setPath(path);
        if (!config_.token.empty()) req->addHeader("Authorization", "Bearer " + config_.token);
        std::weak_ptr<LegacyClient> weak = weak_from_this();
        auto sessionId = std::make_shared<uint64_t>(0);
        client_->setMessageHandler([weak](std::string&& message, const drogon::WebSocketClientPtr&, const drogon::WebSocketMessageType& type) {
            if (type != drogon::WebSocketMessageType::Text) return;
            if (auto self = weak.lock()) self->onMessage(message);
        });
        client_->setConnectionClosedHandler([weak, sessionId](const drogon::WebSocketClientPtr&) {
            auto self = weak.lock(); if (!self || self->stopping_) return;
            if (*sessionId != 0) {
                self->detachSession(*sessionId, "连接已断开");
                *sessionId = 0;
                self->say(LogLevel::warn, "连接已断开");
            }
            self->retry("连接已断开");
        });
        client_->connectToServer(req, [weak, sessionId](drogon::ReqResult result, const drogon::HttpResponsePtr& resp, const drogon::WebSocketClientPtr& client) {
            auto self = weak.lock(); if (!self) return;
            if (self->stopping_) { client->stop(); return; }
            if (result != drogon::ReqResult::Ok) {
                self->retry(resp && resp->statusCode() == drogon::k401Unauthorized ? "访问令牌不正确" : "连接失败：" + drogon::to_string(result));
                return;
            }
            std::weak_ptr<drogon::WebSocketClient> weakClient = client;
            *sessionId = self->attachSession([weakClient](const std::string& text) {
                auto c = weakClient.lock();
                if (!c) return false;
                auto conn = c->getConnection();
                if (!conn || !conn->connected()) return false;
                conn->send(text);
                return true;
            });
            self->say(LogLevel::info, "已连接");
            if (auto conn = client->getConnection()) conn->send(json{{"action", "get_login_info"}, {"params", json::object()}, {"echo", "catofficial-login"}}.dump());
        });
    }

    void retry(const std::string& error) {
        setError(error);
        if (stopping_) return;
        std::weak_ptr<LegacyClient> weak = weak_from_this();
        if (auto* loop = drogon::app().getLoop())
            loop->runAfter(5.0, [weak] { if (auto self = weak.lock()) self->connect(); });
    }

    /// 上游内容不可信：字段缺失、为 null 或类型不对都按没有处理，其余异常记日志，不能让它们逃出网络线程（会终止整个进程）。
    void onMessage(const std::string& raw) {
        try { process(raw); }
        catch (const std::exception& e) { say(LogLevel::warn, std::string("处理上游消息失败：") + e.what()); }
    }

    void process(const std::string& raw) {
        const auto parsed = json5::parse(raw);
        if (!parsed || !parsed->is_object()) return;
        const json& j = *parsed;

        // 1. 内部登录信息探测响应
        if (j.contains("echo") && j["echo"].is_string() && j["echo"].get_ref<const std::string&>() == "catofficial-login") {
            const auto data = j.contains("data") && j["data"].is_object() ? j["data"] : json::object();
            std::lock_guard lock(mu_);
            if (data.contains("user_id")) {
                if (const auto n = onebot::number(data["user_id"])) selfId_ = *n;
            }
            if (data.contains("nickname") && data["nickname"].is_string()) nickname_ = data["nickname"].get<std::string>();
            return;
        }

        // 2. 下游转发动作的上游响应帧（含流式分片）
        if (j.contains("echo") && j["echo"].is_string()) {
            const auto& echoKey = j["echo"].get_ref<const std::string&>();
            if (echoKey.rfind("co_relay:", 0) == 0) {
                handleActionReply(echoKey, j);
                return;
            }
        }

        // 3. 事件帧
        if (!j.contains("post_type") || !j["post_type"].is_string()) return;
        const std::string postType = j["post_type"].get<std::string>();
        if (j.contains("self_id")) {
            if (const auto n = onebot::number(j["self_id"])) {
                std::lock_guard lock(mu_);
                selfId_ = *n;
            }
        }

        // 3a. 官民绑定监听（无论是否开启透传均保持生效）
        if (postType == "message" && protocol::text(j, "message_type") == "group" && hooks_.onBindMessage) {
            LegacyMessage m;
            m.botId = config_.id;
            m.groupId = onebot::number(j.value("group_id", json())).value_or(0);
            m.userId = onebot::number(j.value("user_id", json())).value_or(0);
            m.role = protocol::text(protocol::object(j, "sender"), "role");
            if (m.role.empty()) m.role = "member";
            m.text = plainText(j.contains("message") ? j["message"] : json(protocol::text(j, "raw_message")));
            const auto first = m.text.find_first_not_of(" \t\r\n");
            m.text = first == std::string::npos ? std::string() : m.text.substr(first, m.text.find_last_not_of(" \t\r\n") - first + 1);
            if (m.groupId && m.userId) hooks_.onBindMessage(m);
        }

        // 3b. 元事件（heartbeat / lifecycle）由下游连接各自统一产生，不直接透传
        if (postType == "meta_event") return;

        // 3c. 透传业务事件（message / message_sent / notice / request 及扩展事件）
        if (!relayEnabled()) return;
        if (postType == "message") ++received_;

        json event = j;
        if (!event.contains("self_id") || event["self_id"].is_null()) {
            const auto sid = selfId();
            if (sid > 0) event["self_id"] = sid;
        }
        if (postType == "message" && hooks_.intercept && hooks_.intercept(*this, event)) return;
        if (hooks_.onEvent) hooks_.onEvent(event);
    }

    void handleActionReply(const std::string& echoKey, const json& reply) {
        StreamSink streamSink;
        json streamPacket;
        bool isIntermediate = false;
        std::optional<Pending> finished;
        {
            std::lock_guard lock(pendingMu_);
            auto it = pending_.find(echoKey);
            if (it == pending_.end()) return;
            Pending& p = it->second;
            const bool replyIsOk = protocol::text(reply, "status") == "ok";
            const bool replyIsStream = protocol::text(reply, "stream") == "stream-action";
            const bool dataIsStreamChunk = protocol::text(protocol::object(reply, "data"), "type") == "stream";
            if (p.multiFrameStream && replyIsOk && replyIsStream && dataIsStreamChunk) {
                p.lastActivity = std::chrono::steady_clock::now();
                streamSink = p.streamSink;
                streamPacket = reply["data"];
                isIntermediate = true;
            } else {
                finished = std::move(p);
                pending_.erase(it);
            }
        }
        if (isIntermediate) {
            if (streamSink) streamSink(streamPacket);
            return;
        }
        if (!finished || !finished->done) return;
        json normalized = reply;
        const auto rc = normalized.contains("retcode") ? onebot::number(normalized["retcode"]) : std::nullopt;
        if (protocol::text(normalized, "status").empty()) normalized["status"] = rc.value_or(0) == 0 ? "ok" : "failed";
        const bool ok = protocol::text(normalized, "status") == "ok";
        normalized["retcode"] = rc.value_or(ok ? 0 : 1200);
        if (!normalized.contains("message") || !normalized["message"].is_string()) normalized["message"] = "";
        if (!normalized.contains("wording") || !normalized["wording"].is_string()) normalized["wording"] = normalized["message"];
        if (protocol::text(normalized, "stream").empty()) normalized["stream"] = finished->useStream ? "stream-action" : "normal-action";
        if (finished->isSend && ok) ++sent_;
        // 回应转换失败时也要给下游一个结果，不能让它一直等。
        try { finished->done(std::move(normalized)); }
        catch (const std::exception& e) {
            say(LogLevel::warn, std::string("转换上游回应失败：") + e.what());
            finished->done(failedEnvelope(1200, "上游 OneBot 的回应格式不正确", finished->useStream));
        }
    }

    BotConfig config_;
    Hooks hooks_;
    Logger log_;
    drogon::WebSocketClientPtr client_;
    std::unique_ptr<ix::WebSocketServer> server_;
    std::atomic<bool> stopping_{false}, connected_{false}, listening_{false};
    std::atomic<bool> relayEnabled_{false};
    std::atomic<uint64_t> received_{0}, sent_{0};
    std::atomic<uint64_t> echoSeq_{0};
    mutable std::mutex mu_;
    int64_t selfId_ = 0;
    std::string nickname_, error_;
    std::mutex sendMu_;
    uint64_t nextSession_ = 0;
    uint64_t activeSession_ = 0;
    std::function<bool(const std::string&)> activeSend_;
    std::mutex pendingMu_;
    std::map<std::string, Pending> pending_;
    std::mutex timerMu_;
    std::optional<trantor::TimerId> sweepTimer_;
};

}  // namespace catofficial::app
