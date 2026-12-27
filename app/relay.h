#pragma once

// 一个官方机器人的中继：官方事件 → OneBot 事件，OneBot 动作 → 官方接口。
// 官方能力以外的动作照 OneBot 惯例返回 retcode 1404，不去模拟官方做不到的事。
// 事件经 Hooks::emit 交给 Hub，由 Hub 分发到服务这个机器人的连接。

#include "config.h"
#include "imagecache.h"
#include "onebot.h"
#include "paths.h"
#include "store.h"
#include "stream.h"
#include "catofficial_version.h"

#include <catofficial/bot.h>
#include <catofficial/group_state.h>

#include <drogon/drogon.h>
#include <drogon/utils/Utilities.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace catofficial::app {

inline constexpr const char* kVersion = CATOFFICIAL_VERSION_STRING;

class Relay : public std::enable_shared_from_this<Relay> {
public:
    using json = nlohmann::json;
    using Done = std::function<void(json response)>;
    using StreamSink = std::function<void(const json& packet)>;
    using Scene = event::Scene;

    struct Hooks {
        std::function<void(const json& event)> emit;
        /// 返回 true 表示消息已被处理（如 .bind 指令），不再推给 OneBot 应用。
        std::function<bool(Relay& relay, const event::MessageEvent& e)> intercept;
        std::function<void(bool online, const std::string& reason)> state;
        /// 收发消息里的图片地址（图片缓存用）。
        std::function<void(const std::vector<std::string>& urls)> images;
        /// 可选进程生命周期钩子（set_restart / bot_exit）；未挂接时诚实失败，绝不终止测试进程。
        std::function<bool()> restart;
        std::function<bool()> exit;
    };

    Relay(BotConfig config, std::shared_ptr<Store> store, Logger log, Hooks hooks = {})
        : config_(std::move(config)), store_(std::move(store)), log_(std::move(log)), hooks_(std::move(hooks)),
          stream_(config_.id, store_) {}

    /// 建立 Bot（需在 drogon 事件循环启动后调用 start）。
    void init() {
        std::weak_ptr<Relay> weak = weak_from_this();
        Bot::Options options;
        options.appId = config_.appId;
        options.appSecret = config_.appSecret;
        options.webhook = config_.webhook;
        options.subscribeGroupMemberEvents = config_.subscribeGroupMemberEvents;
        Bot::Handlers handlers;
        handlers.message = [weak](const event::MessageEvent& e) { if (auto self = weak.lock()) self->onMessage(e); };
        handlers.notice = [weak](const event::Notice& n) { if (auto self = weak.lock()) self->onNotice(n); };
        handlers.online = [weak] {
            auto self = weak.lock(); if (!self) return;
            self->say(LogLevel::info, "已上线：" + self->bot_->username() + "（self_id=" + std::to_string(self->selfId()) + "）");
            if (self->hooks_.state) self->hooks_.state(true, {});
        };
        handlers.offline = [weak](const std::string& reason) {
            auto self = weak.lock(); if (!self) return;
            { std::lock_guard lock(self->errorMu_); self->lastError_ = reason; }
            self->say(LogLevel::warn, "离线：" + reason);
            if (self->hooks_.state) self->hooks_.state(false, reason);
        };
        handlers.log = [weak](LogLevel level, const std::string& message) { if (auto self = weak.lock()) self->say(level, message); };
        bot_ = Bot::create(std::move(options), std::move(handlers));
    }

    bool configured() const { return !config_.appId.empty() && !config_.appSecret.empty(); }
    void start() {
        if (!configured()) { say(LogLevel::warn, "尚未填写 AppID 与 AppSecret，请在管理面板或配置文件中填写后重启"); return; }
        bot_->start();
    }
    void stop() { bot_->stop(); }
    std::shared_ptr<Bot> bot() const { return bot_; }
    std::shared_ptr<Store> store() const { return store_; }
    const BotConfig& config() const { return config_; }
    const std::string& id() const { return config_.id; }
    stream::StreamManager& streamManager() { return stream_; }

    /// 不需要重连的设置（名称、自动回应互动、Markdown 图片强校验）就地更新。
    void update(const BotConfig& next) {
        std::lock_guard lock(nameMu_);
        name_ = next.name;
        autoAck_ = next.autoAckInteractions;
        verifyImages_ = next.forceVerifyImageResource;
    }
    /// 显示名：用户起的名字；没起时用机器人昵称；再没有用 AppID。
    std::string displayName() const {
        { std::lock_guard lock(nameMu_); if (!name_.empty()) return name_; }
        const auto nick = bot_ ? bot_->username() : std::string();
        return nick.empty() ? config_.appId : nick;
    }
    uint64_t received() const { return received_.load(); }
    uint64_t sent() const { return sent_.load(); }

    /// 管理面板用的运行状态。
    json overview() {
        std::string error;
        { std::lock_guard lock(errorMu_); error = lastError_; }
        return json{{"configured", configured()}, {"online", bot_->online()}, {"self_id", selfId()}, {"nickname", bot_->username()}, {"display_name", displayName()},
                    {"avatar", bot_->avatar()}, {"app_id", config_.appId}, {"mode", config_.webhook ? "webhook" : "websocket"},
                    {"received", received_.load()}, {"sent", sent_.load()}, {"error", bot_->online() ? std::string() : error}};
    }

    /// 主动私聊（运行异常通知主人用）。
    void sendPrivateText(const std::string& openId, const std::string& text) {
        bot_->sendText(Bot::Target{Scene::direct, openId}, text, std::string(), [weak = weak_from_this()](json r) {
            auto self = weak.lock();
            if (self && !r.value("ok", false)) self->say(LogLevel::warn, "通知主人失败：" + r.value("message", std::string()));
        });
    }

    /// 管理面板「在线聊天」发消息：peerOpenId 是会话（用户 OpenID、group_openid 或 channel:…）。
    void sendToPeer(Scene scene, const std::string& peerOpenId, const json& segments, Done done) {
        Peer p{scene, scene == Scene::channel && peerOpenId.rfind("channel:", 0) == 0 ? peerOpenId.substr(8) : peerOpenId};
        deliver(p, segments, std::string(), std::move(done), scene == Scene::direct ? "私聊 " + nickname(peerOpenId) : "群 " + store_->name(Kind::group, peerOpenId));
    }

    /// 被动回复一条收到的消息，消息段可含 markdown（自定义回复用）。
    void replySegments(const event::MessageEvent& e, const json& segments, Done done) {
        Peer p{e.scene, e.targetId};
        deliver(p, segments, e.id == e.eventId ? std::string() : e.id, std::move(done), e.scene == Scene::direct ? "私聊 " + nickname(e.senderId) : "群 " + e.targetId);
    }

    /// 取群资料（官方「获取群信息」：group_name、group_member_num、group_finger_memo），记进库里。
    /// force 为 false 时每个群 6 小时最多一次。done 可为空。
    void refreshGroupInfo(const std::string& groupOpenId, bool force = false, std::function<void(json)> done = {}) {
        if (groupOpenId.empty() || groupOpenId.rfind("channel:", 0) == 0) { if (done) done(json()); return; }
        {
            std::lock_guard lock(infoMu_);
            auto& at = infoFetched_[groupOpenId];
            const auto now = std::time(nullptr);
            if (!force && now - at < 6 * 3600) { if (done) done(json()); return; }
            at = now;
        }
        auto store = store_;
        bot_->call(drogon::Get, "/v2/groups/" + groupOpenId + "/info", json::object(), [store, groupOpenId, done](json r) {
            if (r.value("ok", false)) {
                const auto data = r.value("data", json::object());
                store->rememberName(Kind::group, groupOpenId, protocol::text(data, "group_name"));
                Store::GroupInfo g;
                g.memberCount = data.contains("group_member_num") && data["group_member_num"].is_number_integer() ? data["group_member_num"].get<int64_t>() : 0;
                g.memo = protocol::text(data, "group_finger_memo");
                g.owner = protocol::text(data, "owner_openid");   // 官方 2026-12-11 起提供
                g.updated = std::time(nullptr);
                store->rememberGroupInfo(groupOpenId, g);
            }
            if (done) done(r);
        });
    }

    /// 取机器人在群里的状态（官方「获取机器人群内状态」：member_role、admin_permissions…），与之后
    /// 收到的状态事件合并后记进库里。done 收到的 data 是合并后的快照，可为空。
    void refreshBotState(const std::string& groupOpenId, std::function<void(json)> done = {}) {
        if (groupOpenId.empty() || groupOpenId.rfind("channel:", 0) == 0) { if (done) done(json()); return; }
        uint64_t started = 0;
        { std::lock_guard lock(stateMu_); started = groupState(groupOpenId).revision; }
        auto weak = weak_from_this();
        bot_->call(drogon::Get, "/v2/groups/" + groupOpenId + "/bot_state", json::object(), [weak, groupOpenId, started, done](json r) {
            auto self = weak.lock();
            if (self && r.value("ok", false)) {
                std::lock_guard lock(self->stateMu_);
                auto& state = self->groupState(groupOpenId);
                state.merge(r.value("data", json::object()), started);
                r["data"] = state.snapshot;
                self->saveGroupState(groupOpenId, state);
            }
            if (done) done(r);
        });
    }

    /// 被动回复一条收到的消息（.bind 等内部指令用）。
    void replyText(const event::MessageEvent& e, const std::string& text) {
        const auto scene = e.scene;
        Bot::Target target{scene, e.targetId};
        bot_->sendText(target, text, e.id == e.eventId ? std::string() : e.id, [weak = weak_from_this()](json r) {
            auto self = weak.lock();
            if (self && !r.value("ok", false)) self->say(LogLevel::warn, "回复失败：" + r.value("message", std::string()));
        });
    }
    std::string displayName(Kind kind, const std::string& openId) { return store_->name(kind, openId); }

    /// OneBot self_id：机器人的真实 QQ 号；平台没给时分配一个固定号码。
    int64_t selfId() {
        const auto uin = bot_->robotUin();
        if (!uin.empty() && uin.find_first_not_of("0123456789") == std::string::npos && uin.size() <= 18) return std::stoll(uin);
        const auto id = bot_->selfId();
        return id.empty() ? 0 : store_->number(Kind::user, "bot:" + id);
    }

    json lifecycle(const std::string& subType) {
        return json{{"time", std::time(nullptr)}, {"self_id", selfId()}, {"post_type", "meta_event"},
                    {"meta_event_type", "lifecycle"}, {"sub_type", subType}};
    }
    json heartbeat(int interval) {
        return json{{"time", std::time(nullptr)}, {"self_id", selfId()}, {"post_type", "meta_event"},
                    {"meta_event_type", "heartbeat"}, {"status", status()}, {"interval", interval}};
    }
    void emit(const json& event) { if (hooks_.emit) hooks_.emit(event); }

    /// 头像地址。官方只按 AppID + OpenID 提供用户头像。
    std::string userAvatar(int64_t number, int size = 640) {
        const auto openId = store_->openId(Kind::user, number);
        if (openId.empty() || openId.rfind("bot:", 0) == 0) return {};
        if (auto given = store_->avatar(openId); !given.empty()) return given;
        return "https://q.qlogo.cn/qqapp/" + config_.appId + "/" + openId + "/" + std::to_string(size);
    }

    // ── NapCat OB11Response 1:1 响应构造 ──────────────────────

    static json ok(json data = nullptr, json echo = nullptr, bool useStream = false) {
        return json{
            {"status", "ok"},
            {"retcode", 0},
            {"data", std::move(data)},
            {"message", ""},
            {"wording", ""},
            {"echo", std::move(echo)},
            {"stream", useStream ? "stream-action" : "normal-action"}
        };
    }

    /// 对应 NapCat 中返回 void / undefined 的动作：序列化后不包含 data 键。
    static json okVoid(json echo = nullptr, bool useStream = false) {
        return json{
            {"status", "ok"},
            {"retcode", 0},
            {"message", ""},
            {"wording", ""},
            {"echo", std::move(echo)},
            {"stream", useStream ? "stream-action" : "normal-action"}
        };
    }

