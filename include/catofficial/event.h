#pragma once

// 官方机器人事件的中性解析：把 Gateway / Webhook 送来的 (t, d, id) 整理成与上层框架
// 无关的结构。这里只做协议层面能确定的事：认出场景、发送者与目标、去掉指向本机器人的
// @ 标记、算出去重键、标出可用于被动回复的会话。名称缓存、权限、上层事件类型由调用方
// 按自己的模型处理。

#include "protocol.h"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <vector>

namespace catofficial::event {
using json = nlohmann::json;

enum class Scene { none, direct, group, channel };   // 单聊 / 群 / 频道

struct Mention {
    std::string id;     // member_openid / user_openid / id
    bool self = false;  // 指向本机器人
    json raw;
};

struct Nudge {
    std::string recipientId, action;
    bool toSelf = false;
};

struct MessageEvent {
    std::string type;              // 原始事件名，如 GROUP_AT_MESSAGE_CREATE
    std::string eventId;           // 外层事件 ID
    std::string id;                // 消息 ID；没有时用事件 ID
    Scene scene = Scene::none;
    bool atSelf = false;           // GROUP_AT_MESSAGE_CREATE 只投递给被 @ 的机器人
    int64_t time = 0;
    json author = json::object();
    std::string senderId;
    std::string targetId;          // 单聊为对方 OpenID，群为 group_openid，频道为 channel_id
    std::string groupId;           // 群消息附带的 group_id（若有）
    std::string guildId, channelId;
    std::string role;              // member / admin / owner，其余值丢弃
    std::string groupName;
    std::string username;          // 发送者昵称（author.username）
    std::string memberNickname;    // 群消息：发送者的群昵称（author.member_nickname）
    std::string avatar;            // 发送者头像（author.avatar）
    std::string unionGroupOpenId;  // 群消息：union_group_openid（绑定了第三方应用时才有效）
    std::string content;           // 群消息已去掉指向本机器人的 <@…> 与首尾空白
    std::vector<Mention> mentions; // 群消息的 mentions，按原顺序
    std::optional<Nudge> nudge;    // 104：发起人仍用 senderId，展示文案不得当成指令。
    std::string quotedMessageId;   // message_reference.message_id（旧格式）
    /// 本消息的引用索引（message_scene.ext 的 msg_idx，形如 REFIDX_…）。
    /// 引用回复时官方按它指认消息，机器人自己发的消息则在发送响应的 ext_info.ref_idx 里。
    std::string messageIndex;
    std::string quotedIndex;       // 被引用消息的索引（ref_msg_idx）
    json quoted = json::object();  // 被引用消息的内容（msg_elements 第一项），可能为空
    std::string dedupKey;          // 为空表示不去重
    json data;                     // 原始 d
};

struct Notice {
    std::string type, eventId;
    int64_t time = 0;
    std::string groupId, userId, operatorId;
    std::string messageId;                         // PUBLIC_MESSAGE_DELETE 等撤回事件的原消息 ID
    /// 本事件的 ID 可在 5 分钟内代替 msg_id 做被动回复的会话；replyTarget 为空表示不可用。
    Scene replyScene = Scene::none;
    std::string replyTarget;
    std::string joinRequestId, comment;            // GROUP_JOIN_REQUEST
    std::string interactionId;                     // INTERACTION_CREATE
    int interactionType = 0;
    json interactionData = json::object();
    std::string interactionScene;
    std::string guildId, channelId;                // GUILD_* / CHANNEL_*
    std::string username, unionOpenId, groupName;  // 事件携带的名称
    std::string unionGroupOpenId;                  // 入群、退群、成员增减等群事件的 union_group_openid
    std::string dedupKey;
    json data;
};

inline bool isMessage(const std::string& type) {
    return type == "C2C_MESSAGE_CREATE" || type == "GROUP_AT_MESSAGE_CREATE"
        || type == "GROUP_MESSAGE_CREATE" || type == "AT_MESSAGE_CREATE";
}

inline std::string trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

inline void eraseMention(std::string& content, const std::string& who) {
    if (who.empty()) return;
    for (const std::string& token : {"<@" + who + ">", "<@!" + who + ">"}) {
        std::size_t pos = 0;
        while ((pos = content.find(token, pos)) != std::string::npos) content.erase(pos, token.size());
    }
}

/// 解析消息事件；不是消息事件时返回空。selfId 是 READY 给出的机器人 ID。
inline std::optional<MessageEvent> parseMessage(const std::string& type, const json& d, const std::string& eventId,
                                                const std::string& selfId, const std::string& appId) {
    using protocol::text;
    if (!isMessage(type) || !d.is_object()) return std::nullopt;
    MessageEvent e;
    e.type = type; e.eventId = eventId; e.data = d;
    e.id = text(d, "id");
    if (e.id.empty()) e.id = eventId;
    e.time = protocol::eventTime(d, std::time(nullptr));
    e.author = protocol::object(d, "author");
    const bool direct = type == "C2C_MESSAGE_CREATE";
    if (d.contains("message_type") && protocol::asInteger(d.at("message_type")) == 104) {
        const auto nudge = protocol::object(d, "nudge");
        const auto from = protocol::object(nudge, "from");
        const auto to = protocol::object(nudge, "to");
        const auto key = direct ? "user_openid" : "member_openid";
        const auto openId = [key](const json& u) {
            auto id = protocol::text(u, key);
            return id.empty() ? protocol::text(u, "id") : id;
        };
        const auto actor = openId(from), recipient = openId(to), author = openId(e.author);
        if (type == "AT_MESSAGE_CREATE" || text(d, "id").empty() || actor.empty() || recipient.empty()
            || (!author.empty() && actor != author) || actor == selfId || actor == recipient
            || (from.contains("is_you") && from.at("is_you") == true)
            || (!direct && text(d, "group_openid").empty())) return std::nullopt;
        // 群成员 OpenID 可与登录 ID 不同。私聊只有对方和当前机器人。
        const bool toSelf = to.contains("is_you") ? to.at("is_you") == true : direct || recipient == selfId;
        if (direct && !toSelf) return std::nullopt;
        e.nudge = Nudge{recipient, text(nudge, "action"), toSelf};
        for (const char* field : {"username", "member_nickname", "union_openid"})
            if (text(e.author, field).empty() && !text(from, field).empty()) e.author[field] = from.at(field);
        e.author[key] = actor;
    }
    e.username = text(e.author, "username");
    e.avatar = text(e.author, "avatar");
    if (!e.nudge) e.content = text(d, "content");
    e.messageIndex = protocol::sceneValue(d, "msg_idx");
    e.quotedIndex = protocol::sceneValue(d, "ref_msg_idx");
    if (d.contains("msg_elements") && d["msg_elements"].is_array()) {
        for (const auto& element : d["msg_elements"]) {
            if (!element.is_object()) continue;
            if (e.quotedIndex.empty() || protocol::text(element, "msg_idx") == e.quotedIndex) { e.quoted = element; break; }
        }
    }
    if (d.contains("message_reference") && d["message_reference"].is_object())
        e.quotedMessageId = text(d["message_reference"], "message_id");

    if (type == "C2C_MESSAGE_CREATE") {
        e.scene = Scene::direct;
        e.senderId = text(e.author, "user_openid");
        if (e.senderId.empty()) e.senderId = text(e.author, "id");
        e.targetId = e.senderId;
    } else if (type == "AT_MESSAGE_CREATE") {
        e.scene = Scene::channel;
        e.senderId = text(e.author, "id");
        e.guildId = text(d, "guild_id");
        e.channelId = text(d, "channel_id");
        e.targetId = e.channelId;
    } else {
        e.scene = Scene::group;
        e.atSelf = type == "GROUP_AT_MESSAGE_CREATE";
        e.senderId = text(e.author, "member_openid");
        if (e.senderId.empty()) e.senderId = text(e.author, "id");
        e.targetId = text(d, "group_openid");
        e.groupId = text(d, "group_id");
        e.groupName = text(d, "group_name");
        e.memberNickname = text(e.author, "member_nickname");
        e.unionGroupOpenId = text(d, "union_group_openid");
        const auto role = text(e.author, "member_role");
        if (role == "member" || role == "admin" || role == "owner") e.role = role;
        // 官方正文会保留 <@OpenID>；若不移除，命令前缀不在首位，例如「@机器人 .r」会被
        // 当作普通文本。只剥离明确指向本机器人的标记。
        if (d.contains("mentions") && d["mentions"].is_array()) {
            for (const auto& mention : d["mentions"]) {
                if (!mention.is_object()) continue;
                Mention m;
                m.raw = mention;
                m.id = text(mention, "member_openid");
                if (m.id.empty()) m.id = text(mention, "user_openid");
                if (m.id.empty()) m.id = text(mention, "id");
                auto botApp = text(mention, "bot_appid");
                if (botApp.empty()) botApp = text(mention, "bot_app_id");
                m.self = mention.value("is_you", false) || m.id == selfId || m.id == appId || botApp == appId;
                if (m.self) { eraseMention(e.content, m.id); eraseMention(e.content, selfId); eraseMention(e.content, appId); }
                e.mentions.push_back(std::move(m));
            }
        }
        // 有些 GROUP_AT_MESSAGE_CREATE 载荷不带 mentions，只能安全地移除正文最前的一个
        // @ 标记；事件类型本身已证明它指向当前机器人。
        if (e.atSelf) {
            const auto begin = e.content.find_first_not_of(" \t\r\n");
            if (begin != std::string::npos && e.content.compare(begin, 2, "<@") == 0) {
                const auto end = e.content.find('>', begin + 2);
                if (end != std::string::npos) e.content.erase(begin, end - begin + 1);
            }
        }
        e.content = trim(e.content);
    }

    // 重连与 Webhook 重投都会重复送达同一条消息。
    const auto providerId = text(d, "id");
    if (!providerId.empty()) {
        std::string target = text(d, type == "AT_MESSAGE_CREATE" ? "channel_id" : "group_openid");
        if (type == "C2C_MESSAGE_CREATE") target = e.targetId;
        // 两种群事件可投递同一次戳一戳，按会话和平台消息 ID 去重。
        const auto kind = e.nudge && !direct ? "GROUP_NUDGE" : type;
        e.dedupKey = appId + '\x1f' + kind + '\x1f' + target + '\x1f' + providerId;
        if (!e.nudge) e.dedupKey += '\x1f' + e.messageIndex;
    }
    return e;
}

inline bool isGroupStateChange(const std::string& type) {
    return type == "GROUP_BOT_PROACTIVE_MSG_CHANGE" || type == "GROUP_BOT_RECV_SCOPE_CHANGE"
        || type == "GROUP_MEMBER_ROLE_CHANGE" || type == "GROUP_BOT_PERMISSION_CHANGE";
}

/// 解析消息以外的事件（入群、退群、好友、成员变动、主动消息开关、加群申请、互动、
/// 订阅状态、频道事件）。未知类型只填通用字段。
inline Notice parseNotice(const std::string& type, const json& data, const std::string& eventId,
                          const std::string& selfId, const std::string& appId) {
    using protocol::text;
    Notice n;
    n.type = type; n.eventId = eventId; n.data = data;
    n.time = protocol::eventTime(data, std::time(nullptr));
    auto replyTo = [&n](Scene scene, const std::string& target) { n.replyScene = scene; n.replyTarget = target; };

    if (type == "GROUP_ADD_ROBOT" || type == "GROUP_DEL_ROBOT") {
        n.groupId = text(data, "group_openid");
        n.userId = selfId;
        n.operatorId = text(data, "op_member_openid");
        if (type == "GROUP_ADD_ROBOT") replyTo(Scene::group, n.groupId);
    } else if (type == "FRIEND_ADD" || type == "FRIEND_DEL") {
        n.userId = text(data, "openid");
        if (type == "FRIEND_ADD") replyTo(Scene::direct, n.userId);
    } else if (type == "GROUP_MEMBER_ADD" || type == "GROUP_MEMBER_REMOVE") {
        n.groupId = text(data, "group_openid");
        n.userId = text(data, "member_openid");
        n.operatorId = text(data, "op_member_openid");
    } else if (type == "PUBLIC_MESSAGE_DELETE") {
        const auto msg = protocol::object(data, "message");
        const auto msgAuthor = protocol::object(msg, "author");
        const auto opUser = protocol::object(data, "op_user");
        n.messageId = text(msg, "id");
        if (n.messageId.empty()) n.messageId = text(data, "message_id");
        if (n.messageId.empty()) n.messageId = text(data, "id");
        n.groupId = text(msg, "group_openid");
        if (n.groupId.empty()) n.groupId = text(data, "group_openid");
        n.guildId = text(msg, "guild_id");
        if (n.guildId.empty()) n.guildId = text(data, "guild_id");
        n.channelId = text(msg, "channel_id");
        if (n.channelId.empty()) n.channelId = text(data, "channel_id");
        n.userId = text(msgAuthor, "member_openid");
        if (n.userId.empty()) n.userId = text(msgAuthor, "id");
        if (n.userId.empty()) n.userId = text(data, "member_openid");
        if (n.userId.empty()) n.userId = text(data, "user_id");
        n.operatorId = text(opUser, "member_openid");
        if (n.operatorId.empty()) n.operatorId = text(opUser, "id");
        if (n.operatorId.empty()) n.operatorId = text(data, "op_member_openid");
        if (n.operatorId.empty()) n.operatorId = n.userId;
    } else if (isGroupStateChange(type)) {
        n.groupId = text(data, "group_openid");
        n.operatorId = text(data, "op_member_openid");
        n.userId = text(data, type == "GROUP_MEMBER_ROLE_CHANGE" ? "member_openid" : "bot_openid");
        if (!eventId.empty()) n.dedupKey = appId + '\x1f' + type + '\x1f' + n.groupId + '\x1f' + eventId;
        // 2026-12-18：旧开关事件已下线。用接收范围变更的外层事件 ID 回复。
        if (type == "GROUP_BOT_RECV_SCOPE_CHANGE") replyTo(Scene::group, n.groupId);
    } else if (type == "GROUP_JOIN_REQUEST") {
        n.groupId = text(data, "group_openid");
        n.userId = text(data, "member_openid");
        n.operatorId = text(data, "invited_by");
        n.joinRequestId = text(data, "join_request_id");
        const auto verify = protocol::object(data, "verify_info");
        n.comment = text(verify, "verify_message");
        if (n.comment.empty() && verify.contains("review_qa_list") && verify["review_qa_list"].is_array()) {
            for (const auto& qa : verify["review_qa_list"]) {
                if (!n.comment.empty()) n.comment += '\n';
                n.comment += text(qa, "question") + "：" + text(qa, "answer");
            }
        }
    } else if (type == "C2C_MSG_RECEIVE" || type == "C2C_MSG_REJECT") {
        n.userId = text(data, "openid");
        if (type == "C2C_MSG_RECEIVE") replyTo(Scene::direct, n.userId);
    } else if (type == "INTERACTION_CREATE") {
        n.groupId = text(data, "group_openid");
        n.userId = text(data, n.groupId.empty() ? "user_openid" : "group_member_openid");
        const auto details = protocol::object(data, "data"), resolved = protocol::object(details, "resolved");
        if (n.userId.empty()) n.userId = text(resolved, "user_id");
        n.interactionType = protocol::integer(data, "type", protocol::integer(details, "type"));
        n.interactionId = text(data, "id");
        n.interactionData = details;
        n.interactionScene = text(data, "scene");
        n.guildId = text(data, "guild_id");
        n.channelId = text(data, "channel_id");
        if (!n.interactionId.empty()) {
            n.dedupKey = appId + '\x1f' + type + '\x1f' + n.interactionId;
            // 被动回复用外层事件 ID，不是 d.id（互动回调 ID），也不是 button_data。
            if (n.interactionType == 11 || n.interactionType == 12) {
                const auto target = n.groupId.empty() ? n.userId : n.groupId;
                if (!target.empty()) replyTo(n.groupId.empty() ? Scene::direct : Scene::group, target);
            }
        }
    } else if (type == "SUBSCRIBE_MESSAGE_STATUS") {
        n.groupId = text(data, "group_openid");
        n.userId = text(data, "openid");
    } else if (type.rfind("GUILD_", 0) == 0 || type.rfind("CHANNEL_", 0) == 0) {
        n.userId = text(data, "op_user_id");
        n.guildId = type.rfind("GUILD_", 0) == 0 ? text(data, "id") : text(data, "guild_id");
        if (type.rfind("CHANNEL_", 0) == 0) n.channelId = text(data, "id");
    }

    const auto author = protocol::object(data, "author");
    n.username = text(author, "username");
    if (n.username.empty()) n.username = text(data, "username");
    n.unionOpenId = text(author, "union_openid");
    n.groupName = text(data, "group_name");
    n.unionGroupOpenId = text(data, "union_group_openid");
    return n;
}

}  // namespace catofficial::event
