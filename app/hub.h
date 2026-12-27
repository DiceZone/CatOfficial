#pragma once

// 中枢：管理所有机器人（官方与原 QQ）、OneBot 连接上的事件分发、动作路由与通知。
//   · 事件：官方机器人产生的 OneBot 事件，送到服务这个机器人的连接。
//   · 动作：按 self_id（参数或请求头）找到机器人；没给时用连接服务的第一个机器人。
//   · 配置变化时 apply()：增删改机器人、更新邮件与绑定设置，不需要重启。

#include "bind.h"
#include "config.h"
#include "imagecache.h"
#include "legacy.h"
#include "logbuf.h"
#include "mailer.h"
#include "relay.h"
#include "replies.h"
#include "store.h"
#include "sysinfo.h"

#include <catofficial/webhook.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

namespace catofficial::app {

class Hub : public std::enable_shared_from_this<Hub> {
public:
    /// 写一条运行日志（面板「运行日志」与控制台）。
    void log(LogLevel level, const std::string& message) const { say(level, message); }
    /// 程序事件通知（如在线更新）：按设置发邮件，并私聊各官方机器人的主人。
    void announce(const std::string& subject, const std::string& body) {
        say(LogLevel::info, subject + "：" + body.substr(0, body.find('\n')));
        const auto cfg = config();
        if (cfg.smtp.notifyErrors && mailer_) mailer_->notifyAll(subject, body);
        if (!cfg.notifyMasters) return;
        const auto running = relays();
        for (const auto& m : cfg.masters)
            for (const auto& r : running)
                if (r->id() == m.botId && r->bot()->online()) r->sendPrivateText(m.openId, body);
    }
    using json = nlohmann::json;
    using Sink = std::function<void(const json& event)>;

    Hub(Config config, std::shared_ptr<Store> store, Logger log)
        : config_(std::move(config)), store_(std::move(store)), log_(std::move(log)) {}

    void setReplies(std::shared_ptr<ReplyService> replies) { std::lock_guard lock(mu_); replies_ = std::move(replies); }
    std::shared_ptr<ReplyService> replies() const { std::lock_guard lock(mu_); return replies_; }
    void setLifecycleHooks(std::function<bool()> onRestart, std::function<bool()> onExit) {
        std::lock_guard lock(mu_);
        onRestart_ = std::move(onRestart);
        onExit_ = std::move(onExit);
    }
    std::time_t startedAt() const { return started_; }

    void init() {
        mailer_ = std::make_shared<Mailer>(config_.smtp, log_);
        {
            std::lock_guard lock(mu_);
            bind_ = std::make_shared<BindService>(config_.bind, store_, mailer_, log_);
        }
        std::weak_ptr<Hub> weak = weak_from_this();
        LogBuffer::get().setErrorSink([weak](const std::string& message) { if (auto self = weak.lock()) self->reportError(message); });
    }

    /// 按当前配置启动全部机器人（事件循环开始后调用）。
    void start() { applyBots({}, config().bots); }

    void stop() {
        std::vector<std::shared_ptr<Relay>> relays;
        std::map<std::string, std::shared_ptr<LegacyClient>> legacies;
        { std::lock_guard lock(mu_); relays.swap(relays_); legacies.swap(legacies_); }
        for (auto& r : relays) r->stop();
        for (auto& [id, l] : legacies) l->stop();
    }

    /// 应用新配置中可以热加载的部分：机器人、邮件、绑定指令、日志级别、消息保留天数。
    void apply(const Config& next) {
        const auto previous = config();
        { std::lock_guard lock(mu_); config_ = next; }
        mailer_->setConfig(next.smtp);
        ImageCache::get().setDays(next.imageCacheDays);
        applyBots(previous.bots, next.bots);
        LogBuffer::get().setMinimum(next.logLevel);
    }

    Config config() const { std::lock_guard lock(mu_); return config_; }
    std::shared_ptr<Store> store() const { return store_; }
    std::shared_ptr<Mailer> mailer() const { return mailer_; }
    std::shared_ptr<BindService> bind() const { std::lock_guard lock(mu_); return bind_; }
    std::vector<std::shared_ptr<Relay>> relays() const { std::lock_guard lock(mu_); return relays_; }