    static json failed(int retcode, const std::string& message, json echo = nullptr, bool useStream = false) {
        json data = useStream ? json{{"type", "error"}, {"data_type", "error"}} : json(nullptr);
        return json{
            {"status", "failed"},
            {"retcode", retcode},
            {"data", std::move(data)},
            {"message", message},
            {"wording", message},
            {"echo", std::move(echo)},
            {"stream", useStream ? "stream-action" : "normal-action"}
        };
    }

    /// 至多剥离一个尾部 `_async` 或 `_rate_limited` 后缀（拒绝复合后缀 `_async_rate_limited`）。
    static std::string stripActionSuffix(const std::string& rawAction) {
        for (const char* suffix : {"_async", "_rate_limited"}) {
            const std::string_view s(suffix);
            if (rawAction.size() > s.size() && rawAction.compare(rawAction.size() - s.size(), s.size(), s) == 0) {
                return rawAction.substr(0, rawAction.size() - s.size());
            }
        }
        return rawAction;
    }

    static bool isStreamAction(const std::string& rawAction) {
        const auto action = stripActionSuffix(rawAction);
        return action == "upload_file_stream"
            || action == "download_file_stream"
            || action == "download_file_image_stream"
            || action == "download_file_record_stream"
            || action == "test_download_stream";
    }

    /// 会下载或读写整个文件的动作，不能在事件循环里执行。
    static bool isFileAction(const std::string& rawAction) {
        static const std::set<std::string> kActions{"get_file", "get_image", "get_record", "download_file",
            "download_file_stream", "download_file_image_stream", "download_file_record_stream"};
        return kActions.count(stripActionSuffix(rawAction)) > 0;
    }

    /// 执行一个 OneBot 动作。done 收到完整的 NapCat 响应包（传输层可按 HTTP / WS 映射 echo 与 retcode）。
    void handle(const std::string& rawAction, const json& rawParams, Done done, StreamSink streamSink = {}) {
        const json params = rawParams.is_object() ? rawParams : json::object();
        const std::string action = stripActionSuffix(rawAction);
        try {
            // 消息发送
            if (action == "send_private_msg") return sendMsgRouted(SendMode::Private, params, std::move(done));
            if (action == "send_group_msg") return sendMsgRouted(SendMode::Group, params, std::move(done));
            if (action == "send_msg") return sendMsgRouted(SendMode::Normal, params, std::move(done));
            if (action == "delete_msg") return deleteMessage(params, std::move(done));
            if (action == "get_msg") return getMessage(params, std::move(done));
            if (action == "get_group_msg_history") return done(groupMsgHistory(params));
            if (action == "get_friend_msg_history") return done(friendMsgHistory(params));
            if (action == "get_recent_contact") return done(recentContact(params));
            if (action == "set_msg_emoji_like") return setMsgEmojiLike(params, std::move(done));
            if (action == "set_input_status") return setInputStatus(params, std::move(done));
            if (action == ".handle_quick_operation") return handleQuickOperationAction(params, std::move(done));

            // 账号 / 好友 / 群组
            if (action == "get_login_info") return done(ok({{"user_id", selfId()}, {"nickname", bot_->username()}}));
            if (action == "get_stranger_info") return strangerInfo(params, std::move(done));
            if (action == "get_friend_list") return done(friendList());
            if (action == "get_friends_with_category") return done(friendsWithCategory());
            if (action == "get_group_info") return groupInfo(params, std::move(done));
            if (action == "get_group_list") return done(groupList(params));
            if (action == "get_group_detail_info") return groupDetailInfo(params, std::move(done));
            if (action == "get_group_info_ex") return groupInfoEx(params, std::move(done));
            if (action == "get_group_member_info") return memberInfo(params, std::move(done));
            if (action == "get_group_member_list") return memberList(params, std::move(done));
            if (action == "get_group_shut_list") return groupShutList(params, std::move(done));
            if (action == "get_group_system_msg") return groupSystemMsg(params, std::move(done));
            if (action == "_get_group_notice") return getGroupNotice(params, std::move(done));
            if (action == "set_group_kick") return groupKick(params, std::move(done));
            if (action == "set_group_kick_members") return groupKickMembers(params, std::move(done));
            if (action == "set_group_ban") return groupBan(params, std::move(done));
            if (action == "set_group_add_request") return groupRequest(params, std::move(done));

            // 文件 / 媒体
            if (action == "upload_group_file") return uploadFileAction(Kind::group, params, std::move(done));
            if (action == "upload_private_file") return uploadFileAction(Kind::user, params, std::move(done));
            if (action == "get_file" || action == "get_image") return done(getFileAction(params, false));
            if (action == "get_record") return done(getFileAction(params, true));
            if (action == "download_file") return done(downloadFileAction(params));

            // 流式接口（NapCat 全部 6 个动作）
            if (action == "upload_file_stream") return done(wrapStreamResult(stream_.uploadFileStream(params)));
            if (action == "download_file_stream") return done(wrapStreamResult(stream_.downloadFileStream(params, streamSink, false, false)));
            if (action == "download_file_image_stream") return done(wrapStreamResult(stream_.downloadFileStream(params, streamSink, true, false)));
            if (action == "download_file_record_stream") return done(wrapStreamResult(stream_.downloadFileStream(params, streamSink, false, true)));
            if (action == "test_download_stream") return done(wrapStreamResult(stream_.testDownloadStream(params, streamSink)));
            if (action == "clean_stream_temp_file") { stream_.cleanTemp(); return done(okVoid()); }

            // 系统 / 兼容
            if (action == "get_status") return done(ok(status()));
            if (action == "get_version_info")
                return done(ok({{"app_name", "CatOfficial"}, {"app_version", kVersion}, {"protocol_version", "v11"}}));
            if (action == "can_send_image" || action == "can_send_record") return done(ok({{"yes", true}}));
            if (action == "clean_cache") { ImageCache::get().prune(); stream_.cleanTemp(); return done(okVoid()); }
            if (action == "get_online_clients") return done(ok(json::array()));
            if (action == "get_robot_uin_range") return done(ok(robotUinRanges()));
            if (action == "get_guild_list") return getGuildList(std::move(done));
            if (action == "get_guild_service_profile") return done(okVoid());
            if (action == "test_auto_register_01" || action == "test_auto_register_02") return done(ok("AutoRegister Router Test"));
            if (action == "_get_model_show")
                return done(ok(json::array({json{{"variants", {{"model_show", "napcat"}, {"need_pay", false}}}}})));
            if (action == "_set_model_show") return done(okVoid());
            if (action == "set_restart") return handleRestart(std::move(done));
            if (action == "bot_exit") return handleExit(std::move(done));

            // CatOfficial 扩展
            if (action == "set_identity_binding") return done(bindIdentity(params));
            if (action == "get_official_id") return done(officialId(params));
            if (action == "call_official_api") return callOfficial(params, std::move(done));

            done(failed(1404, "QQ 官方机器人不支持此动作：" + rawAction));
        } catch (const std::exception& e) {
            done(failed(1400, std::string("参数无效：") + e.what()));
        }
    }

    /// HTTP POST 上报与 `.handle_quick_operation` 的快速操作（与 NapCat `api/quick-action.ts` 1:1 对齐）。
    void quickOperation(const json& event, const json& op) {
        if (!op.is_object() || !event.is_object()) return;
        const auto postType = event.value("post_type", std::string());
        if (postType == "message" && op.contains("reply") && !op["reply"].is_null()) {
            const bool group = event.value("message_type", std::string()) == "group";
            bool okBool = true;
            const bool autoEscape = parseBoolParam(op, "auto_escape", false, okBool);
            json message = onebot::normalize(op["reply"], autoEscape);
            if (message.empty()) return;
            json segments = json::array();
            if (group) {
                segments.push_back(json{{"type", "reply"}, {"data", {{"id", std::to_string(event.value("message_id", int64_t(0)))}}}});
                bool atOk = true;
                if (parseBoolParam(op, "at_sender", false, atOk)) {
                    segments.push_back(json{{"type", "at"}, {"data", {{"qq", std::to_string(event.value("user_id", int64_t(0)))}}}});
                }
            }
            for (auto& seg : message) segments.push_back(seg);
            json params{{"message", segments}};
            sendTo(group ? Kind::group : Kind::user, event.value(group ? "group_id" : "user_id", json()), params, [this](json r) {
                if (r.value("status", std::string()) != "ok") say(LogLevel::warn, "快速回复失败：" + r.value("message", std::string()));
            });
            return;
        }
        if (postType == "request" && event.value("request_type", std::string()) == "group") {
            if (!op.contains("approve") || op["approve"].is_null()) return;
            json reqParams{{"flag", event.value("flag", std::string())}, {"approve", op["approve"]}};
            if (op.contains("reason") && !op["reason"].is_null()) reqParams["reason"] = op["reason"];
            groupRequest(reqParams, [this](json r) {
                if (r.value("status", std::string()) != "ok") say(LogLevel::warn, "快速审批失败：" + r.value("message", std::string()));
            });
        }
    }

    webhook::Reply acceptWebhook(const std::string& timestamp, const std::string& signature, const std::string& raw) {
        return bot_->acceptWebhook(timestamp, signature, raw);
    }

private:
    struct Peer { Scene scene = Scene::none; std::string id; };
    enum class SendMode { Normal, Private, Group };

    void say(LogLevel level, const std::string& message) const { if (log_) log_(level, "官方机器人「" + displayName() + "」：" + message); }

    json status() const { return json{{"online", bot_->online()}, {"good", bot_->online()}, {"stat", json::object()}}; }

    static bool parseBoolParam(const json& params, const char* key, bool defaultVal, bool& valid) {
        valid = true;
        if (!params.contains(key) || params[key].is_null()) return defaultVal;
        const auto& v = params[key];
        if (v.is_boolean()) return v.get<bool>();
        if (v.is_string()) {
            const auto& s = v.get_ref<const std::string&>();
            if (s == "true" || s == "1") return true;
            if (s == "false" || s == "0") return false;
        }
        valid = false;
        return defaultVal;
    }

    static std::optional<int64_t> parseSignedInt(const json& v) {
        if (v.is_number_integer()) return v.get<int64_t>();
        if (v.is_number_unsigned()) {
            const auto u = v.get<uint64_t>();
            if (u > static_cast<uint64_t>((std::numeric_limits<int64_t>::max)())) return std::nullopt;
            return static_cast<int64_t>(u);
        }
        if (v.is_string()) {
            const auto& s = v.get_ref<const std::string&>();
            if (s.empty() || s.size() > 20) return std::nullopt;
            std::size_t idx = 0;
            try {
                const auto n = std::stoll(s, &idx, 10);
                if (idx == s.size()) return n;
            } catch (...) {}
        }
        return std::nullopt;
    }

    static json wrapStreamResult(const stream::StreamActionResult& r) {
        if (r.ok) return ok(r.data, nullptr, true);
        return failed(r.retcode ? r.retcode : 1200, r.error, nullptr, true);
    }

    static json robotUinRanges() {
        return json::array({
            json{{"minUin", "2854196301"}, {"maxUin", "2854216399"}},
            json{{"minUin", "3889000000"}, {"maxUin", "3889999999"}},
            json{{"minUin", "4010000000"}, {"maxUin", "4019999999"}}
        });
    }

    // ── 消息对象构造（统一 onMessage / recordSent / get_msg / 历史 / 最近会话）──

    json buildMessageJson(const Store::Message& m, bool includeEmojiLikes = false) {
        const bool group = m.scene != static_cast<int>(Scene::direct);
        const auto self = selfId();
        const auto senderId = m.self ? self : (m.sender.empty() ? int64_t(0) : store_->number(Kind::user, m.sender));
        const auto senderNick = m.self ? bot_->username() : nickname(m.sender);
        std::string card;
        std::string role;
        if (group && !m.self && !m.sender.empty()) {
            if (auto mem = store_->member(m.peer, m.sender)) {
                card = mem->card;
                role = mem->role;
            }
        }
        json sender{
            {"user_id", senderId},
            {"nickname", senderNick},
            {"card", card},
            {"sex", "unknown"},
            {"age", 0}
        };
        if (group) {
            sender["role"] = role.empty() ? std::string("member") : role;
            sender["title"] = "";
        }
        if (senderId > 0) {
            const auto avatar = userAvatar(senderId);
            if (!avatar.empty()) sender["avatar"] = avatar;
        }
        json msg{
            {"time", m.time},
            {"self_id", self},
            {"post_type", m.self ? "message_sent" : "message"},
            {"message_id", m.id},
            {"message_seq", m.id},
            {"real_id", m.id},
            {"real_seq", m.officialId},
            {"user_id", senderId},
            {"message", m.message},
            {"message_format", "array"},
            {"raw_message", event::trim(onebot::toCq(m.message))},
            {"font", 14},
            {"sender", std::move(sender)}
        };
        if (m.self) msg["message_sent_type"] = "self";
        if (group) {
            const auto groupId = store_->number(Kind::group, m.peer);
            msg["message_type"] = "group";
            msg["sub_type"] = "normal";
            msg["group_id"] = groupId;
            msg["group_name"] = store_->name(Kind::group, m.peer);
            msg["anonymous"] = nullptr;
            if (m.self) msg["target_id"] = groupId;
        } else {
            const auto peerUid = store_->number(Kind::user, m.peer);
            msg["message_type"] = "private";
            msg["sub_type"] = "friend";
            msg["target_id"] = peerUid;
        }
        if (includeEmojiLikes) msg["emoji_likes_list"] = json::array();
        return msg;
    }

    // ── 收到的事件 ──────────────────────────────────────────

    onebot::Resolver resolver() {
        onebot::Resolver r;
        r.user = [this](const std::string& openId) { return store_->number(Kind::user, openId); };
        r.quoted = [this](const event::MessageEvent& e) -> std::optional<int64_t> {
            if (auto m = store_->messageByRefIdxForBot(config_.id, e.quotedIndex)) return m->id;
            if (auto m = store_->messageByOfficialIdForBot(config_.id, e.quotedMessageId)) return m->id;
            if (e.quotedIndex.empty() || !e.quoted.is_object() || e.quoted.empty()) return std::nullopt;
            const std::string peer = e.scene == Scene::channel ? "channel:" + e.targetId : e.targetId;
            // 同一条消息在不同时刻给出的引用索引并不相同（发送响应的 ref_idx 与之后被引用时的
            // ref_msg_idx 只有后半段一致），所以对不上时按内容在同一会话最近的消息里找。
            const auto quotedText = protocol::text(e.quoted, "content");
            if (!quotedText.empty()) {
                for (const auto& m : store_->recentMessagesForBot(config_.id, peer, 200)) {
                    if (m.officialId == e.id || onebot::plainText(m.message) != quotedText) continue;
                    store_->setRefIdx(m.id, e.quotedIndex);
                    return m.id;
                }
            }
            // 没见过的消息（CatOfficial 启动前的、或已清理的）：用事件带来的内容补一条索引，
            // 让 reply 段与 get_msg 照样能用。发送者未知。
            Store::Message m;
            m.refIdx = e.quotedIndex;
            m.scene = static_cast<int>(e.scene);
            m.peer = peer;
            m.bot = config_.id;
            m.time = e.time;
            m.message = json::array();
            if (!quotedText.empty()) m.message.push_back(onebot::text(quotedText));
            if (e.quoted.contains("attachments") && e.quoted["attachments"].is_array())
                for (const auto& a : e.quoted["attachments"]) { auto seg = onebot::attachmentSegment(a); if (!seg.is_null()) m.message.push_back(seg); }
            return store_->rememberMessage(m);
        };
        return r;
    }

    void onMessage(const event::MessageEvent& e) {
        ++received_;
        say(LogLevel::debug, "官方原始消息 " + e.type + "：" + e.data.dump());
        const bool channel = e.scene == Scene::channel;
        const bool group = e.scene == Scene::group || channel;
        const std::string peerOpenId = channel ? "channel:" + e.targetId : e.targetId;
        const auto userId = store_->number(Kind::user, e.senderId);
        store_->rememberName(Kind::user, e.senderId, e.username);
        store_->rememberAvatar(e.senderId, e.avatar);
        if (group) {
            store_->rememberMember(peerOpenId, e.senderId, e.role, e.memberNickname);
            if (!e.groupName.empty()) store_->rememberName(Kind::group, peerOpenId, e.groupName);
            if (!channel) refreshGroupInfo(peerOpenId);
        } else {
            store_->markDirect(e.senderId);
        }
        // 被 @ 的其他成员也记下名字，get_group_member_info 用得上。
        for (const auto& m : e.mentions) if (!m.self && !m.id.empty()) {
            store_->rememberName(Kind::user, m.id, protocol::text(m.raw, "username"));
            if (group) store_->rememberMember(peerOpenId, m.id, "");
        }
        const auto self = selfId();
        if (e.nudge) {
            const auto recipient = e.nudge->toSelf ? self : store_->number(Kind::user, e.nudge->recipientId);
            json poke{{"time", e.time}, {"self_id", self}, {"post_type", "notice"},
                      {"notice_type", "notify"}, {"sub_type", "poke"}, {"user_id", userId},
                      {"target_id", recipient}, {"action", e.nudge->action}, {"raw_info", json::array()}};
            if (group) poke["group_id"] = store_->number(Kind::group, peerOpenId);
            else poke["sender_id"] = userId;
            emit(poke);
            return;
        }
        auto segments = onebot::incomingSegments(e, self, resolver());
        Store::Message record;
        record.officialId = e.id;
        record.refIdx = e.messageIndex;
        record.scene = static_cast<int>(channel ? Scene::channel : e.scene);
        record.peer = peerOpenId;
        record.sender = e.senderId;
        record.bot = config_.id;
        record.time = e.time;
        record.message = segments;
        const auto messageId = store_->rememberMessage(record);
        record.id = messageId;
        if (hooks_.images) if (auto urls = onebot::imageUrls(segments); !urls.empty()) hooks_.images(urls);
        if (hooks_.intercept && hooks_.intercept(*this, e)) return;
        const auto raw = event::trim(onebot::toCq(segments));
        json sender{{"user_id", userId}, {"nickname", nickname(e.senderId)}, {"card", group ? e.memberNickname : std::string()},
                    {"sex", "unknown"}, {"age", 0}};
        const auto avatar = userAvatar(userId);
        if (!avatar.empty()) sender["avatar"] = avatar;
        json event{{"time", e.time}, {"self_id", self}, {"post_type", "message"},
                   {"message_id", messageId}, {"message_seq", messageId}, {"real_id", messageId}, {"real_seq", e.id},
                   {"user_id", userId}, {"message", segments}, {"message_format", "array"},
                   {"raw_message", raw}, {"font", 14}};
        if (group) {
            const auto groupId = store_->number(Kind::group, peerOpenId);
            sender["role"] = e.role.empty() ? "member" : e.role; sender["title"] = "";
            event["message_type"] = "group"; event["sub_type"] = "normal";
            event["group_id"] = groupId; event["group_name"] = store_->name(Kind::group, peerOpenId);
            event["anonymous"] = nullptr;
            say(LogLevel::info, "收 群 " + std::to_string(groupId) + " " + nickname(e.senderId) + "(" + std::to_string(userId) + ")：" + onebot::plainText(segments));
        } else {
            event["message_type"] = "private"; event["sub_type"] = "friend"; event["target_id"] = userId;
            say(LogLevel::info, "收 私聊 " + nickname(e.senderId) + "(" + std::to_string(userId) + ")：" + onebot::plainText(segments));
        }
        event["sender"] = sender;
        emit(event);
    }

    std::string nickname(const std::string& openId) {
        auto name = store_->name(Kind::user, openId);
        return name;
    }

    json noticeBase(const event::Notice& n) {
        return json{{"time", n.time}, {"self_id", selfId()}, {"post_type", "notice"}};
    }

    void onNotice(const event::Notice& n) {
        const auto self = selfId();
        const auto group = n.groupId.empty() ? 0 : store_->number(Kind::group, n.groupId);
        auto user = [&](const std::string& openId) -> int64_t { return openId.empty() ? 0 : store_->number(Kind::user, openId); };
        if (!n.groupId.empty() && !n.groupName.empty()) store_->rememberName(Kind::group, n.groupId, n.groupName);
        if (!n.userId.empty() && n.userId != bot_->selfId() && !event::isGroupStateChange(n.type)) store_->rememberName(Kind::user, n.userId, n.username);

        json ev = noticeBase(n);
        const auto& t = n.type;
        if (t == "GROUP_ADD_ROBOT" || t == "GROUP_DEL_ROBOT") {
            ev["notice_type"] = t == "GROUP_ADD_ROBOT" ? "group_increase" : "group_decrease";
            ev["sub_type"] = t == "GROUP_ADD_ROBOT" ? "invite" : "kick_me";
            ev["group_id"] = group; ev["user_id"] = self; ev["operator_id"] = user(n.operatorId);
            if (t == "GROUP_DEL_ROBOT") store_->forgetGroupMembers(n.groupId);
            // 入群或退群后身份与管理权限都从头算，等下次查询或状态事件。
            { std::lock_guard lock(stateMu_); states_.erase(n.groupId); }
            store_->rememberBotState(n.groupId, "member", "");
        } else if (t == "GROUP_MEMBER_ADD" || t == "GROUP_MEMBER_REMOVE") {
            ev["notice_type"] = t == "GROUP_MEMBER_ADD" ? "group_increase" : "group_decrease";
            if (t == "GROUP_MEMBER_ADD") ev["sub_type"] = "approve";
            else ev["sub_type"] = (!n.operatorId.empty() && n.operatorId != n.userId) ? "kick" : "leave";
            ev["group_id"] = group; ev["user_id"] = user(n.userId);
            ev["operator_id"] = user(n.operatorId.empty() ? n.userId : n.operatorId);
            if (t == "GROUP_MEMBER_ADD") store_->rememberMember(n.groupId, n.userId, "member");
            else store_->forgetMember(n.groupId, n.userId);
        } else if (t == "FRIEND_ADD") {
            store_->markDirect(n.userId);
            ev["notice_type"] = "friend_add"; ev["user_id"] = user(n.userId);
        } else if (t == "FRIEND_DEL") {
            store_->unmarkDirect(n.userId);
            ev["notice_type"] = "qq_official";
            ev["sub_type"] = lower(t);
            if (!n.userId.empty()) ev["user_id"] = user(n.userId);
            ev["data"] = n.data;
        } else if (t == "PUBLIC_MESSAGE_DELETE") {
            const auto recalled = store_->messageByOfficialIdForBot(config_.id, n.messageId);
            const std::string groupPeer = !n.groupId.empty() ? n.groupId
                : (!n.channelId.empty() ? "channel:" + n.channelId : (recalled ? recalled->peer : std::string()));
            const auto recalledUserId = !n.userId.empty() ? user(n.userId)
                : (recalled && !recalled->sender.empty() ? user(recalled->sender) : int64_t(0));
            const auto opId = !n.operatorId.empty() ? user(n.operatorId) : recalledUserId;
            ev["notice_type"] = "group_recall";
            ev["group_id"] = groupPeer.empty() ? int64_t(0) : store_->number(Kind::group, groupPeer);
            ev["user_id"] = recalledUserId;
            ev["operator_id"] = opId;
            ev["message_id"] = recalled ? recalled->id : int64_t(0);
        } else if (t == "GROUP_JOIN_REQUEST") {
            ev = json{{"time", n.time}, {"self_id", self}, {"post_type", "request"}, {"request_type", "group"},
                      {"sub_type", "add"}, {"group_id", group}, {"user_id", user(n.userId)}, {"comment", n.comment},
                      {"flag", n.groupId + "|" + n.userId + "|" + n.joinRequestId}};
            if (!n.operatorId.empty()) ev["invitor_id"] = user(n.operatorId);
        } else if (event::isGroupStateChange(t)) {
            // 机器人自己在群里的状态变化；userId 是机器人的成员 OpenID，不分配用户号码。
            json snapshot;
            {
                std::lock_guard lock(stateMu_);
                auto& state = groupState(n.groupId);
                state.apply(t, n.data, n.time);
                saveGroupState(n.groupId, state);
                snapshot = state.snapshot;
            }
            const auto role = protocol::text(n.data, "member_role");
            const auto previous = protocol::text(n.data, "previous_member_role");
            const auto manager = [](const std::string& r) { return r == "admin" || r == "owner"; };
            if (t == "GROUP_MEMBER_ROLE_CHANGE" && !role.empty() && manager(role) != manager(previous)) {
                ev["notice_type"] = "group_admin";
                ev["sub_type"] = manager(role) ? "set" : "unset";
            } else {
                ev["notice_type"] = "qq_official";
                ev["sub_type"] = lower(t);
                ev["data"] = n.data;
            }
            ev["group_id"] = group; ev["user_id"] = self;
            if (!n.operatorId.empty()) ev["operator_id"] = user(n.operatorId);
            ev["bot_state"] = snapshot;
        } else {
            // 没有 OneBot 对应的官方事件（主动消息开关、互动、订阅状态、频道事件）
            // 以扩展通知送出，原始数据放在 data。
            ev["notice_type"] = "qq_official";
            ev["sub_type"] = lower(t);
            if (group) ev["group_id"] = group;
            if (!n.userId.empty()) ev["user_id"] = user(n.userId);
            if (!n.operatorId.empty()) ev["operator_id"] = user(n.operatorId);
            ev["data"] = n.data;
            if (t == "INTERACTION_CREATE") {
                ev["interaction_id"] = n.interactionId;
                ev["interaction_type"] = n.interactionType;
                ev["button_data"] = protocol::text(protocol::object(n.interactionData, "resolved"), "button_data");
                bool ack;
                { std::lock_guard lock(nameMu_); ack = autoAck_; }
                if (ack && !n.interactionId.empty())
                    bot_->call(drogon::Put, "/interactions/" + n.interactionId, json{{"code", 0}}, [](json) {});
            }
        }
        emit(ev);
    }