    std::shared_ptr<Relay> relay(const std::string& botId) const {
        std::lock_guard lock(mu_);
        for (const auto& r : relays_) if (r->id() == botId) return r;
        return nullptr;
    }
    std::shared_ptr<LegacyClient> legacy(const std::string& botId) const {
        std::lock_guard lock(mu_);
        auto it = legacies_.find(botId);
        return it == legacies_.end() ? nullptr : it->second;
    }

    /// 统一机器人端点：同时封装官方机器人（Relay）与开启透传的 OneBot 机器人（LegacyClient）。
    struct Endpoint {
        std::shared_ptr<Relay> official;
        std::shared_ptr<LegacyClient> onebot;

        explicit operator bool() const { return official != nullptr || onebot != nullptr; }
        bool operator==(const Endpoint& o) const { return official == o.official && onebot == o.onebot; }
        bool operator!=(const Endpoint& o) const { return !(*this == o); }
        std::string id() const { return official ? official->id() : onebot ? onebot->id() : std::string(); }
        int64_t selfId() const { return official ? official->selfId() : onebot ? onebot->selfId() : int64_t(0); }
        json lifecycle(const std::string& subType) const {
            return official ? official->lifecycle(subType) : onebot->lifecycle(subType);
        }
        json heartbeat(int interval) const {
            return official ? official->heartbeat(interval) : onebot->heartbeat(interval);
        }
        void handle(const std::string& action, const json& params, Relay::Done done, Relay::StreamSink sink = {}) const {
            if (official) official->handle(action, params, std::move(done), std::move(sink));
            else if (onebot) onebot->handle(action, params, std::move(done), std::move(sink));
        }
        void quickOperation(const json& event, const json& op) const {
            if (official) official->quickOperation(event, op);
            else if (onebot) onebot->quickOperation(event, op);
        }
    };

    /// 连接服务的官方机器人（按配置顺序）。
    std::vector<std::shared_ptr<Relay>> relaysFor(const ConnectionConfig& conn) const {
        std::vector<std::shared_ptr<Relay>> out;
        for (const auto& r : relays()) if (conn.serves(r->id())) out.push_back(r);
        return out;
    }

    /// 全部可提供下游服务的机器人（官方机器人 + 开启透传的 OneBot 机器人，按配置顺序）。
    std::vector<Endpoint> endpoints() const {
        std::lock_guard lock(mu_);
        std::vector<Endpoint> out;
        for (const auto& b : config_.bots) {
            if (!b.enabled) continue;
            if (b.official()) {
                for (const auto& r : relays_) if (r->id() == b.id) { out.push_back(Endpoint{r, nullptr}); break; }
            } else {
                if (auto it = legacies_.find(b.id); it != legacies_.end() && it->second->relayEnabled())
                    out.push_back(Endpoint{nullptr, it->second});
            }
        }
        return out;
    }

    /// 连接服务的机器人（官方机器人 + 开启透传的 OneBot 机器人，按配置顺序）。
    std::vector<Endpoint> endpointsFor(const ConnectionConfig& conn) const {
        std::vector<Endpoint> out;
        for (const auto& ep : endpoints()) if (conn.serves(ep.id())) out.push_back(ep);
        return out;
    }

    // ── 事件分发 ────────────────────────────────────────────

    int addSink(const ConnectionConfig& conn, std::vector<std::string> bots, Sink sink) {
        std::lock_guard lock(sinkMu_);
        const int id = ++nextSink_;
        sinks_[id] = Entry{conn.id, std::move(bots), conn.reportSelf, conn.messageFormat == "string", std::move(sink)};
        return id;
    }
    void removeSink(int id) { std::lock_guard lock(sinkMu_); sinks_.erase(id); }

    /// 连接的设置变了（服务的机器人、消息格式、是否上报自身消息）：更新已有订阅。
    /// keepBots 为 true 时保留订阅原有的机器人范围（反向 WS 一条连接只对应一个机器人）。
    void updateSinks(const ConnectionConfig& conn, bool keepBots) {
        std::lock_guard lock(sinkMu_);
        for (auto& [id, entry] : sinks_) {
            if (entry.connId != conn.id) continue;
            if (!keepBots) entry.bots = conn.bots;
            entry.reportSelf = conn.reportSelf;
            entry.asString = conn.messageFormat == "string";
        }
    }

    /// 发往某个连接的全部订阅者（心跳用）。
    void emitTo(const std::string& connId, const std::string& botId, const json& event) { dispatch(&connId, botId, event); }
    void emit(const std::string& botId, const json& event) { dispatch(nullptr, botId, event); }

    /// 字符串/数组格式的连接：双向转换消息体并同步 message_format（顶层事件、data、data.messages[]、data[].lastestMsg）。
    static json formatted(const json& value, bool asString) {
        json out = value;
        auto convert = [asString](json& obj) {
            if (!obj.is_object() || !obj.contains("message")) return;
            const auto postType = protocol::text(obj, "post_type");
            const bool isMessageObj = obj["message"].is_array()
                || obj.contains("message_format")
                || obj.contains("message_type")
                || postType == "message"
                || postType == "message_sent";
            if (!isMessageObj) return;
            if (asString) {
                if (obj["message"].is_array()) {
                    const auto raw = obj.contains("raw_message") && obj["raw_message"].is_string()
                        ? obj["raw_message"].get<std::string>()
                        : onebot::toCq(obj["message"]);
                    obj["message"] = raw;
                }
                obj["message_format"] = "string";
            } else {
                if (obj["message"].is_string()) {
                    const auto raw = obj["message"].get<std::string>();
                    if (!obj.contains("raw_message") || !obj["raw_message"].is_string()) obj["raw_message"] = raw;
                    obj["message"] = onebot::parseCq(raw);
                    obj["message_format"] = "array";
                } else if (obj["message"].is_array() && !obj.contains("message_format")) {
                    obj["message_format"] = "array";
                }
            }
        };
        convert(out);
        if (out.is_object() && out.contains("data")) {
            auto& data = out["data"];
            convert(data);
            if (data.is_object() && data.contains("messages") && data["messages"].is_array()) {
                for (auto& item : data["messages"]) convert(item);
            } else if (data.is_array()) {
                for (auto& item : data) {
                    convert(item);
                    if (item.is_object() && item.contains("lastestMsg")) convert(item["lastestMsg"]);
                }
            }
        }
        return out;
    }

    // ── 动作路由 ────────────────────────────────────────────

    void handle(const ConnectionConfig& conn, int64_t selfIdHint, const std::string& action, const json& params,
                Relay::Done done, Relay::StreamSink streamSink = {}) {
        auto candidates = endpointsFor(conn);
        int64_t wanted = selfIdHint;
        if (params.is_object() && params.contains("self_id")) if (const auto n = onebot::number(params["self_id"])) wanted = *n;
        Endpoint target;
        for (const auto& ep : candidates) if (wanted && ep.selfId() == wanted) { target = ep; break; }
        if (!target && !wanted && !candidates.empty()) target = candidates.front();
        if (!target) { done(Relay::failed(1400, wanted ? "这个连接没有服务 self_id 为 " + std::to_string(wanted) + " 的机器人" : "这个连接还没有可用的机器人")); return; }
        const bool asString = conn.messageFormat == "string";
        target.handle(action, params, [done, asString](json response) { done(formatted(response, asString)); }, std::move(streamSink));
    }

    webhook::Reply acceptWebhook(const std::string& appId, const std::string& timestamp, const std::string& signature, const std::string& raw) {
        auto relay = webhooks_.find(appId, [](const Relay&) { return true; });
        if (!relay) return {404, {}, {}};
        return relay->acceptWebhook(timestamp, signature, raw);
    }

    /// 读取官民绑定文件：[{"type":"user"|"group","openid":"…","qq":123}]。
    void loadBindings(const std::filesystem::path& file) {
        std::ifstream in(file, std::ios::binary);
        if (!in) return;
        const auto list = json::parse(in, nullptr, false);
        if (!list.is_array()) { say(LogLevel::warn, "官民绑定文件不是 JSON 数组，已忽略"); return; }
        int applied = 0;
        for (const auto& item : list) {
            if (!item.is_object()) continue;
            const auto kind = item.value("type", std::string("user")) == "group" ? Kind::group : Kind::user;
            const auto openId = protocol::text(item, "openid");
            const auto qq = onebot::number(item.value("qq", json()));
            if (openId.empty() || !qq) continue;
            if (store_->bind(kind, openId, *qq)) ++applied;
            else say(LogLevel::warn, "官民绑定冲突：号码 " + std::to_string(*qq) + " 已对应另一个 OpenID");
        }
        say(LogLevel::info, "已载入官民绑定 " + std::to_string(applied) + " 条");
    }