    static std::string lower(std::string s) {
        for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    // ── 发送 ────────────────────────────────────────────────

    std::optional<Peer> peer(Kind kind, const json& idValue) {
        const auto n = onebot::number(idValue);
        if (!n) return std::nullopt;
        const auto openId = store_->openId(kind, *n);
        if (openId.empty()) return std::nullopt;
        if (kind == Kind::group && openId.rfind("channel:", 0) == 0) return Peer{Scene::channel, openId.substr(8)};
        return Peer{kind == Kind::group ? Scene::group : Scene::direct, openId};
    }

    onebot::OutResolver outResolver() {
        onebot::OutResolver r;
        r.user = [this](int64_t n) { return store_->openId(Kind::user, n); };
        return r;
    }

    struct SendJob {
        Bot::Target target;
        std::string peerOpenId;
        std::string replyTo;          // 被动回复用的官方消息 ID
        json reference;               // message_reference
        onebot::OutPlan plan;
        json segments;
        bool mix = false;
        std::size_t next = 0;
        int64_t firstId = 0;
        Done done;
    };

    /// 严格对齐 NapCat `SendMsgBase::base_handle` 的路由规则：message_type > group_id > user_id。
    void sendMsgRouted(SendMode mode, const json& params, Done done) {
        if (params.contains("message_type") && !params["message_type"].is_null()) {
            if (!params["message_type"].is_string()) { done(failed(1400, "message_type 必须为 private 或 group")); return; }
            const auto& mt = params["message_type"].get_ref<const std::string&>();
            if (mt == "group") mode = SendMode::Group;
            else if (mt == "private") mode = SendMode::Private;
            else if (!mt.empty()) { done(failed(1400, "message_type 只能是 private 或 group")); return; }
        }
        const bool hasGroup = params.contains("group_id") && !params["group_id"].is_null() && !onebot::trimSpaces(onebot::dataText(params["group_id"])).empty();
        const bool hasUser = params.contains("user_id") && !params["user_id"].is_null() && !onebot::trimSpaces(onebot::dataText(params["user_id"])).empty();

        if (mode == SendMode::Group) {
            if (!hasGroup) { done(failed(1400, "当前群聊发送,请指定 group_id 而不是 user_id")); return; }
            return sendTo(Kind::group, params["group_id"], params, std::move(done));
        }
        if (mode == SendMode::Private) {
            if (!hasUser) { done(failed(1400, "当前私聊发送,请指定 user_id 而不是 group_id")); return; }
            return sendTo(Kind::user, params["user_id"], params, std::move(done));
        }
        // Normal: 优先 group_id，再 user_id
        if (hasGroup) return sendTo(Kind::group, params["group_id"], params, std::move(done));
        if (hasUser) return sendTo(Kind::user, params["user_id"], params, std::move(done));
        done(failed(1400, "请指定正确的 group_id 或 user_id"));
    }

    void sendTo(Kind kind, const json& idValue, const json& params, Done done) {
        const auto p = peer(kind, idValue);
        if (!p) { done(failed(1400, kind == Kind::group ? "未知的 group_id（机器人还没在这个群收到过消息）" : "未知的 user_id（机器人还没收到过这个用户的消息）")); return; }
        bool escOk = true;
        const bool autoEscape = parseBoolParam(params, "auto_escape", false, escOk);
        if (!escOk) { done(failed(1400, "auto_escape 必须为布尔值")); return; }
        auto segments = onebot::normalize(params.value("message", json()), autoEscape);
        deliver(*p, segments, std::string(), std::move(done), (p->scene == Scene::direct ? "私聊 " : "群 ") + onebot::dataText(idValue));
    }

    /// replyTo 非空时被动回复那条消息。
    void deliver(const Peer& peerTarget, const json& segments, const std::string& replyTo, Done done, const std::string& where) {
        const auto* p = &peerTarget;
        auto job = std::make_shared<SendJob>();
        job->target = Bot::Target{p->scene, p->id};
        job->peerOpenId = p->scene == Scene::channel ? "channel:" + p->id : p->id;
        job->plan = onebot::plan(segments, p->scene != Scene::direct, outResolver());
        job->segments = segments;
        job->done = std::move(done);
        job->replyTo = replyTo;
        resolveReply(*job);
        if (!job->plan.unknown.empty()) {
            job->done(failed(1400, "未知的消息类型：" + job->plan.unknown.front()));
            return;
        }
        if (!job->plan.skipped.empty()) {
            std::string list;
            for (const auto& s : job->plan.skipped) list += (list.empty() ? "" : "、") + s;
            say(LogLevel::debug, "官方不支持的消息段已略过：" + list);
        }
        if (job->plan.empty()) { job->done(failed(1400, "消息为空，或只包含官方不支持的消息段")); return; }
        if (!job->plan.suggestions.empty() && (p->scene != Scene::direct || !job->plan.media.empty())) {
            job->done(failed(1400, "自动建议仅支持单聊文本和 Markdown 消息")); return;
        }
        job->mix = job->plan.markdown.is_null() && job->plan.media.size() == 1
            && job->plan.media[0].fileType == media::kImage && !job->plan.text.empty();
        say(LogLevel::info, "发 " + where + "：" + onebot::plainText(segments));
        if (!job->mix && (!job->plan.text.empty() || !job->plan.markdown.is_null())) {
            json body;
            if (!job->plan.markdown.is_null()) {
                body = json{{"markdown", job->plan.markdown}, {"msg_type", 2}};
                bool verify;
                { std::lock_guard lock(nameMu_); verify = verifyImages_; }
                if (verify && body["markdown"].is_object()) body["markdown"]["force_verify_image_resource"] = true;
            }
            else body = json{{"content", job->plan.text}, {"msg_type", 0}};
            if (!job->plan.keyboard.is_null()) body["keyboard"] = job->plan.keyboard;
            if (!job->plan.suggestions.empty()) body["suggest_prompt"] = job->plan.suggestions;
            if (!job->reference.is_null()) body["message_reference"] = job->reference;
            auto self = shared_from_this();
            bot_->send(job->target, body, job->replyTo, [self, job](json result) {
                if (!result.value("ok", false)) { job->done(failed(1200, result.value("message", std::string("发送失败")))); return; }
                self->recordSent(*job, result);
                self->sendNextMedia(job);
            });
            return;
        }
        sendNextMedia(job);
    }

    /// reply 段：按当前机器人与当前会话校验归属，支持 seq 与 id。
    void resolveReply(SendJob& job) {
        std::optional<Store::Message> m;
        if (!job.plan.replySeq.empty()) {
            if (const auto n = onebot::number(json(job.plan.replySeq))) {
                auto cand = store_->messageByIdForBot(config_.id, *n);
                if (cand && cand->peer == job.peerOpenId) m = std::move(cand);
            }
            if (!m) m = store_->messageByOfficialIdForBot(config_.id, job.plan.replySeq, job.peerOpenId);
        }
        if (!m && job.plan.replyId) {
            auto cand = store_->messageByIdForBot(config_.id, job.plan.replyId);
            if (cand && cand->peer == job.peerOpenId) m = std::move(cand);
        }
        if (!m) return;
        if (!m->refIdx.empty()) job.reference = json{{"message_id", m->refIdx}};
        if (!job.replyTo.empty()) return;   // 调用方已指定要被动回复的消息
        const bool direct = job.target.scene == Scene::direct;
        const auto window = direct ? Bot::kDirectReplyWindow : Bot::kGroupReplyWindow;
        if (!m->self && !m->officialId.empty() && m->peer == job.peerOpenId && std::time(nullptr) - m->time < window)
            job.replyTo = m->officialId;
    }

    void recordSent(SendJob& job, const json& result) {
        ++sent_;
        say(LogLevel::debug, "官方发送响应：" + result.value("data", json::object()).dump());
        Store::Message m;
        const auto data = protocol::object(result, "data");
        m.officialId = protocol::text(data, "id");
        m.refIdx = protocol::text(protocol::object(data, "ext_info"), "ref_idx");
        m.scene = static_cast<int>(job.target.scene);
        m.peer = job.peerOpenId;
        m.bot = config_.id;
        m.time = std::time(nullptr);
        m.self = true;
        m.message = onebot::withoutInlineData(job.segments);
        const auto id = store_->rememberMessage(m);
        if (hooks_.images) if (auto urls = onebot::imageUrls(m.message); !urls.empty()) hooks_.images(urls);
        if (!job.firstId) job.firstId = id;
        // 机器人自己发出的消息，供开启了「上报自身消息」的连接使用。
        const bool group = job.target.scene != Scene::direct;
        const auto self = selfId();
        json sender{{"user_id", self}, {"nickname", bot_->username()}, {"card", ""}, {"sex", "unknown"}, {"age", 0}};
        if (group) {
            const auto botRole = store_->groupInfo(job.peerOpenId).botRole;
            sender["role"] = botRole.empty() ? std::string("member") : botRole;
            sender["title"] = "";
        }
        json sent{{"time", m.time}, {"self_id", self}, {"post_type", "message_sent"}, {"message_sent_type", "self"},
                  {"message_id", id}, {"message_seq", id}, {"real_id", id}, {"real_seq", m.officialId},
                  {"user_id", self}, {"message", job.segments}, {"message_format", "array"},
                  {"raw_message", event::trim(onebot::toCq(job.segments))}, {"font", 14},
                  {"sender", std::move(sender)}};
        if (group) {
            const auto groupId = store_->number(Kind::group, job.peerOpenId);
            sent["message_type"] = "group"; sent["sub_type"] = "normal";
            sent["group_id"] = groupId; sent["group_name"] = store_->name(Kind::group, job.peerOpenId);
            sent["target_id"] = groupId;
        } else {
            sent["message_type"] = "private"; sent["sub_type"] = "friend";
            sent["target_id"] = store_->number(Kind::user, job.peerOpenId);
        }
        emit(sent);
    }

    void finish(const std::shared_ptr<SendJob>& job) {
        job->done(ok({{"message_id", job->firstId}}));
    }

    bool readLocalOrCachedMedia(const std::string& ref, std::string& bytes, std::string& name) {
        std::filesystem::path p = fromUtf8(ref);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(p, ec)) {
            if (ref.find_first_of("/\\") == std::string::npos && ref.find("..") == std::string::npos) {
                const auto inStream = stream_.tempDir() / fromUtf8(ref);
                if (std::filesystem::is_regular_file(inStream, ec)) p = inStream;
                else if (const auto cached = ImageCache::get().pathOf(ref); !cached.empty()) p = cached;
            }
        }
        std::ifstream in(p, std::ios::binary);
        if (!in) return false;
        std::ostringstream ss; ss << in.rdbuf(); bytes = ss.str();
        if (name.empty()) name = utf8(p.filename());
        return true;
    }