    void prune() {
        const int days = config().messageRetentionDays;
        if (days > 0) store_->pruneMessages(static_cast<int64_t>(std::time(nullptr)) - static_cast<int64_t>(days) * 86400);
        std::thread([] { ImageCache::get().prune(); }).detach();
    }

    // ── 自定义回复的变量 ────────────────────────────────────

    /// 运行时长写成「x天x小时x分钟」。
    static std::string formatUptime(int64_t seconds) {
        if (seconds < 0) seconds = 0;
        return std::to_string(seconds / 86400) + "天" + std::to_string(seconds % 86400 / 3600) + "小时" + std::to_string(seconds % 3600 / 60) + "分钟";
    }
    static std::string formatTime(std::time_t t, const char* format) {
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        char buf[64];
        std::strftime(buf, sizeof(buf), format, &tm);
        return buf;
    }

    /// 变量说明（管理面板的变量列表用），顺序即显示顺序。
    static const std::vector<std::pair<std::string, std::string>>& variableHelp() {
        static const std::vector<std::pair<std::string, std::string>> list{
            {"version", "CatOfficial 版本"}, {"platform", "运行平台（操作系统）"}, {"arch", "处理器架构"},
            {"uptime", "运行时长（x天x小时x分钟）"}, {"uptime_days", "运行天数"}, {"uptime_hours", "运行时长的小时部分"},
            {"uptime_minutes", "运行时长的分钟部分"}, {"uptime_seconds", "运行总秒数"}, {"start_time", "启动时间"},
            {"date", "当前日期"}, {"time", "当前时间"}, {"datetime", "当前日期与时间"},
            {"cpu", "CPU 占用（%）"}, {"cpu_model", "CPU 型号"}, {"memory", "内存占用（%）"}, {"mem_used", "已用内存"},
            {"mem_total", "内存总量"}, {"process_memory", "CatOfficial 占用的内存"},
            {"bot_name", "当前机器人名称"}, {"bot_appid", "当前机器人 AppID"}, {"bot_received", "当前机器人收到的消息数"},
            {"bot_sent", "当前机器人发出的消息数"}, {"bot_count", "官方机器人总数"}, {"bots_online", "在线的官方机器人数"},
            {"onebot_bots", "OneBot 机器人数"}, {"connections", "已启用的 OneBot 连接数"},
            {"received", "全部机器人收到的消息数"}, {"sent", "全部机器人发出的消息数"},
            {"sender", "发送者昵称"}, {"sender_card", "发送者群昵称"}, {"sender_id", "发送者号码（OneBot user_id）"},
            {"sender_openid", "发送者 OpenID"}, {"group", "群名称"}, {"group_id", "群号（OneBot group_id）"},
            {"group_openid", "群 OpenID"}, {"message", "收到的消息内容"},
        };
        return list;
    }

    /// 按当前运行状态（以及触发的消息，可为空）填好变量。
    ReplyVariables variables(const Relay* relay, const event::MessageEvent* e) {
        ReplyVariables v = baseVariables();
        if (relay) {
            v["bot_name"] = relay->displayName();
            v["bot_appid"] = relay->config().appId;
            v["bot_received"] = std::to_string(relay->received());
            v["bot_sent"] = std::to_string(relay->sent());
        }
        if (e) {
            const bool group = e->scene != event::Scene::direct;
            const auto name = store_->name(Kind::user, e->senderId);
            v["sender"] = name.empty() ? e->username : name;
            v["sender_card"] = e->memberNickname.empty() ? v["sender"] : e->memberNickname;
            v["sender_id"] = std::to_string(store_->number(Kind::user, e->senderId));
            v["sender_openid"] = e->senderId;
            v["message"] = event::trim(e->content);
            if (group) {
                const auto peer = e->scene == event::Scene::channel ? "channel:" + e->targetId : e->targetId;
                v["group"] = store_->name(Kind::group, peer);
                v["group_id"] = std::to_string(store_->number(Kind::group, peer));
                v["group_openid"] = e->targetId;
            }
        }
        return v;
    }

    ReplyVariables variablesForLegacy(const LegacyClient* legacy, const json* ev) {
        ReplyVariables v = baseVariables();
        if (legacy) {
            v["bot_name"] = legacy->displayName();
            v["bot_appid"] = "";
            v["bot_received"] = std::to_string(legacy->received());
            v["bot_sent"] = std::to_string(legacy->sent());
        }
        if (ev && ev->is_object()) {
            const bool group = protocol::text(*ev, "message_type") == "group";
            const auto sender = protocol::object(*ev, "sender");
            const auto nick = protocol::text(sender, "nickname");
            const auto card = protocol::text(sender, "card");
            v["sender"] = nick;
            v["sender_card"] = card.empty() ? nick : card;
            if (const auto uid = onebot::number(ev->value("user_id", json()))) v["sender_id"] = std::to_string(*uid);
            v["sender_openid"] = "";
            const auto plain = LegacyClient::plainText(ev->contains("message") ? (*ev)["message"] : json(protocol::text(*ev, "raw_message")));
            v["message"] = event::trim(plain);
            if (group) {
                v["group"] = protocol::text(*ev, "group_name");
                if (const auto gid = onebot::number(ev->value("group_id", json()))) v["group_id"] = std::to_string(*gid);
                v["group_openid"] = "";
            }
        }
        return v;
    }

    uint64_t received() const {
        uint64_t n = 0;
        for (const auto& r : relays()) n += r->received();
        std::lock_guard lock(mu_);
        for (const auto& [id, l] : legacies_) if (l->relayEnabled()) n += l->received();
        return n;
    }
    uint64_t sent() const {
        uint64_t n = 0;
        for (const auto& r : relays()) n += r->sent();
        std::lock_guard lock(mu_);
        for (const auto& [id, l] : legacies_) if (l->relayEnabled()) n += l->sent();
        return n;
    }

private:
    struct Entry {
        std::string connId;
        std::vector<std::string> bots;   // 空 = 全部
        bool reportSelf = false;
        bool asString = false;
        Sink sink;
    };

    void say(LogLevel level, const std::string& message) const { if (log_) log_(level, message); }

    ReplyVariables baseVariables() {
        ReplyVariables v;
        const auto now = std::time(nullptr);
        const auto up = static_cast<int64_t>(now - started_);
        const auto info = sysinfo::HistorySampler::instance().latest();
        auto mb = [](uint64_t n) { return n >= 1024 ? std::to_string(n / 1024) + "." + std::to_string(n % 1024 * 10 / 1024) + " GB" : std::to_string(n) + " MB"; };
        v["version"] = kVersion;
        v["platform"] = info.os;
#if defined(_M_ARM64) || defined(__aarch64__)
        v["arch"] = "arm64";
#elif defined(_M_X64) || defined(__x86_64__)
        v["arch"] = "x64";
#else
        v["arch"] = "x86";
#endif
        v["uptime"] = formatUptime(up);
        v["uptime_days"] = std::to_string(up / 86400);
        v["uptime_hours"] = std::to_string(up % 86400 / 3600);
        v["uptime_minutes"] = std::to_string(up % 3600 / 60);
        v["uptime_seconds"] = std::to_string(up);
        v["start_time"] = formatTime(started_, "%Y-%m-%d %H:%M:%S");
        v["date"] = formatTime(now, "%Y-%m-%d");
        v["time"] = formatTime(now, "%H:%M:%S");
        v["datetime"] = formatTime(now, "%Y-%m-%d %H:%M:%S");
        v["cpu"] = info.cpuLoadPct < 0 ? std::string("—") : std::to_string(static_cast<int>(info.cpuLoadPct + 0.5)) + "%";
        v["cpu_model"] = info.cpuModel;
        v["memory"] = std::to_string(info.memLoadPct) + "%";
        v["mem_used"] = mb(info.memUsedMB);
        v["mem_total"] = mb(info.memTotalMB);
        v["process_memory"] = mb(info.procMemMB);
        const auto active = endpoints();
        const auto cfg = config();
        int online = 0, onebot = 0, conns = 0;
        for (const auto& ep : active) {
            if ((ep.official && ep.official->bot()->online()) || (ep.onebot && ep.onebot->online())) ++online;
        }
        for (const auto& b : cfg.bots) if (b.enabled && !b.official()) ++onebot;
        for (const auto& c : cfg.connections) if (c.enabled) ++conns;
        v["bot_count"] = std::to_string(active.size());
        v["bots_online"] = std::to_string(online);
        v["onebot_bots"] = std::to_string(onebot);
        v["connections"] = std::to_string(conns);
        v["received"] = std::to_string(received());
        v["sent"] = std::to_string(sent());
        return v;
    }