    void sendNextMedia(const std::shared_ptr<SendJob>& job) {
        if (job->next >= job->plan.media.size()) { finish(job); return; }
        const auto item = job->plan.media[job->next++];
        auto self = shared_from_this();
        auto uploaded = [self, job, item](media::Upload upload) {
            if (upload.fileInfo.empty()) {
                const auto reason = upload.reason.empty() ? upload.error : upload.reason;
                job->done(failed(1200, "上传" + std::string(item.fileType == media::kImage ? "图片" : "媒体") + "失败：" + reason));
                return;
            }
            const auto caption = job->mix ? job->plan.text : std::string();
            self->bot_->sendMedia(job->target, upload.fileInfo, caption, job->replyTo, job->reference, [self, job](json result) {
                if (!result.value("ok", false)) { job->done(failed(1200, result.value("message", std::string("发送失败")))); return; }
                self->recordSent(*job, result);
                self->sendNextMedia(job);
            });
        };
        if (job->target.scene == Scene::channel) { job->done(failed(1200, "频道不支持富媒体")); return; }
        if (item.source == onebot::OutMedia::Source::url) { bot_->uploadUrl(job->target, item.fileType, item.ref, std::move(uploaded)); return; }
        std::string bytes, name = item.name;
        if (item.source == onebot::OutMedia::Source::base64) bytes = stream::base64Decode(item.ref);
        else if (!readLocalOrCachedMedia(item.ref, bytes, name)) {
            job->done(failed(1200, "读取本地文件失败：" + item.ref)); return;
        }
        if (bytes.empty()) { job->done(failed(1200, "媒体内容为空")); return; }
        if (bytes.size() > media::kHardLimitBytes) { job->done(failed(1200, "媒体超过官方 200MB 上限")); return; }
        if (name.empty()) name = item.fileType == media::kImage ? "image.png" : item.fileType == media::kVideo ? "video.mp4" : item.fileType == media::kVoice ? "voice.silk" : "file.bin";
        bot_->uploadBytes(job->target, item.fileType, name, std::move(bytes), std::move(uploaded));
    }

    // ── 消息相关动作 ─────────────────────────────────────────

    void deleteMessage(const json& params, Done done) {
        const auto id = onebot::number(params.value("message_id", json()));
        auto m = id ? store_->messageByIdForBot(config_.id, *id) : std::nullopt;
        if (!m || m->officialId.empty()) { done(failed(1400, "未知的 message_id")); return; }
        std::string path;
        if (m->scene == static_cast<int>(Scene::channel)) {
            const std::string ch = m->peer.rfind("channel:", 0) == 0 ? m->peer.substr(8) : m->peer;
            path = "/channels/" + ch + "/messages/" + m->officialId;
        } else if (m->scene == static_cast<int>(Scene::direct)) {
            path = "/v2/users/" + m->peer + "/messages/" + m->officialId;
        } else {
            path = "/v2/groups/" + m->peer + "/messages/" + m->officialId;
        }
        bot_->call(drogon::Delete, path, json::object(), [done](json result) {
            if (result.value("ok", false)) { done(ok()); return; }
            // 官方 2026-11-27 起用错误码区分「已被撤回」：消息已不在，按撤回成功处理。
            const auto code = result.value("error_code", int64_t(0));
            if (code == 40064009 || code == 40064010) {
                auto r = ok();
                r["message"] = r["wording"] = code == 40064009 ? "消息已被其他成员撤回" : "消息已被本机器人撤回";
                done(r);
                return;
            }
            std::string message = result.value("message", std::string("撤回失败"));
            if (code == 40064004) message = "消息发送已超过 2 分钟，无法撤回";
            else if (code == 40062003) message = "无权撤回：机器人须为群管理员且群主已授权撤回成员消息，且不能撤回管理员的消息";
            done(failed(1200, message));
        });
    }

    void getMessage(const json& params, Done done) {
        if (!params.contains("message_id") || params["message_id"].is_null()) {
            done(failed(1400, "参数 message_id 不能为空")); return;
        }
        std::optional<Store::Message> m;
        if (const auto id = onebot::number(params["message_id"])) {
            m = store_->messageByIdForBot(config_.id, *id);
        } else if (params["message_id"].is_string()) {
            m = store_->messageByOfficialIdForBot(config_.id, params["message_id"].get<std::string>());
        }
        if (!m) { done(failed(1200, "消息不存在")); return; }
        done(ok(buildMessageJson(*m, /*includeEmojiLikes=*/true)));
    }

    json historyCommon(Kind kind, const json& idVal, const json& params) {
        const auto p = peer(kind, idVal);
        if (!p) return failed(1400, kind == Kind::group ? "未知的 group_id" : "未知的 user_id");
        const std::string peerOpenId = p->scene == Scene::channel ? "channel:" + p->id : p->id;

        int64_t count = 20;
        if (params.contains("count") && !params["count"].is_null()) {
            const auto parsed = parseSignedInt(params["count"]);
            if (!parsed || *parsed <= 0) return failed(1400, "count 必须为正整数");
            count = std::min<int64_t>(*parsed, 500);
        }
        bool revOk1 = true, revOk2 = true;
        const bool reverseOrder = parseBoolParam(params, "reverse_order", false, revOk1)
            || parseBoolParam(params, "reverseOrder", false, revOk2);
        if (!revOk1 || !revOk2) return failed(1400, "reverse_order 必须为布尔值");

        int64_t anchorId = 0;
        bool hasSeq = false;
        std::string seqStr;
        if (params.contains("message_seq") && !params["message_seq"].is_null()) {
            seqStr = onebot::trimSpaces(onebot::dataText(params["message_seq"]));
            if (!seqStr.empty() && seqStr != "0") hasSeq = true;
        }
        if (hasSeq) {
            std::optional<Store::Message> anchor;
            if (const auto n = onebot::number(json(seqStr))) {
                auto cand = store_->messageByIdForBot(config_.id, *n);
                if (cand && cand->peer == peerOpenId) anchor = std::move(cand);
            }
            if (!anchor) anchor = store_->messageByOfficialIdForBot(config_.id, seqStr, peerOpenId);
            if (!anchor) return failed(1200, "消息" + seqStr + "不存在");
            anchorId = anchor->id;
        }

        const int sceneFilter = kind == Kind::user ? 1 : 2;
        const auto rows = store_->conversationHistory(config_.id, peerOpenId, sceneFilter, anchorId, static_cast<int>(count), reverseOrder);
        if (rows.empty()) return failed(1200, "消息" + seqStr + "不存在");

        json messages = json::array();
        for (const auto& row : rows) messages.push_back(buildMessageJson(row, false));
        return ok({{"messages", std::move(messages)}});
    }

    json groupMsgHistory(const json& params) {
        return historyCommon(Kind::group, params.value("group_id", json()), params);
    }

    json friendMsgHistory(const json& params) {
        return historyCommon(Kind::user, params.value("user_id", json()), params);
    }

    json recentContact(const json& params) {
        int64_t count = 10;
        if (params.contains("count") && !params["count"].is_null()) {
            const auto parsed = parseSignedInt(params["count"]);
            if (!parsed || *parsed <= 0) return failed(1400, "count 必须为正整数");
            count = std::min<int64_t>(*parsed, 200);
        }
        json out = json::array();
        for (const auto& c : store_->conversations(config_.id, static_cast<int>(count))) {
            const bool isGroup = c.scene != static_cast<int>(Scene::direct);
            const auto peerNum = store_->number(isGroup ? Kind::group : Kind::user, c.peer);
            const auto peerName = store_->name(isGroup ? Kind::group : Kind::user, c.peer);
            const auto sendNick = c.last.self ? bot_->username() : nickname(c.last.sender);
            std::string sendCard;
            if (isGroup && !c.last.self && !c.last.sender.empty()) {
                if (auto mem = store_->member(c.peer, c.last.sender)) sendCard = mem->card;
            }
            out.push_back(json{
                {"lastestMsg", buildMessageJson(c.last, false)},
                {"peerUin", std::to_string(peerNum)},
                {"remark", ""},
                {"msgTime", std::to_string(c.time)},
                {"chatType", isGroup ? 2 : 1},
                {"msgId", c.last.officialId.empty() ? std::to_string(c.last.id) : c.last.officialId},
                {"sendNickName", sendNick},
                {"sendMemberName", sendCard},
                {"peerName", peerName}
            });
        }
        return ok(std::move(out));
    }

    void setMsgEmojiLike(const json& params, Done done) {
        const auto id = onebot::number(params.value("message_id", json()));
        if (!id) { done(failed(1400, "缺少 message_id")); return; }
        const auto emojiId = onebot::trimSpaces(onebot::dataText(params.value("emoji_id", json())));
        if (emojiId.empty()) { done(failed(1400, "缺少 emoji_id")); return; }
        bool setOk = true;
        const bool setVal = parseBoolParam(params, "set", true, setOk);
        if (!setOk) { done(failed(1400, "set 必须为布尔值")); return; }
        const auto m = store_->messageByIdForBot(config_.id, *id);
        if (!m || m->officialId.empty()) { done(failed(1200, "msg not found")); return; }
        if (m->scene != static_cast<int>(Scene::channel)) {
            done(failed(1200, "QQ 官方机器人仅支持在文字子频道消息上设置表情表态"));
            return;
        }
        const std::string ch = m->peer.rfind("channel:", 0) == 0 ? m->peer.substr(8) : m->peer;
        const std::string emojiType = onebot::trimSpaces(onebot::dataText(params.value("emoji_type", json("1"))));
        const std::string path = "/channels/" + ch + "/messages/" + m->officialId + "/reactions/" + (emojiType.empty() ? "1" : emojiType) + "/" + emojiId;
        bot_->call(setVal ? drogon::Put : drogon::Delete, path, json::object(), [done](json r) {
            if (r.value("ok", false)) done(ok({{"result", true}}));
            else done(failed(1200, r.value("message", std::string("设置表情表态失败"))));
        });
    }

    void setInputStatus(const json& params, Done done) {
        const auto u = peer(Kind::user, params.value("user_id", json()));
        if (!u || u->scene != Scene::direct) { done(failed(1400, "未知的 user_id")); return; }
        const auto evType = parseSignedInt(params.value("event_type", json()));
        if (!evType) { done(failed(1400, "缺少有效的 event_type")); return; }
        json body{{"msg_type", 6}, {"input_notify", {{"input_type", *evType}, {"input_second", 60}}}};
        bot_->call(drogon::Post, "/v2/users/" + u->id + "/messages", body, [done](json r) {
            if (r.value("ok", false)) done(ok(r.value("data", json::object())));
            else done(failed(1200, r.value("message", std::string("设置输入状态失败"))));
        });
    }