    /// 对比前后两份机器人配置：停掉删除、停用或改过的，启动新增与改过的。
    void applyBots(const std::vector<BotConfig>& before, const std::vector<BotConfig>& after) {
        auto find = [](const std::vector<BotConfig>& list, const std::string& id) -> const BotConfig* {
            for (const auto& b : list) if (b.id == id) return &b;
            return nullptr;
        };
        std::vector<std::shared_ptr<Relay>> stopRelays;
        std::vector<std::shared_ptr<LegacyClient>> stopLegacies;
        std::vector<std::pair<std::shared_ptr<LegacyClient>, const BotConfig*>> updateLegacies;
        std::vector<BotConfig> startList;
        {
            std::lock_guard lock(mu_);
            for (auto it = relays_.begin(); it != relays_.end();) {
                const auto* next = find(after, (*it)->id());
                const auto* prev = find(before, (*it)->id());
                if (!next || !next->enabled || !next->official() || (prev && !prev->sameConnection(*next))) {
                    stopRelays.push_back(*it);
                    it = relays_.erase(it);
                } else {
                    (*it)->update(*next);   // 名称等就地更新，不重连
                    ++it;
                }
            }
            for (auto it = legacies_.begin(); it != legacies_.end();) {
                const auto* next = find(after, it->first);
                const auto* prev = find(before, it->first);
                if (!next || !next->enabled || next->official() || (prev && !prev->sameConnection(*next))) {
                    stopLegacies.push_back(it->second);
                    it = legacies_.erase(it);
                } else {
                    updateLegacies.emplace_back(it->second, next);
                    ++it;
                }
            }
            for (const auto& b : after) {
                if (!b.enabled) continue;
                const bool running = b.official()
                    ? std::any_of(relays_.begin(), relays_.end(), [&](const auto& r) { return r->id() == b.id; })
                    : legacies_.count(b.id) > 0;
                if (!running) startList.push_back(b);
            }
        }
        for (auto& r : stopRelays) {
            webhooks_.unbind(r->config().appId, r->id());
            r->stop();
            say(LogLevel::info, "已停止官方机器人「" + r->displayName() + "」");
        }
        for (auto& l : stopLegacies) l->stop();
        // 关闭透传会立即回应挂起的动作，要在放开锁之后进行。
        for (auto& [client, next] : updateLegacies) client->update(*next);
        std::weak_ptr<Hub> weak = weak_from_this();
        for (const auto& b : startList) {
            if (b.official()) {
                auto relay = std::make_shared<Relay>(b, store_, log_, hooksFor(b));
                relay->init();
                { std::lock_guard lock(mu_); relays_.push_back(relay); }
                if (b.webhook) webhooks_.bind(b.appId, b.id, relay);
                relay->start();
            } else {
                auto client = std::make_shared<LegacyClient>(b, legacyHooksFor(b), log_);
                { std::lock_guard lock(mu_); legacies_[b.id] = client; }
                client->start();
            }
        }
        // 绑定服务的设置与「有没有原 QQ 机器人」都可能变了，换一个新的服务实例。
        const auto cfg = config();
        bool legacy = false;
        for (const auto& b : cfg.bots) if (b.enabled && !b.official()) legacy = true;
        auto service = std::make_shared<BindService>(cfg.bind, store_, mailer_, log_);
        service->setLegacyAvailable(legacy);
        service->setMasterCheck([weak](const std::string& botId, const std::string& openId) {
            auto self = weak.lock();
            return self && self->config().isMaster(botId, openId);
        });
        { std::lock_guard lock(mu_); bind_ = service; }
    }