    void handleQuickOperationAction(const json& params, Done done) {
        if (!params.contains("context") || !params["context"].is_object()
            || !params.contains("operation") || !params["operation"].is_object()) {
            done(failed(1400, "context 与 operation 必须为 JSON 对象"));
            return;
        }
        quickOperation(params["context"], params["operation"]);
        done(okVoid());
    }

    // ── 用户 / 好友 / 群组动作 ───────────────────────────────

    /// 官方「获取用户基本信息」（2026-11-16）：昵称、头像、是否接收主动消息。只对机器人好友有效；
    /// 查不到时用见过的资料。
    void strangerInfo(const json& params, Done done) {
        const auto n = onebot::number(params.value("user_id", json()));
        if (!n) { done(failed(1400, "缺少 user_id")); return; }
        const auto openId = store_->openId(Kind::user, *n);
        if (openId.empty()) { done(failed(1400, "未知的 user_id")); return; }
        auto weak = weak_from_this();
        const auto number = *n;
        auto finishInfo = [weak, openId, number, done](const json& info) {
            auto self = weak.lock();
            if (!self) { done(failed(1200, "机器人已停止")); return; }
            if (!info.empty()) {
                self->store_->rememberName(Kind::user, openId, protocol::text(info, "username"));
                self->store_->rememberAvatar(openId, protocol::text(info, "avatar"));
            }
            json data{{"user_id", number}, {"nickname", self->nickname(openId)}, {"sex", "unknown"}, {"age", 0},
                      {"qid", ""}, {"level", 0}, {"login_days", 0}};
            const auto avatar = self->userAvatar(number);
            if (!avatar.empty()) data["avatar"] = avatar;
            if (info.contains("allow_proactive_msg") && info["allow_proactive_msg"].is_boolean()) data["allow_proactive_msg"] = info["allow_proactive_msg"];
            if (const auto unionId = protocol::text(info, "union_openid"); !unionId.empty()) data["union_openid"] = unionId;
            done(ok(data));
        };
        if (!bot_->online()) { finishInfo(json::object()); return; }
        bot_->call(drogon::Get, "/v2/users/" + openId + "/info", json::object(), [finishInfo](json r) {
            finishInfo(r.value("ok", false) ? r.value("data", json::object()) : json::object());
        }, 5.0);
    }

    json friendItem(const std::string& openId) {
        return json{
            {"user_id", store_->number(Kind::user, openId)},
            {"nickname", nickname(openId)},
            {"remark", ""},
            {"sex", "unknown"},
            {"age", 0},
            {"level", 0}
        };
    }

    json friendList() {
        json list = json::array();
        for (const auto& openId : store_->directUsers()) list.push_back(friendItem(openId));
        return ok(list);
    }

    json friendsWithCategory() {
        json buddies = json::array();
        for (const auto& openId : store_->directUsers()) buddies.push_back(friendItem(openId));
        return ok(json::array({json{
            {"categoryId", 0},
            {"categoryName", "我的好友"},
            {"categoryMbCount", static_cast<int64_t>(buddies.size())},
            {"buddyList", std::move(buddies)}
        }}));
    }

    json groupJson(const std::string& openId) {
        const auto info = store_->groupInfo(openId);
        const auto count = info.memberCount > 0 ? info.memberCount : static_cast<int64_t>(store_->members(openId).size());
        json data{
            {"group_id", store_->number(Kind::group, openId)},
            {"group_name", store_->name(Kind::group, openId)},
            {"group_remark", info.memo},
            {"group_all_shut", 0},
            {"member_count", count},
            {"max_member_count", 0}
        };
        if (!info.owner.empty()) data["owner_id"] = store_->number(Kind::user, info.owner);
        if (!info.botRole.empty()) data["bot_role"] = info.botRole;
        return data;
    }

    void groupInfo(const json& params, Done done) {
        const auto n = onebot::number(params.value("group_id", json()));
        const auto openId = n ? store_->openId(Kind::group, *n) : std::string();
        if (openId.empty()) { done(failed(1400, "未知的 group_id")); return; }
        bool ncOk = true;
        const bool noCache = parseBoolParam(params, "no_cache", false, ncOk);
        if (!ncOk) { done(failed(1400, "no_cache 必须为布尔值")); return; }
        if (noCache && bot_->online() && openId.rfind("channel:", 0) != 0) {
            auto weak = weak_from_this();
            refreshGroupInfo(openId, true, [weak, openId, done](json) {
                auto self = weak.lock();
                if (!self) { done(failed(1200, "机器人已停止")); return; }
                done(ok(self->groupJson(openId)));
            });
            return;
        }
        done(ok(groupJson(openId)));
    }

    json groupList(const json& params) {
        bool ncOk = true;
        parseBoolParam(params, "no_cache", false, ncOk);
        if (!ncOk) return failed(1400, "no_cache 必须为布尔值");
        json list = json::array();
        for (const auto& openId : store_->groups()) list.push_back(groupJson(openId));
        return ok(list);
    }

    void groupDetailInfo(const json& params, Done done) {
        const auto n = onebot::number(params.value("group_id", json()));
        const auto openId = n ? store_->openId(Kind::group, *n) : std::string();
        if (openId.empty()) { done(failed(1400, "未知的 group_id")); return; }
        auto build = [this, openId]() {
            auto g = groupJson(openId);
            const auto info = store_->groupInfo(openId);
            g["group_finger_memo"] = info.memo;
            return g;
        };
        if (bot_->online() && openId.rfind("channel:", 0) != 0) {
            auto weak = weak_from_this();
            refreshGroupInfo(openId, true, [weak, openId, done](json) {
                auto self = weak.lock();
                if (!self) { done(failed(1200, "机器人已停止")); return; }
                auto g = self->groupJson(openId);
                g["group_finger_memo"] = self->store_->groupInfo(openId).memo;
                done(ok(std::move(g)));
            });
            return;
        }
        done(ok(build()));
    }

    void groupInfoEx(const json& params, Done done) {
        const auto n = onebot::number(params.value("group_id", json()));
        const auto openId = n ? store_->openId(Kind::group, *n) : std::string();
        if (openId.empty()) { done(failed(1400, "未知的 group_id")); return; }
        auto makeEx = [this, openId](const json& raw) {
            const auto g = groupJson(openId);
            const auto info = store_->groupInfo(openId);
            json ex{
                {"groupCode", std::to_string(g["group_id"].get<int64_t>())},
                {"groupName", g["group_name"]},
                {"memberCount", g["member_count"]},
                {"maxMemberCount", g["max_member_count"]},
                {"groupAllShut", 0},
                {"groupRemark", info.memo},
                {"groupMemo", info.memo}
            };
            if (raw.is_object() && !raw.empty()) ex["official"] = raw;
            return ex;
        };
        if (bot_->online() && openId.rfind("channel:", 0) != 0) {
            auto weak = weak_from_this();
            refreshGroupInfo(openId, true, [weak, openId, done](json r) {
                auto self = weak.lock();
                if (!self) { done(failed(1200, "机器人已停止")); return; }
                const auto g = self->groupJson(openId);
                const auto info = self->store_->groupInfo(openId);
                json ex{
                    {"groupCode", std::to_string(g["group_id"].get<int64_t>())},
                    {"groupName", g["group_name"]},
                    {"memberCount", g["member_count"]},
                    {"maxMemberCount", g["max_member_count"]},
                    {"groupAllShut", 0},
                    {"groupRemark", info.memo},
                    {"groupMemo", info.memo}
                };
                if (r.is_object() && r.value("ok", false)) ex["official"] = r.value("data", json::object());
                done(ok(std::move(ex)));
            });
            return;
        }
        done(ok(makeEx(json::object())));
    }

    json memberJson(const std::string& groupOpenId, const Store::Member& m, const std::string& owner = {}) {
        const auto userId = store_->number(Kind::user, m.userOpenId);
        auto role = m.role.empty() ? std::string("member") : m.role;
        if (!owner.empty()) role = m.userOpenId == owner ? "owner" : role == "owner" ? "member" : role;
        json data{
            {"group_id", store_->number(Kind::group, groupOpenId)},
            {"user_id", userId},
            {"nickname", nickname(m.userOpenId)},
            {"card", m.card},
            {"sex", "unknown"},
            {"age", 0},
            {"area", ""},
            {"level", "0"},
            {"qq_level", 0},
            {"join_time", 0},
            {"last_sent_time", m.lastSeen},
            {"title_expire_time", 0},
            {"unfriendly", false},
            {"card_changeable", true},
            {"is_robot", false},
            {"shut_up_timestamp", 0},
            {"role", role},
            {"title", ""}
        };
        const auto avatar = userAvatar(userId);
        if (!avatar.empty()) data["avatar"] = avatar;
        return data;
    }

    void memberInfo(const json& params, Done done) {
        const auto g = onebot::number(params.value("group_id", json()));
        const auto u = onebot::number(params.value("user_id", json()));
        const auto groupOpenId = g ? store_->openId(Kind::group, *g) : std::string();
        const auto userOpenId = u ? store_->openId(Kind::user, *u) : std::string();
        if (groupOpenId.empty() || userOpenId.empty()) { done(failed(1400, "未知的 group_id 或 user_id")); return; }
        bool ncOk = true;
        const bool noCache = parseBoolParam(params, "no_cache", true, ncOk);
        if (!ncOk) { done(failed(1400, "no_cache 必须为布尔值")); return; }

        auto replyFromStore = [this, groupOpenId, userOpenId, done]() {
            auto m = store_->member(groupOpenId, userOpenId);
            if (!m) { done(failed(1200, "机器人还没在这个群见过该成员")); return; }
            done(ok(memberJson(groupOpenId, *m, store_->groupInfo(groupOpenId).owner)));
        };

        if (noCache && bot_->online() && groupOpenId.rfind("channel:", 0) != 0) {
            auto weak = weak_from_this();
            bot_->call(drogon::Get, "/v2/groups/" + groupOpenId + "/members/" + userOpenId, json::object(),
                [weak, groupOpenId, userOpenId, done](json r) {
                    auto self = weak.lock();
                    if (!self) { done(failed(1200, "机器人已停止")); return; }
                    if (r.value("ok", false)) {
                        const auto d = r.value("data", json::object());
                        const auto nick = protocol::text(d, "username");
                        const auto card = protocol::text(d, "member_nickname");
                        const auto role = protocol::text(d, "member_role");
                        if (!nick.empty()) self->store_->rememberName(Kind::user, userOpenId, nick);
                        self->store_->rememberMember(groupOpenId, userOpenId, role, card);
                    }
                    auto m = self->store_->member(groupOpenId, userOpenId);
                    if (!m) { done(failed(1200, "机器人还没在这个群见过该成员")); return; }
                    done(ok(self->memberJson(groupOpenId, *m, self->store_->groupInfo(groupOpenId).owner)));
                }, 5.0);
            return;
        }
        replyFromStore();
    }