    Relay::Hooks hooksFor(const BotConfig& b) {
        std::weak_ptr<Hub> weak = weak_from_this();
        Relay::Hooks hooks;
        const auto id = b.id;
        hooks.emit = [weak, id](const json& event) { if (auto self = weak.lock()) self->emit(id, event); };
        hooks.intercept = [weak](Relay& relay, const event::MessageEvent& e) {
            auto self = weak.lock(); if (!self) return false;
            std::weak_ptr<Relay> r = relay.weak_from_this();
            if (self->bind()->onOfficial(relay.id(), e, [r, e](const std::string& text) { if (auto relay = r.lock()) relay->replyText(e, text); }))
                return true;
            return self->customReply(relay, e);
        };
        hooks.images = [](const std::vector<std::string>& urls) { ImageCache::get().enqueue(urls); };
        hooks.restart = [weak]() -> bool {
            auto self = weak.lock();
            if (!self) return false;
            std::function<bool()> fn;
            { std::lock_guard lock(self->mu_); fn = self->onRestart_; }
            return fn ? fn() : false;
        };
        hooks.exit = [weak]() -> bool {
            auto self = weak.lock();
            if (!self) return false;
            std::function<bool()> fn;
            { std::lock_guard lock(self->mu_); fn = self->onExit_; }
            return fn ? fn() : false;
        };
        return hooks;
    }

    LegacyClient::Hooks legacyHooksFor(const BotConfig& b) {
        std::weak_ptr<Hub> weak = weak_from_this();
        LegacyClient::Hooks hooks;
        const auto id = b.id;
        hooks.onBindMessage = [weak](const LegacyMessage& m) {
            if (auto self = weak.lock()) self->bind()->onLegacy(m);
        };
        hooks.onEvent = [weak, id](const json& event) {
            if (auto self = weak.lock()) self->emit(id, event);
        };
        hooks.intercept = [weak](LegacyClient& client, const json& event) {
            auto self = weak.lock();
            return self && self->customReply(client, event);
        };
        return hooks;
    }

    /// 透传 OneBot 机器人的自定义回复；命中且 pass_through == false 时返回 true（不再转发下游）。
    bool customReply(LegacyClient& client, const json& event) {
        auto service = replies();
        if (!service || !event.is_object()) return false;
        const bool group = protocol::text(event, "message_type") == "group";
        const auto groupId = onebot::number(event.value("group_id", json())).value_or(0);
        const auto userId = onebot::number(event.value("user_id", json())).value_or(0);
        if ((group && groupId == 0) || (!group && userId == 0)) return false;

        ReplyInput in;
        in.botId = client.id();
        in.group = group;
        in.conversation = group ? ("g:" + std::to_string(groupId)) : ("u:" + std::to_string(userId));
        in.text = event::trim(LegacyClient::plainText(event.contains("message") ? event["message"] : json(protocol::text(event, "raw_message"))));
        auto match = service->match(in);
        if (!match) return false;
        const auto text = service->render(match->result, variablesForLegacy(&client, &event), match->captures);
        if (text.empty()) return !match->rule.passThrough;
        json segments = json::array();
        if (match->rule.format == "markdown") segments.push_back(json{{"type", "markdown"}, {"data", {{"content", text}}}});
        else segments.push_back(onebot::text(text));
        say(LogLevel::info, "自定义回复「" + (match->rule.name.empty() ? match->rule.id : match->rule.name) + "」命中（OneBot 透传）");
        auto log = log_;
        json params = group
            ? json{{"group_id", groupId}, {"message", std::move(segments)}}
            : json{{"user_id", userId}, {"message", std::move(segments)}};
        client.handle(group ? "send_group_msg" : "send_private_msg", params, [log](json r) {
            if (r.value("status", std::string()) != "ok" && log)
                log(LogLevel::warn, "自定义回复发送失败（OneBot 透传）：" + r.value("message", std::string()));
        });
        return !match->rule.passThrough;
    }

    /// 自定义回复；命中且不需要再转给 OneBot 应用时返回 true。
    bool customReply(Relay& relay, const event::MessageEvent& e) {
        auto service = replies();
        if (!service) return false;
        ReplyInput in;
        in.botId = relay.id();
        in.group = e.scene != event::Scene::direct;
        in.conversation = in.group ? e.targetId : e.senderId;
        in.text = event::trim(e.content);
        auto match = service->match(in);
        if (!match) return false;
        const auto text = service->render(match->result, variables(&relay, &e), match->captures);
        if (text.empty()) return !match->rule.passThrough;
        json segments = json::array();
        if (match->rule.format == "markdown") segments.push_back(json{{"type", "markdown"}, {"data", {{"content", text}}}});
        else segments.push_back(onebot::text(text));
        say(LogLevel::info, "自定义回复「" + (match->rule.name.empty() ? match->rule.id : match->rule.name) + "」命中");
        auto log = log_;
        relay.replySegments(e, segments, [log](json r) {
            if (r.value("status", std::string()) != "ok" && log) log(LogLevel::warn, "自定义回复发送失败：" + r.value("message", std::string()));
        });
        return !match->rule.passThrough;
    }

    // ── 运行异常通知 ────────────────────────────────────────
    // 错误级别的日志先攒起来，最多每 10 分钟汇总一次：发到通知邮箱，并私聊主人。

    void reportError(const std::string& message) {
        std::lock_guard lock(errMu_);
        if (pendingErrors_.size() < 50) pendingErrors_.push_back(message);
        if (flushScheduled_) return;
        flushScheduled_ = true;
        const auto now = std::time(nullptr);
        const double delay = std::max<double>(60.0, static_cast<double>(lastFlush_ + 600 - now));
        std::weak_ptr<Hub> weak = weak_from_this();
        drogon::app().getLoop()->runAfter(delay, [weak] { if (auto self = weak.lock()) self->flushErrors(); });
    }

    void flushErrors() {
        std::vector<std::string> errors;
        {
            std::lock_guard lock(errMu_);
            errors.swap(pendingErrors_);
            flushScheduled_ = false;
            lastFlush_ = std::time(nullptr);
        }
        if (errors.empty()) return;
        const auto cfg = config();
        std::string body = "CatOfficial 最近出现了 " + std::to_string(errors.size()) + " 条错误：\n\n";
        for (const auto& e : errors) body += "· " + e + "\n";
        body += "\n详情可在管理面板的「运行日志」中查看。";
        if (cfg.smtp.notifyErrors) mailer_->notifyAll("CatOfficial 运行异常", body);
        if (!cfg.notifyMasters) return;
        std::string brief = "CatOfficial 运行异常（" + std::to_string(errors.size()) + " 条）：";
        for (std::size_t i = 0; i < errors.size() && i < 3; ++i) brief += "\n· " + errors[i];
        if (errors.size() > 3) brief += "\n……详见管理面板的运行日志";
        const auto running = relays();
        for (const auto& m : cfg.masters)
            for (const auto& r : running)
                if (r->id() == m.botId && r->bot()->online()) r->sendPrivateText(m.openId, brief);
    }

    void dispatch(const std::string* connId, const std::string& botId, const json& event) {
        const bool selfMessage = event.value("post_type", std::string()) == "message_sent";
        std::vector<std::pair<Sink, bool>> targets;
        {
            std::lock_guard lock(sinkMu_);
            for (auto& [id, entry] : sinks_) {
                if (connId && entry.connId != *connId) continue;
                if (!entry.bots.empty() && std::find(entry.bots.begin(), entry.bots.end(), botId) == entry.bots.end()) continue;
                if (selfMessage && !entry.reportSelf) continue;
                targets.emplace_back(entry.sink, entry.asString);
            }
        }
        for (auto& [sink, asString] : targets) {
            try { sink(formatted(event, asString)); } catch (const std::exception& e) { say(LogLevel::warn, std::string("推送事件失败：") + e.what()); }
        }
    }

    std::mutex errMu_;
    std::vector<std::string> pendingErrors_;
    bool flushScheduled_ = false;
    std::time_t lastFlush_ = 0;
    mutable std::mutex mu_;
    std::time_t started_ = std::time(nullptr);
    std::shared_ptr<ReplyService> replies_;
    std::function<bool()> onRestart_;
    std::function<bool()> onExit_;
    Config config_;
    std::shared_ptr<Store> store_;
    Logger log_;
    std::shared_ptr<Mailer> mailer_;
    std::shared_ptr<BindService> bind_;
    std::vector<std::shared_ptr<Relay>> relays_;
    std::map<std::string, std::shared_ptr<LegacyClient>> legacies_;
    webhook::Registry<Relay> webhooks_;
    std::mutex sinkMu_;
    std::map<int, Entry> sinks_;
    int nextSink_ = 0;
};

}  // namespace catofficial::app