    void memberList(const json& params, Done done) {
        const auto g = onebot::number(params.value("group_id", json()));
        const auto groupOpenId = g ? store_->openId(Kind::group, *g) : std::string();
        if (groupOpenId.empty()) { done(failed(1400, "未知的 group_id")); return; }
        bool ncOk = true;
        const bool noCache = parseBoolParam(params, "no_cache", false, ncOk);
        if (!ncOk) { done(failed(1400, "no_cache 必须为布尔值")); return; }

        auto replyFromStore = [this, groupOpenId, done]() {
            json list = json::array();
            std::set<int64_t> seen;
            const auto owner = store_->groupInfo(groupOpenId).owner;
            for (const auto& m : store_->members(groupOpenId)) {
                auto item = memberJson(groupOpenId, m, owner);
                const auto uid = item["user_id"].get<int64_t>();
                if (seen.insert(uid).second) list.push_back(std::move(item));
            }
            done(ok(list));
        };

        if (noCache && bot_->online() && groupOpenId.rfind("channel:", 0) != 0) {
            auto weak = weak_from_this();
            bot_->call(drogon::Get, "/v2/groups/" + groupOpenId + "/members", json::object(),
                [weak, groupOpenId, done](json r) {
                    auto self = weak.lock();
                    if (!self) { done(failed(1200, "机器人已停止")); return; }
                    if (r.value("ok", false)) {
                        const auto d = r.value("data", json::object());
                        const auto members = d.contains("members") && d["members"].is_array() ? d["members"] : json::array();
                        for (const auto& m : members) {
                            if (!m.is_object()) continue;
                            const auto openId = protocol::text(m, "member_openid");
                            if (openId.empty()) continue;
                            if (const auto nick = protocol::text(m, "username"); !nick.empty())
                                self->store_->rememberName(Kind::user, openId, nick);
                            self->store_->rememberMember(groupOpenId, openId, protocol::text(m, "member_role"), protocol::text(m, "member_nickname"));
                        }
                    }
                    json list = json::array();
                    std::set<int64_t> seen;
                    const auto owner = self->store_->groupInfo(groupOpenId).owner;
                    for (const auto& m : self->store_->members(groupOpenId)) {
                        auto item = self->memberJson(groupOpenId, m, owner);
                        const auto uid = item["user_id"].get<int64_t>();
                        if (seen.insert(uid).second) list.push_back(std::move(item));
                    }
                    done(ok(list));
                }, 5.0);
            return;
        }
        replyFromStore();
    }

    void groupShutList(const json& params, Done done) {
        const auto g = peer(Kind::group, params.value("group_id", json()));
        if (!g || g->scene != Scene::group) { done(failed(1400, "未知的 group_id")); return; }
        auto weak = weak_from_this();
        bot_->call(drogon::Get, "/v2/groups/" + g->id + "/restrict_chat_setting", json::object(), [weak, done](json r) {
            auto self = weak.lock();
            if (!self) { done(failed(1200, "机器人已停止")); return; }
            if (!r.value("ok", false)) { done(failed(1200, r.value("message", std::string("获取禁言列表失败")))); return; }
            const auto d = r.value("data", json::object());
            json out = json::array();
            const auto members = d.contains("members") && d["members"].is_array() ? d["members"] : json::array();
            for (const auto& m : members) {
                if (!m.is_object()) continue;
                const auto openId = protocol::text(m, "member_openid");
                if (openId.empty()) continue;
                const auto uid = self->store_->number(Kind::user, openId);
                const auto expire = m.contains("mute_expire_at") ? protocol::timestamp(m["mute_expire_at"], 0) : int64_t(0);
                out.push_back(json{
                    {"user_id", uid},
                    {"nickname", self->nickname(openId)},
                    {"shut_up_time", expire}
                });
            }
            done(ok(std::move(out)));
        });
    }

    void groupSystemMsg(const json& params, Done done) {
        int64_t count = 50;
        if (params.contains("count") && !params["count"].is_null()) {
            const auto parsed = parseSignedInt(params["count"]);
            if (!parsed || *parsed <= 0) { done(failed(1400, "count 必须为正整数")); return; }
            count = std::min<int64_t>(*parsed, 50);
        }
        std::string groupOpenId;
        if (params.contains("group_id") && !params["group_id"].is_null()) {
            const auto g = peer(Kind::group, params["group_id"]);
            if (!g || g->scene != Scene::group) { done(failed(1400, "未知的 group_id")); return; }
            groupOpenId = g->id;
        } else {
            for (const auto& gid : store_->groups()) {
                if (gid.rfind("channel:", 0) != 0) { groupOpenId = gid; break; }
            }
        }
        if (groupOpenId.empty()) {
            done(ok({{"invited_requests", json::array()}, {"InvitedRequest", json::array()}, {"join_requests", json::array()}}));
            return;
        }
        auto weak = weak_from_this();
        bot_->call(drogon::Get, "/v2/groups/" + groupOpenId + "/join_request_list?limit=" + std::to_string(count), json::object(),
            [weak, groupOpenId, done](json r) {
                auto self = weak.lock();
                if (!self) { done(failed(1200, "机器人已停止")); return; }
                if (!r.value("ok", false)) { done(failed(1200, r.value("message", std::string("获取群系统消息失败")))); return; }
                const auto d = r.value("data", json::object());
                const auto reqs = d.contains("requests") && d["requests"].is_array() ? d["requests"]
                    : (d.contains("join_requests") && d["join_requests"].is_array() ? d["join_requests"] : json::array());
                json joinList = json::array();
                const auto groupNum = self->store_->number(Kind::group, groupOpenId);
                const auto groupName = self->store_->name(Kind::group, groupOpenId);
                for (const auto& item : reqs) {
                    if (!item.is_object()) continue;
                    const auto memberOpenId = protocol::text(item, "member_openid");
                    const auto invitorOpenId = protocol::text(item, "invited_by");
                    const auto reqIdStr = protocol::text(item, "join_request_id");
                    const auto verify = protocol::object(item, "verify_info");
                    const auto msg = protocol::text(verify, "verify_message");
                    const auto reqIdNum = onebot::number(json(reqIdStr)).value_or(0);
                    const auto userNum = memberOpenId.empty() ? int64_t(0) : self->store_->number(Kind::user, memberOpenId);
                    const auto invitorNum = invitorOpenId.empty() ? userNum : self->store_->number(Kind::user, invitorOpenId);
                    const auto status = protocol::text(item, "status");
                    const bool checked = !status.empty() && status != "pending" && status != "unhandled";
                    joinList.push_back(json{
                        {"request_id", reqIdNum},
                        {"invitor_uin", invitorNum},
                        {"invitor_nick", invitorOpenId.empty() ? self->nickname(memberOpenId) : self->nickname(invitorOpenId)},
                        {"group_id", groupNum},
                        {"message", msg},
                        {"group_name", groupName},
                        {"checked", checked},
                        {"actor", 0},
                        {"requester_nick", self->nickname(memberOpenId)}
                    });
                }
                done(ok({{"invited_requests", json::array()}, {"InvitedRequest", json::array()}, {"join_requests", std::move(joinList)}}));
            });
    }

    void getGroupNotice(const json& params, Done done) {
        const auto g = peer(Kind::group, params.value("group_id", json()));
        if (!g || g->scene != Scene::group) { done(failed(1400, "未知的 group_id")); return; }
        auto weak = weak_from_this();
        bot_->call(drogon::Get, "/v2/groups/" + g->id + "/announces", json::object(), [weak, done](json r) {
            auto self = weak.lock();
            if (!self) { done(failed(1200, "机器人已停止")); return; }
            if (!r.value("ok", false)) { done(failed(1200, r.value("message", std::string("获取群公告失败")))); return; }
            const auto d = r.value("data", json::object());
            const auto list = d.contains("announces") && d["announces"].is_array() ? d["announces"]
                : (d.is_array() ? d : json::array());
            json out = json::array();
            for (const auto& item : list) {
                if (!item.is_object()) continue;
                const auto senderOpenId = protocol::text(item, "author_openid");
                const auto pubTime = item.contains("publish_time") ? protocol::timestamp(item["publish_time"], 0)
                    : (item.contains("timestamp") ? protocol::timestamp(item["timestamp"], 0) : int64_t(0));
                out.push_back(json{
                    {"notice_id", protocol::text(item, "announce_id").empty() ? protocol::text(item, "id") : protocol::text(item, "announce_id")},
                    {"sender_id", senderOpenId.empty() ? int64_t(0) : self->store_->number(Kind::user, senderOpenId)},
                    {"publish_time", pubTime},
                    {"message", {
                        {"text", protocol::text(item, "content")},
                        {"image", json::array()},
                        {"images", json::array()}
                    }},
                    {"settings", json::object()},
                    {"read_num", protocol::integer64(item, "read_num", 0)},
                    {"send_to_new_member", item.value("send_to_new_member", false)}
                });
            }
            done(ok(std::move(out)));
        });
    }

    void groupKick(const json& params, Done done) {
        const auto g = peer(Kind::group, params.value("group_id", json()));
        const auto u = peer(Kind::user, params.value("user_id", json()));
        if (!g || !u || g->scene != Scene::group) { done(failed(1400, "未知的 group_id 或 user_id")); return; }
        bool rejOk = true;
        const bool rejectAdd = parseBoolParam(params, "reject_add_request", false, rejOk);
        if (!rejOk) { done(failed(1400, "reject_add_request 必须为布尔值")); return; }
        json body{{"member_openids", json::array({u->id})}, {"add_to_member_blacklist", rejectAdd}};
        bot_->call(drogon::Post, "/v2/groups/" + g->id + "/batch_remove_members", body,
            [done](json r) { done(r.value("ok", false) ? ok(nullptr) : failed(1200, r.value("message", std::string("移出成员失败")))); });
    }

    void groupKickMembers(const json& params, Done done) {
        const auto g = peer(Kind::group, params.value("group_id", json()));
        if (!g || g->scene != Scene::group) { done(failed(1400, "未知的 group_id")); return; }
        if (!params.contains("user_id") || !params["user_id"].is_array() || params["user_id"].empty()) {
            done(failed(1400, "user_id 必须为非空数组")); return;
        }
        if (params["user_id"].size() > 20) {
            done(failed(1400, "单次批量移出最多支持 20 名成员")); return;
        }
        bool rejOk = true;
        const bool rejectAdd = parseBoolParam(params, "reject_add_request", false, rejOk);
        if (!rejOk) { done(failed(1400, "reject_add_request 必须为布尔值")); return; }
        json openIds = json::array();
        for (const auto& item : params["user_id"]) {
            const auto u = peer(Kind::user, item);
            if (!u) { done(failed(1400, "包含未知的 user_id：" + onebot::dataText(item))); return; }
            openIds.push_back(u->id);
        }
        json body{{"member_openids", std::move(openIds)}, {"add_to_member_blacklist", rejectAdd}};
        bot_->call(drogon::Post, "/v2/groups/" + g->id + "/batch_remove_members", body,
            [done](json r) { done(r.value("ok", false) ? ok(nullptr) : failed(1200, r.value("message", std::string("批量移出成员失败")))); });
    }

    static std::string rfc3339After(int64_t seconds) {
        const std::time_t at = std::time(nullptr) + seconds;
        std::tm tm{};
#ifdef _WIN32
        gmtime_s(&tm, &at);
#else
        gmtime_r(&at, &tm);
#endif
        char buf[32];
        std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
        return buf;
    }

    void groupBan(const json& params, Done done) {
        const auto g = peer(Kind::group, params.value("group_id", json()));
        const auto u = peer(Kind::user, params.value("user_id", json()));
        if (!g || !u || g->scene != Scene::group) { done(failed(1400, "未知的 group_id 或 user_id")); return; }
        // 与 NapCat 一致：省略 duration 默认为 0（解禁），拒绝负数或非数字值。
        int64_t duration = 0;
        if (params.contains("duration")) {
            const auto parsed = parseSignedInt(params["duration"]);
            if (!parsed || *parsed < 0) { done(failed(1400, "duration 必须为非负整数")); return; }
            duration = *parsed;
        }
        const bool remove = duration == 0;
        json body{{"members", json::array({json{{"op", remove ? "del" : "add"}, {"member_openid", u->id},
                                                {"mute_expire_at", remove ? std::string() : rfc3339After(duration)}}})}};
        bot_->call(drogon::Post, "/v2/groups/" + g->id + "/restrict_chat_setting", body,
            [done](json r) { done(r.value("ok", false) ? ok(nullptr) : failed(1200, r.value("message", std::string("禁言失败")))); });
    }

    void groupRequest(const json& params, Done done) {
        if (!params.contains("flag") || !params["flag"].is_string()) { done(failed(1400, "flag 无效")); return; }
        const auto flag = params["flag"].get<std::string>();
        std::vector<std::string> parts;
        for (std::size_t p = 0;;) {
            const auto bar = flag.find('|', p);
            parts.push_back(flag.substr(p, bar == std::string::npos ? std::string::npos : bar - p));
            if (bar == std::string::npos) break;
            p = bar + 1;
        }
        if (parts.size() != 3 || parts[0].empty() || parts[1].empty()) { done(failed(1400, "flag 无效")); return; }
        bool appOk = true;
        const bool approve = parseBoolParam(params, "approve", true, appOk);
        if (!appOk) { done(failed(1400, "approve 必须为布尔值")); return; }
        std::string reason = " ";
        if (params.contains("reason") && !params["reason"].is_null()) {
            if (!params["reason"].is_string()) { done(failed(1400, "reason 必须为字符串或 null")); return; }
            reason = params["reason"].get<std::string>();
        }
        json body{{"op", approve ? "approve" : "decline"}, {"join_request_id", parts[2]}};
        if (!approve && !onebot::trimSpaces(reason).empty()) body["reject_reason"] = reason;
        bot_->call(drogon::Post, "/v2/groups/" + parts[0] + "/approval_join_request/" + parts[1], body,
            [done](json r) { done(r.value("ok", false) ? ok(nullptr) : failed(1200, r.value("message", std::string("审批失败")))); });
    }

    // ── 文件 / 媒体动作 ──────────────────────────────────────

    void uploadFileAction(Kind kind, const json& params, Done done) {
        const auto p = peer(kind, params.value(kind == Kind::group ? "group_id" : "user_id", json()));
        if (!p || p->scene == Scene::channel) {
            done(failed(1400, kind == Kind::group ? "未知的 group_id" : "未知的 user_id"));
            return;
        }
        const auto file = onebot::trimSpaces(onebot::dataText(params.value("file", json())));
        const auto name = onebot::trimSpaces(onebot::dataText(params.value("name", json())));
        if (file.empty() || name.empty()) { done(failed(1400, "file 与 name 不能为空")); return; }
        bool ufOk = true;
        const bool uploadFile = parseBoolParam(params, "upload_file", true, ufOk);
        if (!ufOk) { done(failed(1400, "upload_file 必须为布尔值")); return; }

        const auto src = onebot::mediaSource(json{{"file", file}, {"name", name}}, media::kFile);
        if (!src) { done(failed(1400, "无效的 file 参数")); return; }

        const Bot::Target target{p->scene, p->id};
        auto self = shared_from_this();
        auto uploaded = [self, target, uploadFile, done](media::Upload upload) {
            if (upload.fileInfo.empty()) {
                const auto reason = upload.reason.empty() ? upload.error : upload.reason;
                done(failed(1200, "上传文件失败：" + reason));
                return;
            }
            if (!uploadFile) {
                done(ok({{"file_id", upload.fileInfo}}));
                return;
            }
            const std::string fileInfo = upload.fileInfo;
            self->bot_->sendMedia(target, fileInfo, std::string(), std::string(), json(), [done, fileInfo](json result) {
                if (!result.value("ok", false)) {
                    done(failed(1200, result.value("message", std::string("发送文件失败"))));
                    return;
                }
                done(ok({{"file_id", fileInfo}}));
            });
        };

        if (src->source == onebot::OutMedia::Source::url) {
            bot_->uploadUrl(target, media::kFile, src->ref, std::move(uploaded));
            return;
        }
        std::string bytes, fileName = name;
        if (src->source == onebot::OutMedia::Source::base64) bytes = stream::base64Decode(src->ref);
        else if (!readLocalOrCachedMedia(src->ref, bytes, fileName)) {
            done(failed(1200, "读取本地文件失败：" + src->ref)); return;
        }
        if (bytes.empty()) { done(failed(1200, "文件内容为空")); return; }
        if (bytes.size() > media::kHardLimitBytes) { done(failed(1200, "文件超过官方 200MB 上限")); return; }
        bot_->uploadBytes(target, media::kFile, fileName, std::move(bytes), std::move(uploaded));
    }

    json getFileAction(const json& params, bool isRecord) {
        std::string target;
        if (params.contains("file") && params["file"].is_string()) target = params["file"].get<std::string>();
        if (target.empty() && params.contains("file_id") && params["file_id"].is_string()) target = params["file_id"].get<std::string>();
        std::string outFormat;
        if (isRecord) {
            if (!params.contains("out_format") || !params["out_format"].is_string() || params["out_format"].get_ref<const std::string&>().empty())
                return failed(1400, "Key: out_format, Message: Expected string");
            outFormat = params["out_format"].get<std::string>();
            if (!stream::isValidAudioOutFormat(outFormat))
                return failed(1200, "转换失败 out_format 字段可能格式不正确");
        }
        std::string err;
        auto resolved = stream_.resolveFile(target, err);
        if (!resolved) return failed(1200, err.empty() ? "file not found" : err);

        std::filesystem::path finalPath = resolved->localPath;
        if (isRecord) {
            const auto alt = std::filesystem::path(resolved->localPath.string() + "." + outFormat);
            std::error_code ec;
            if (std::filesystem::is_regular_file(alt, ec)) finalPath = alt;
        }
        json res{
            {"file", utf8(finalPath)},
            {"url", resolved->url.empty() ? utf8(finalPath) : resolved->url},
            {"file_size", std::to_string(resolved->fileSize)},
            {"file_name", resolved->fileName}
        };
        if (isRecord) {
            std::ifstream in(finalPath, std::ios::binary);
            if (in) {
                std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                res["base64"] = stream::base64Encode(bytes);
            }
        }
        return ok(std::move(res));
    }

    static std::map<std::string, std::string> parseDownloadHeaders(const json& params) {
        std::map<std::string, std::string> headers;
        if (!params.contains("headers") || params["headers"].is_null()) return headers;
        std::vector<std::string> items;
        if (params["headers"].is_string()) {
            const auto& raw = params["headers"].get_ref<const std::string&>();
            std::size_t p = 0;
            while (p < raw.size()) {
                const auto eol = raw.find_first_of("\r\n", p);
                const auto line = raw.substr(p, eol == std::string::npos ? std::string::npos : eol - p);
                if (!line.empty()) items.push_back(line);
                if (eol == std::string::npos) break;
                p = eol + 1;
            }
        } else if (params["headers"].is_array()) {
            for (const auto& el : params["headers"]) if (el.is_string()) items.push_back(el.get<std::string>());
        }
        for (const auto& item : items) {
            const auto eq = item.find('=');
            if (eq != std::string::npos) {
                headers[onebot::trimSpaces(item.substr(0, eq))] = onebot::trimSpaces(item.substr(eq + 1));
            } else if (const auto colon = item.find(':'); colon != std::string::npos) {
                headers[onebot::trimSpaces(item.substr(0, colon))] = onebot::trimSpaces(item.substr(colon + 1));
            }
        }
        return headers;
    }

    json downloadFileAction(const json& params) {
        std::optional<std::string> b64, url, name;
        if (params.contains("base64") && params["base64"].is_string()) b64 = params["base64"].get<std::string>();
        if (params.contains("url") && params["url"].is_string()) url = params["url"].get<std::string>();
        if (params.contains("name") && params["name"].is_string()) name = params["name"].get<std::string>();
        const auto headers = parseDownloadHeaders(params);
        std::string err;
        auto saved = stream_.downloadToTemp(b64, url, name, headers, err);
        if (!saved) return failed(1200, err.empty() ? "下载失败" : err);
        return ok({{"file", utf8(*saved)}});
    }

    // ── 系统 / 频道 / 生命周期动作 ───────────────────────────

    void getGuildList(Done done) {
        if (!bot_->online()) { done(okVoid()); return; }
        bot_->call(drogon::Get, "/users/@me/guilds", json::object(), [done](json r) {
            if (r.value("ok", false)) done(ok(r.value("data", json::array())));
            else done(okVoid());
        }, 5.0);
    }

    void handleRestart(Done done) {
        if (!hooks_.restart) { done(failed(1200, "当前运行环境不支持进程重启")); return; }
        if (!hooks_.restart()) { done(failed(1200, "进程重启失败")); return; }
        done(okVoid());
    }

    void handleExit(Done done) {
        if (!hooks_.exit) { done(failed(1200, "当前运行环境不支持退出进程")); return; }
        if (!hooks_.exit()) { done(failed(1200, "退出进程失败")); return; }
        done(okVoid());
    }

    // ── CatOfficial 扩展动作 ─────────────────────────────────

    /// 扩展动作：把当前号码（或 OpenID）绑定到真实 QQ 号 / 群号。
    json bindIdentity(const json& params) {
        const auto kind = params.value("type", std::string("user")) == "group" ? Kind::group : Kind::user;
        std::string openId = protocol::text(params, "openid");
        if (openId.empty()) {
            const auto current = onebot::number(params.value(kind == Kind::group ? "group_id" : "user_id", json()));
            if (current) openId = store_->openId(kind, *current);
        }
        const auto qq = onebot::number(params.value("qq", json()));
        if (openId.empty() || !qq) return failed(1400, "需要 openid 或现有的 user_id / group_id，以及 qq");
        if (!store_->bind(kind, openId, *qq)) return failed(1200, "号码已对应另一个 OpenID");
        return ok({{"openid", openId}, {kind == Kind::group ? "group_id" : "user_id", *qq}});
    }

    /// 扩展动作：查数字 ID 对应的 OpenID。
    json officialId(const json& params) {
        const bool group = params.contains("group_id");
        const auto n = onebot::number(params.value(group ? "group_id" : "user_id", json()));
        const auto openId = n ? store_->openId(group ? Kind::group : Kind::user, *n) : std::string();
        if (openId.empty()) return failed(1400, "未知的号码");
        return ok({{"openid", openId}, {"bound", store_->bound(group ? Kind::group : Kind::user, openId)}});
    }

    /// 扩展动作：直接调用开放平台接口，供需要官方专有能力的应用使用。
    void callOfficial(const json& params, Done done) {
        const auto method = params.value("method", std::string("GET"));
        const auto path = params.value("path", std::string());
        if (path.empty() || path[0] != '/') { done(failed(1400, "path 必须以 / 开头")); return; }
        const auto m = method == "POST" ? drogon::Post : method == "PUT" ? drogon::Put : method == "PATCH" ? drogon::Patch
            : method == "DELETE" ? drogon::Delete : drogon::Get;
        bot_->call(m, path, params.value("body", json::object()), [done](json r) {
            done(r.value("ok", false) ? ok(r["data"]) : failed(1200, r.value("message", std::string("调用失败"))));
        });
    }

    BotConfig config_;
    std::shared_ptr<Store> store_;
    Logger log_;
    Hooks hooks_;
    stream::StreamManager stream_;
    mutable std::mutex nameMu_;
    std::string name_ = config_.name;
    bool autoAck_ = config_.autoAckInteractions;
    bool verifyImages_ = config_.forceVerifyImageResource;
    std::shared_ptr<Bot> bot_;
    std::mutex errorMu_;
    std::string lastError_;
    std::mutex infoMu_;
    std::map<std::string, std::time_t> infoFetched_;
    std::mutex stateMu_;
    std::map<std::string, GroupState> states_;   // 群 OpenID → 机器人在群里的状态（stateMu_）

    /// 调用方持有 stateMu_。第一次用到时从库里读回上次的快照。
    GroupState& groupState(const std::string& groupOpenId) {
        auto [it, fresh] = states_.try_emplace(groupOpenId);
        if (fresh) {
            const auto saved = json::parse(store_->groupInfo(groupOpenId).botState, nullptr, false);
            if (saved.is_object()) it->second.snapshot = saved;
        }
        return it->second;
    }
    void saveGroupState(const std::string& groupOpenId, const GroupState& state) {
        store_->rememberBotState(groupOpenId, protocol::text(state.snapshot, "member_role"), state.snapshot.dump());
    }
    std::atomic<uint64_t> received_{0}, sent_{0};
};

}  // namespace catofficial::app
