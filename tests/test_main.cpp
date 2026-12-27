// CatOfficial 单元测试：不连网，只测转换、存储与事件分派。

#include "../app/bind.h"
#include "../app/config.h"
#include "../app/json5.h"
#include "../app/onebot.h"
#include "../app/options.h"
#include "../app/relay.h"
#include "../app/replies.h"
#include "../app/server.h"
#include "../app/store.h"
#include "../app/stream.h"
#include "../app/update/update_service.h"
#include "../app/platform/update_schedule.h"
#include "../app/platform/instance_guard.h"
#include "../app/files/file_store.h"
#include "../app/terminal/pty.h"
#include "../app/terminal/terminal.h"

#include <catofficial/bot.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <filesystem>
#include <functional>
#include <iostream>
#include <string>
#include <vector>
#include <map>
#include <thread>
#include <atomic>
#include <mutex>

namespace {

int failures = 0, checks = 0;
#define CHECK(cond) do { ++checks; if (!(cond)) { ++failures; std::cerr << __FILE__ << ":" << __LINE__ << ": CHECK(" #cond ") 失败\n"; } } while (0)
#define CHECK_EQ(a, b) do { ++checks; const auto va = (a); const auto vb = (b); if (!(va == vb)) { ++failures; \
    std::cerr << __FILE__ << ":" << __LINE__ << ": " #a " == " #b " 失败：" << va << " != " << vb << "\n"; } } while (0)

std::vector<std::pair<std::string, std::function<void()>>>& tests() { static std::vector<std::pair<std::string, std::function<void()>>> t; return t; }
struct Register { Register(const char* name, std::function<void()> fn) { tests().emplace_back(name, std::move(fn)); } };
#define TEST(name) void name(); Register reg_##name(#name, name); void name()

using json = nlohmann::json;
using namespace catofficial;
using namespace catofficial::app;

std::filesystem::path tempDb(const std::string& name) {
    auto p = std::filesystem::temp_directory_path() / ("catofficial-test-" + name + ".db");
    std::error_code ec;
    for (const char* suffix : {"", "-wal", "-shm"}) std::filesystem::remove(p.string() + suffix, ec);
    return p;
}

TEST(CqRoundTripKeepsSpecialCharacters) {
    const auto segments = onebot::parseCq("a&#91;b&#93; [CQ:at,qq=123] [CQ:image,file=https://x/y?a=1&#44;2]");
    CHECK_EQ(segments.size(), std::size_t(4));
    CHECK_EQ(segments[0]["data"]["text"].get<std::string>(), std::string("a[b] "));
    CHECK_EQ(segments[1]["type"].get<std::string>(), std::string("at"));
    CHECK_EQ(segments[1]["data"]["qq"].get<std::string>(), std::string("123"));
    CHECK_EQ(segments[3]["data"]["file"].get<std::string>(), std::string("https://x/y?a=1,2"));
    CHECK_EQ(onebot::toCq(segments), std::string("a&#91;b&#93; [CQ:at,qq=123] [CQ:image,file=https://x/y?a=1&#44;2]"));
    CHECK_EQ(onebot::parseCq("[CQ:broken").size(), std::size_t(1));
}

TEST(GroupAtMessageBecomesAtSelfPlusText) {
    const json d{{"id", "m1"}, {"content", "<@BOTID> .r 3d6 <@USERB>"}, {"group_openid", "G1"},
                 {"author", {{"member_openid", "USERA"}}},
                 {"mentions", json::array({json{{"member_openid", "BOTID"}, {"is_you", true}}, json{{"member_openid", "USERB"}}})}};
    auto e = event::parseMessage("GROUP_AT_MESSAGE_CREATE", d, "ev1", "BOTID", "APP");
    CHECK(e.has_value());
    onebot::Resolver r;
    r.user = [](const std::string& id) { return id == "USERB" ? int64_t(2000000000002) : int64_t(2000000000001); };
    const auto segs = onebot::incomingSegments(*e, 12345, r);
    CHECK_EQ(segs.size(), std::size_t(3));
    CHECK_EQ(segs[0]["type"].get<std::string>(), std::string("at"));
    CHECK_EQ(segs[0]["data"]["qq"].get<std::string>(), std::string("12345"));
    CHECK_EQ(segs[1]["data"]["text"].get<std::string>(), std::string(".r 3d6 "));
    CHECK_EQ(segs[2]["data"]["qq"].get<std::string>(), std::string("2000000000002"));
}

TEST(AttachmentsAndQuotesBecomeSegments) {
    const json d{{"id", "m2"}, {"content", "看图"}, {"author", {{"user_openid", "U"}}},
                 {"message_scene", {{"ext", json::array({"ref_msg_idx=REFIDX_OLD", "msg_idx=REFIDX_NEW"})}}},
                 {"msg_elements", json::array({json{{"msg_idx", "REFIDX_OLD"}, {"content", "pong"}}})},
                 {"attachments", json::array({json{{"content_type", "image/png"}, {"url", "multimedia.nt.qq.com/a.png"}},
                                              json{{"content_type", "voice"}, {"url", "https://v/x.silk"}, {"voice_wav_url", "https://v/x.wav"}}})}};
    auto e = event::parseMessage("C2C_MESSAGE_CREATE", d, "ev2", "BOT", "APP");
    CHECK(e.has_value());
    onebot::Resolver r;
    r.user = [](const std::string&) { return int64_t(2000000000001); };
    r.quoted = [](const event::MessageEvent& q) -> std::optional<int64_t> {
        if (q.quotedIndex == "REFIDX_OLD" && q.quoted.value("content", std::string()) == "pong") return 42;
        return std::nullopt;
    };
    CHECK_EQ(e->messageIndex, std::string("REFIDX_NEW"));
    const auto segs = onebot::incomingSegments(*e, 1, r);
    CHECK_EQ(segs.size(), std::size_t(4));
    CHECK_EQ(segs[0]["type"].get<std::string>(), std::string("reply"));
    CHECK_EQ(segs[0]["data"]["id"].get<std::string>(), std::string("42"));
    CHECK_EQ(segs[1]["data"]["text"].get<std::string>(), std::string("看图"));
    CHECK_EQ(segs[2]["type"].get<std::string>(), std::string("image"));
    CHECK_EQ(segs[2]["data"]["url"].get<std::string>(), std::string("https://multimedia.nt.qq.com/a.png"));
    CHECK_EQ(segs[3]["type"].get<std::string>(), std::string("record"));
    CHECK_EQ(segs[3]["data"]["url"].get<std::string>(), std::string("https://v/x.wav"));
}

TEST(OutgoingPlanResolvesMentionsRepliesAndMedia) {
    onebot::OutResolver r;
    r.user = [](int64_t n) { return n == 2000000000002 ? std::string("USERB") : std::string(); };
    const auto segs = onebot::parseCq("[CQ:reply,id=42][CQ:at,qq=2000000000002] 你好[CQ:at,qq=999][CQ:image,file=base64://aGk=][CQ:image,file=file:///C:/a.png][CQ:face,id=1][CQ:poke,qq=1]");
    const auto p = onebot::plan(segs, true, r);
    CHECK_EQ(p.replyId, int64_t(42));
    CHECK_EQ(p.text, std::string("<@USERB> 你好@999"));
    CHECK_EQ(p.media.size(), std::size_t(2));
    CHECK(p.media[0].source == onebot::OutMedia::Source::base64);
    CHECK_EQ(p.media[0].ref, std::string("aGk="));
    CHECK(p.media[1].source == onebot::OutMedia::Source::path);
    CHECK_EQ(p.media[1].ref, std::string("C:/a.png"));
    CHECK_EQ(p.skipped.size(), std::size_t(2));
    // 私聊里没有 @。
    CHECK_EQ(onebot::plan(onebot::parseCq("[CQ:at,qq=2000000000002]hi"), false, r).text, std::string("hi"));
}

TEST(StoreAllocatesStableNumbersAndHonoursBindings) {
    const auto path = tempDb("store");
    {
        Store s(utf8(path));
        const auto a = s.number(Kind::user, "OPENA");
        const auto b = s.number(Kind::user, "OPENB");
        const auto g = s.number(Kind::group, "GROUP");
        CHECK_EQ(a, Store::kUserBase + 1);
        CHECK_EQ(b, Store::kUserBase + 2);
        CHECK_EQ(g, Store::kGroupBase + 1);
        CHECK_EQ(s.number(Kind::user, "OPENA"), a);
        CHECK_EQ(s.openId(Kind::user, b), std::string("OPENB"));
        CHECK(s.bind(Kind::user, "OPENA", 123456));
        CHECK_EQ(s.number(Kind::user, "OPENA"), int64_t(123456));
        CHECK(!s.bind(Kind::user, "OPENB", 123456));
        CHECK(s.bound(Kind::user, "OPENA"));
        // 绑定不影响后续分配。
        CHECK_EQ(s.number(Kind::user, "OPENC"), Store::kUserBase + 3);
        // 号码最大的用户绑定后，空出的号码也不会发给新用户；解绑的人拿新号码。
        CHECK(s.bind(Kind::user, "OPENC", 222333));
        CHECK_EQ(s.number(Kind::user, "OPEND"), Store::kUserBase + 4);
        CHECK_EQ(s.unbind(Kind::user, "OPENC"), Store::kUserBase + 5);

        Store::Message m;
        m.officialId = "OFF1"; m.scene = 2; m.peer = "GROUP"; m.sender = "OPENA"; m.time = 100;
        m.message = json::array({onebot::text("hi")});
        const auto id = s.rememberMessage(m);
        CHECK(s.messageById(id).has_value());
        CHECK_EQ(s.messageByOfficialId("OFF1")->id, id);
        s.pruneMessages(200);
        CHECK(!s.messageById(id).has_value());
    }
    Store again(utf8(path));
    CHECK_EQ(again.number(Kind::user, "OPENB"), Store::kUserBase + 2);
}

TEST(WebhookValidationIsNotASigningOracle) {
    const std::string secret = "DG5g3B4j9X2KOErG";
    const std::string official = "87befc99c42c651b3aac0278e71ada338433ae26fcb24307bdc5ad38c1adc2d01bcfcadc0842edac85e85205028a1132afe09280305f13aa6909ffc2d652c706";
    int calls = 0;
    const webhook::Dispatch dispatch = [&](const std::string&, const json&, const std::string&) { ++calls; };

    // 官方文档向量照旧通过。
    CHECK_EQ(webhook::validationSignature(secret, "1725442341", "Arq0D5A61EgUu4OxUvOp"), official);
    const auto ok = webhook::handle(secret, "", "",
        R"({"d":{"plain_token":"Arq0D5A61EgUu4OxUvOp","event_ts":"1725442341"},"op":13})", dispatch);
    CHECK_EQ(ok.status, 200);
    CHECK_EQ(json::parse(ok.body).value("signature", std::string()), official);

    // 攻击：把伪造的 C2C 消息事件当 plain_token、时间戳当 event_ts 送去地址验证换签名，
    // 再带着 X-Signature-Timestamp 与这个签名推送同一段 JSON。
    const std::string forged = json{{"id", "evil"}, {"op", 0}, {"t", "C2C_MESSAGE_CREATE"},
        {"d", {{"id", "m1"}, {"content", ".master"}, {"author", {{"user_openid", "希亞"}}}}}}.dump();
    const std::string ts = "1725442341";
    // 同一把密钥对 ts + forged 的签名确实能通过推送验签，所以地址验证绝不能替它签。
    CHECK(webhook::verify(secret, ts, forged, webhook::sign(secret, ts + forged)));
    const auto oracle = webhook::handle(secret, "", "",
        json{{"op", 13}, {"d", {{"plain_token", forged}, {"event_ts", ts}}}}.dump(), dispatch);
    CHECK_EQ(oracle.status, 400);
    CHECK(oracle.body.empty());
    CHECK(webhook::validationSignature(secret, ts, forged).empty());
    std::string stolen;
    if (!oracle.body.empty()) stolen = json::parse(oracle.body).value("signature", std::string());
    CHECK_EQ(webhook::handle(secret, ts, stolen, forged, dispatch).status, 401);
    CHECK_EQ(calls, 0);

    // 其他拼法同样拒签：时间戳带上 JSON 开头、超长 token、非字串字段。
    const auto reject = [&](const json& d) { return webhook::handle(secret, "", "", json{{"op", 13}, {"d", d}}.dump(), dispatch).status; };
    CHECK_EQ(reject({{"plain_token", "abc"}, {"event_ts", "1725442341{"}}), 400);
    CHECK_EQ(reject({{"plain_token", "abc"}, {"event_ts", "123456789012345678901"}}), 400);
    CHECK_EQ(reject({{"plain_token", std::string(129, 'a')}, {"event_ts", ts}}), 400);
    CHECK_EQ(reject({{"plain_token", "a b"}, {"event_ts", ts}}), 400);
    CHECK_EQ(reject({{"plain_token", json::object()}, {"event_ts", ts}}), 400);
    CHECK_EQ(reject({{"plain_token", "abc"}, {"event_ts", 1725442341}}), 400);
    CHECK_EQ(reject({{"plain_token", std::string(128, '-')}, {"event_ts", "12345678901234567890"}}), 200);
    CHECK_EQ(calls, 0);
}

// 2026-12-05 一台 DiceNext 续期令牌时 QQ 回了 HTTP 200 + 错误码，旧代码直接抛
// 「key 'access_token' not found」且不再重试，令牌两小时后过期，之后每次重连都被拒。
TEST(TokenReplyErrorsAreReadableAndNotThrown) {
    using session_rules::parseTokenReply;
    const auto ok = parseTokenReply(200, R"({"access_token":"T","expires_in":"7200"})");
    CHECK_EQ(ok.token, std::string("T"));
    CHECK_EQ(ok.expiresIn, 7200);
    CHECK(ok.error.empty());
    CHECK_EQ(parseTokenReply(200, R"({"access_token":"T","expires_in":3600})").expiresIn, 3600);

    const auto rejected = parseTokenReply(200, R"({"code":100016,"message":"invalid appid or secret"})");
    CHECK(rejected.token.empty());
    CHECK(rejected.error.find("100016") != std::string::npos);
    CHECK(rejected.error.find("invalid appid or secret") != std::string::npos);

    CHECK(parseTokenReply(502, "<html>bad gateway</html>").error.find("502") != std::string::npos);
    CHECK(parseTokenReply(500, R"({"access_token":"T"})").token.empty());
    CHECK(!parseTokenReply(200, R"({"access_token":""})").error.empty());
}

TEST(TokenAndReconnectRetriesBackOff) {
    using namespace session_rules;
    CHECK_EQ(tokenRetrySeconds(1), 30);
    CHECK_EQ(tokenRetrySeconds(2), 60);
    CHECK_EQ(tokenRetrySeconds(4), 240);
    CHECK_EQ(tokenRetrySeconds(5), 600);
    CHECK_EQ(tokenRetrySeconds(50), 600);
    CHECK_EQ(reconnectSeconds(1), 5);
    CHECK_EQ(reconnectSeconds(2), 5);
    CHECK_EQ(reconnectSeconds(3), 10);
    CHECK_EQ(reconnectSeconds(5), 40);
    CHECK_EQ(reconnectSeconds(100), 60);
    CHECK(reportReconnect(1));
    CHECK(!reportReconnect(2));
    CHECK(reportReconnect(3));
    CHECK(!reportReconnect(4));
    CHECK(reportReconnect(20));
}

TEST(GatewayCloseCodesFollowTheOfficialTable) {
    using namespace session_rules;
    CHECK(closeAction(0) == CloseAction::resume);
    CHECK(closeAction(4009) == CloseAction::resume);
    CHECK(closeAction(4008) == CloseAction::resume);
    CHECK(closeAction(4006) == CloseAction::identify);
    CHECK(closeAction(4007) == CloseAction::identify);
    CHECK(closeAction(4004) == CloseAction::identify);
    CHECK(closeAction(4905) == CloseAction::identify);
    CHECK(closeAction(4914) == CloseAction::stop);
    CHECK(closeAction(4915) == CloseAction::stop);
    CHECK(closeAction(4014) == CloseAction::stop);
    CHECK(closeReason(4915).find("封禁") != std::string::npos);
    CHECK(closeReason(4014).find("intents") != std::string::npos);
}

TEST(UpgradeRejectionKeepsTheStatusLine) {
    CHECK_EQ(GatewaySocket::upgradeFailure("HTTP/1.1 403 Forbidden\r\nServer: x\r\n\r\n"), std::string("HTTP/1.1 403 Forbidden"));
    CHECK_EQ(GatewaySocket::upgradeFailure(""), std::string("握手时连接被关闭"));
    CHECK_EQ(GatewaySocket::upgradeFailure(std::string(300, 'x')).size(), std::size_t(120));
}

TEST(ReceiveScopeUsesOuterEventForGroupReplies) {
    const json data{{"group_openid","room"},{"op_member_openid","op"},{"recv_msg_setting","mention_and_context"}};
    auto notice = event::parseNotice("GROUP_BOT_RECV_SCOPE_CHANGE", data, "new", "bot", "app");
    CHECK(notice.replyScene == event::Scene::group);
    CHECK_EQ(notice.replyTarget, std::string("room"));
    CHECK_EQ(notice.eventId, std::string("new"));
    CHECK(!notice.dedupKey.empty());
    for (const auto* old : {"GROUP_MSG_RECEIVE","GROUP_MSG_REJECT","GROUP_DEL_ROBOT","GROUP_BOT_PERMISSION_CHANGE"})
        CHECK(event::parseNotice(old, data, "old", "bot", "app").replyTarget.empty());
}

TEST(SuggestPromptSegmentsKeepOrderAndRejectWrongScene) {
    auto plan = onebot::plan(onebot::parseCq("结果[CQ:suggest_prompt,text=.r][CQ:suggest_prompt,text=.help]"), false, {});
    CHECK_EQ(plan.suggestions.size(), size_t(2));
    CHECK_EQ(plan.suggestions.at(1).at("text").get<std::string>(), std::string(".help"));
    json body{{"msg_type",0},{"content",plan.text},{"suggest_prompt",plan.suggestions}};
    CHECK(protocol::validateSuggestions(body, true, false).empty());
    CHECK(!protocol::validateSuggestions(body, false, false).empty());
    CHECK(!protocol::validateSuggestions(body, true, true).empty());
    body["input_state"] = 20;
    CHECK(protocol::validateSuggestions(body, true, true).empty());
}

TEST(PlatformRetryNeedsAnExplicitCodeAndStableMessageIdentity) {
    using api::Retry;
    const std::string path = "/v2/users/u/messages";
    const json body{{"msg_id","m"},{"msg_seq",1}};
    CHECK(api::retryFor(40011027,drogon::Post,path,body,0,false) == Retry::refresh);
    CHECK(api::retryFor(40011027,drogon::Post,path,body,1,true) == Retry::stop);
    for (auto code : {0, 40054004, 40034145, 40054013, 40034105, 40034005, 49999999, 60000000})
        CHECK(api::retryFor(code,drogon::Post,path,body,0,false) == Retry::stop);
    CHECK(api::retryFor(50000000,drogon::Post,path,body,0,false) == Retry::backoff);
    CHECK(api::retryFor(59999999,drogon::Get,"/users/@me",{},1,false) == Retry::backoff);
    CHECK(api::retryFor(50000001,drogon::Post,path,body,2,false) == Retry::stop);
    CHECK(api::retryFor(50000001,drogon::Post,path,{},0,false) == Retry::stop);
    CHECK(api::retryFor(50000001,drogon::Post,path,{{"msg_id","m"}},0,false) == Retry::stop);
    CHECK(api::retryFor(50000001,drogon::Post,"/v2/menu",body,0,false) == Retry::stop);
}

TEST(BotDeduplicatesAndRemembersPassiveEvents) {
    int messages = 0, notices = 0;
    Bot::Handlers h;
    h.message = [&](const event::MessageEvent&) { ++messages; };
    h.notice = [&](const event::Notice&) { ++notices; };
    auto bot = Bot::create(Bot::Options{"APP", "SECRET"}, h);
    bot->setIdentityForTest("BOT", "3889000000");
    const json d{{"id", "m1"}, {"content", "hi"}, {"author", {{"user_openid", "U"}}}};
    bot->dispatch("C2C_MESSAGE_CREATE", d, "e1");
    bot->dispatch("C2C_MESSAGE_CREATE", d, "e1");
    CHECK_EQ(messages, 1);
    bot->dispatch("FRIEND_ADD", json{{"openid", "U2"}}, "e2");
    CHECK_EQ(notices, 1);
}

TEST(RelayEmitsOneBotMessageEvents) {
    const auto path = tempDb("relay");
    auto store = std::make_shared<Store>(utf8(path));
    BotConfig cfg; cfg.id = "b1"; cfg.name = "测试"; cfg.appId = "APP"; cfg.appSecret = "SECRET";
    std::vector<json> events;
    Relay::Hooks hooks;
    hooks.emit = [&](const json& e) { events.push_back(e); };
    auto relay = std::make_shared<Relay>(cfg, store, nullptr, hooks);
    relay->init();
    relay->bot()->setIdentityForTest("BOT", "3889000000");
    relay->bot()->dispatch("GROUP_AT_MESSAGE_CREATE",
        json{{"id", "gm1"}, {"content", " .r"}, {"group_openid", "G1"}, {"author", {{"member_openid", "U1"}, {"member_role", "admin"}}}}, "e1");
    CHECK_EQ(events.size(), std::size_t(1));
    const auto& e = events[0];
    CHECK_EQ(e["post_type"].get<std::string>(), std::string("message"));
    CHECK_EQ(e["message_type"].get<std::string>(), std::string("group"));
    CHECK_EQ(e["self_id"].get<int64_t>(), int64_t(3889000000));
    CHECK_EQ(e["group_id"].get<int64_t>(), Store::kGroupBase + 1);
    CHECK_EQ(e["user_id"].get<int64_t>(), Store::kUserBase + 1);
    CHECK_EQ(e["raw_message"].get<std::string>(), std::string("[CQ:at,qq=3889000000].r"));
    CHECK_EQ(e["sender"]["role"].get<std::string>(), std::string("admin"));
    CHECK_EQ(e["sender"]["avatar"].get<std::string>(), std::string("https://q.qlogo.cn/qqapp/APP/U1/640"));

    // get_msg 能按 message_id 取回。
    json got;
    relay->handle("get_msg", json{{"message_id", e["message_id"]}}, [&](json r) { got = r; });
    CHECK_EQ(got["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(got["data"]["group_id"].get<int64_t>(), Store::kGroupBase + 1);

    // 引用一条没见过的消息：按事件带来的内容补一条索引，reply 段与 get_msg 照样可用。
    relay->bot()->dispatch("GROUP_MESSAGE_CREATE", json{{"id", "gm2"}, {"content", "引用"}, {"group_openid", "G1"},
        {"author", {{"member_openid", "U1"}}},
        {"message_scene", {{"ext", json::array({"ref_msg_idx=REFIDX_UNSEEN", "msg_idx=REFIDX_GM2"})}}},
        {"msg_elements", json::array({json{{"msg_idx", "REFIDX_UNSEEN"}, {"content", "很久以前的话"}}})}}, "e3");
    CHECK_EQ(events.size(), std::size_t(2));
    CHECK_EQ(events[1]["message"][0]["type"].get<std::string>(), std::string("reply"));
    const auto quotedId = std::stoll(events[1]["message"][0]["data"]["id"].get<std::string>());
    relay->handle("get_msg", json{{"message_id", quotedId}}, [&](json r) { got = r; });
    CHECK_EQ(got["data"]["raw_message"].get<std::string>(), std::string("很久以前的话"));
    // 再次引用同一条，不会重复补。
    relay->bot()->dispatch("GROUP_MESSAGE_CREATE", json{{"id", "gm3"}, {"content", "再引用"}, {"group_openid", "G1"},
        {"author", {{"member_openid", "U1"}}},
        {"message_scene", {{"ext", json::array({"ref_msg_idx=REFIDX_UNSEEN", "msg_idx=REFIDX_GM3"})}}},
        {"msg_elements", json::array({json{{"msg_idx", "REFIDX_UNSEEN"}, {"content", "很久以前的话"}}})}}, "e4");
    CHECK_EQ(events[2]["message"][0]["data"]["id"].get<std::string>(), std::to_string(quotedId));
    // 引用机器人自己发过的消息：引用索引与发送时拿到的不同，按内容对上原消息。
    Store::Message sent;
    sent.officialId = "BOTMSG"; sent.refIdx = "REFIDX_SENT_A"; sent.scene = static_cast<int>(event::Scene::group);
    sent.peer = "G1"; sent.time = 100; sent.self = true; sent.message = json::array({onebot::text("pong")});
    const auto sentId = store->rememberMessage(sent);
    relay->bot()->dispatch("GROUP_MESSAGE_CREATE", json{{"id", "gm4"}, {"content", "引用"}, {"group_openid", "G1"},
        {"author", {{"member_openid", "U1"}}},
        {"message_scene", {{"ext", json::array({"ref_msg_idx=REFIDX_SENT_B", "msg_idx=REFIDX_GM4"})}}},
        {"msg_elements", json::array({json{{"msg_idx", "REFIDX_SENT_B"}, {"content", "pong"}}})}}, "e5");
    CHECK_EQ(events[3]["message"][0]["data"]["id"].get<std::string>(), std::to_string(sentId));
    events.erase(events.begin() + 1, events.end());

    // 不支持的动作照 OneBot 惯例返回 1404。
    relay->handle("send_like", json::object(), [&](json r) { got = r; });
    CHECK_EQ(got["retcode"].get<int>(), 1404);

    relay->bot()->dispatch("GROUP_JOIN_REQUEST", json{{"group_openid", "G1"}, {"member_openid", "U9"}, {"join_request_id", "R1"},
        {"verify_info", {{"verify_message", "我是希亚"}}}}, "e2");
    CHECK_EQ(events.size(), std::size_t(2));
    CHECK_EQ(events[1]["post_type"].get<std::string>(), std::string("request"));
    CHECK_EQ(events[1]["flag"].get<std::string>(), std::string("G1|U9|R1"));
    CHECK_EQ(events[1]["comment"].get<std::string>(), std::string("我是希亚"));
}

TEST(OfficialNudgesBecomeOneBotPokeNotices) {
    const auto path = tempDb("nudges");
    auto store = std::make_shared<Store>(utf8(path));
    BotConfig cfg; cfg.id = "b1"; cfg.appId = "APP"; cfg.appSecret = "SECRET";
    std::vector<json> events;
    Relay::Hooks hooks;
    hooks.emit = [&](const json& e) { events.push_back(e); };
    auto relay = std::make_shared<Relay>(cfg, store, nullptr, hooks);
    relay->init();
    auto bot = relay->bot();
    bot->setIdentityForTest("BOT", "3889000000");
    json group = {{"id", "gm"}, {"message_type", 104}, {"content", ".r"}, {"group_openid", "G"},
                  {"author", {{"member_openid", "U"}}},
                  {"nudge", {{"from", {{"member_openid", "U"}, {"username", "小华"}}},
                             {"to", {{"member_openid", "BOT_MEMBER"}, {"is_you", true}}}, {"action", "戳一戳"}}}};
    bot->dispatch("GROUP_AT_MESSAGE_CREATE", group, "ev1");
    group["message_scene"] = {{"ext", {"msg_idx=other"}}};
    bot->dispatch("GROUP_MESSAGE_CREATE", group, "ev2");
    CHECK_EQ(events.size(), std::size_t(1));
    CHECK(events.at(0)["post_type"] == "notice");
    CHECK(events[0]["notice_type"] == "notify");
    CHECK(events[0]["sub_type"] == "poke");
    CHECK(events[0]["target_id"] == 3889000000LL);
    CHECK(events[0]["user_id"] == store->number(Kind::user, "U"));
    CHECK(events[0]["group_id"] == store->number(Kind::group, "G"));
    CHECK(!events[0].contains("raw_message"));
    group["id"] = "other";
    group["nudge"]["to"] = {{"id", "OTHER"}, {"is_you", false}};
    bot->dispatch("GROUP_MESSAGE_CREATE", group, "ev3");
    CHECK(events.at(1)["target_id"] == store->number(Kind::user, "OTHER"));
    const json direct = {{"id", "dm"}, {"message_type", 104}, {"nudge", {
        {"from", {{"user_openid", "F"}}}, {"to", {{"user_openid", "BOT_OPENID"}}}}}};
    bot->dispatch("C2C_MESSAGE_CREATE", direct, "ev4");
    CHECK(events.at(2)["target_id"] == events[2]["self_id"]);
    CHECK(events[2]["user_id"] == store->number(Kind::user, "F"));
    CHECK(!events[2].contains("group_id"));
    bot->dispatch("C2C_MESSAGE_CREATE", {{"message_type", 104}, {"content", ".r"}}, "ev5");
    CHECK_EQ(events.size(), std::size_t(3));
}

TEST(GroupStateEventsBecomeAdminNoticesAndPersist) {
    const auto path = tempDb("groupstate");
    auto store = std::make_shared<Store>(utf8(path));
    BotConfig cfg; cfg.id = "b1"; cfg.appId = "APP"; cfg.appSecret = "SECRET";
    std::vector<json> events;
    Relay::Hooks hooks;
    hooks.emit = [&](const json& e) { events.push_back(e); };
    auto relay = std::make_shared<Relay>(cfg, store, nullptr, hooks);
    relay->init();
    relay->bot()->setIdentityForTest("BOT", "3889000000");
    const auto usersBefore = store->number(Kind::user, "PROBE");
    // 被设为管理员：OneBot group_admin set，user_id 是机器人自己，带权限快照。
    relay->bot()->dispatch("GROUP_MEMBER_ROLE_CHANGE", json{{"timestamp", 100}, {"group_openid", "G1"}, {"member_openid", "BOTMEMBER"},
        {"op_member_openid", "OWNER"}, {"member_role", "admin"}, {"previous_member_role", "member"},
        {"admin_permissions", json::array({json{{"permission", "remove_member"}, {"group_authorized", true}},
                                            json{{"permission", "recall_others_message"}, {"group_authorized", false}}})}}, "r1");
    CHECK_EQ(events.size(), std::size_t(1));
    CHECK_EQ(events[0]["notice_type"].get<std::string>(), std::string("group_admin"));
    CHECK_EQ(events[0]["sub_type"].get<std::string>(), std::string("set"));
    CHECK_EQ(events[0]["user_id"].get<int64_t>(), int64_t(3889000000));
    CHECK_EQ(events[0]["bot_state"]["member_role"].get<std::string>(), std::string("admin"));
    // 群主再授权撤回：扩展通知，快照随之更新并写进库里。
    relay->bot()->dispatch("GROUP_BOT_PERMISSION_CHANGE", json{{"timestamp", 101}, {"group_openid", "G1"}, {"bot_openid", "BOTMEMBER"},
        {"changes", json::array({json{{"permission", "recall_others_message"}, {"enabled", true}}})}}, "r2");
    CHECK_EQ(events.size(), std::size_t(2));
    CHECK_EQ(events[1]["notice_type"].get<std::string>(), std::string("qq_official"));
    CHECK_EQ(events[1]["sub_type"].get<std::string>(), std::string("group_bot_permission_change"));
    CHECK_EQ(events[1]["user_id"].get<int64_t>(), int64_t(3889000000));
    GroupState saved;
    saved.snapshot = json::parse(store->groupInfo("G1").botState);
    CHECK(saved.authorized("recall_others_message"));
    CHECK(saved.authorized("remove_member"));
    CHECK_EQ(store->groupInfo("G1").botRole, std::string("admin"));
    // 机器人自己的成员 OpenID 不占用户号码（操作者 OWNER 占一个）。
    CHECK_EQ(store->number(Kind::user, "PROBE2"), usersBefore + 2);
    // 取消管理员：group_admin unset，权限清空。
    relay->bot()->dispatch("GROUP_MEMBER_ROLE_CHANGE", json{{"timestamp", 102}, {"group_openid", "G1"}, {"member_openid", "BOTMEMBER"},
        {"member_role", "member"}, {"previous_member_role", "admin"}}, "r3");
    CHECK_EQ(events[2]["sub_type"].get<std::string>(), std::string("unset"));
    saved.snapshot = json::parse(store->groupInfo("G1").botState);
    CHECK(!saved.authorized("remove_member"));

    // 群主：群资料给出 owner_openid 后，成员角色与 get_group_info 都认得。
    store->rememberMember("G1", "OWNER", "member");
    store->rememberMember("G1", "U1", "owner");
    Store::GroupInfo info; info.memberCount = 42; info.owner = "OWNER";
    store->rememberGroupInfo("G1", info);
    CHECK_EQ(store->member("G1", "OWNER")->role, std::string("owner"));
    CHECK_EQ(store->member("G1", "U1")->role, std::string("member"));
    json got;
    relay->handle("get_group_info", json{{"group_id", store->number(Kind::group, "G1")}}, [&](json r) { got = r; });
    CHECK_EQ(got["data"]["member_count"].get<int64_t>(), int64_t(42));
    CHECK_EQ(got["data"]["owner_id"].get<int64_t>(), store->number(Kind::user, "OWNER"));
    CHECK_EQ(store->groupInfo("G1").botRole, std::string("member"));
}

TEST(GroupRepliesShareFiftySequenceNumbers) {
    PassiveReplies passive;
    for (int i = 1; i <= 50; ++i) CHECK_EQ(passive.reserveGroupSeq("M"), i);
    CHECK_EQ(passive.reserveGroupSeq("M"), 0);
    CHECK_EQ(passive.reserveGroupSeq("N"), 1);
    passive.exhaustGroup("N");
    CHECK_EQ(passive.reserveGroupSeq("N"), 0);
    CHECK(Bot::replyExhausted(json{{"error_code", 40034128}}));
    CHECK(Bot::replyExhausted(json{{"error_code", 304103}}));
    CHECK(!Bot::replyExhausted(json{{"error_code", 40034001}}));
}

TEST(OldConfigMigratesToBotsAndConnections) {
    const auto old = json::parse(R"({"bot":{"app_id":"A","app_secret":"S"},"onebot":{"access_token":"T","message_format":"string",
        "servers":[{"type":"http","host":"127.0.0.1","port":5700}],"http_post":[{"url":"http://x/","secret":"K"}],
        "ws_reverse":[{"url":"ws://y/ws"}]}})");
    const auto c = parseConfig(old);
    CHECK_EQ(c.bots.size(), std::size_t(1));
    CHECK_EQ(c.bots[0].appId, std::string("A"));
    CHECK_EQ(c.connections.size(), std::size_t(3));
    CHECK_EQ(c.connections[0].type, std::string("http_server"));
    CHECK_EQ(c.connections[0].token, std::string("T"));
    CHECK_EQ(c.connections[1].token, std::string("K"));
    CHECK_EQ(c.connections[2].type, std::string("ws_client"));
    CHECK_EQ(c.connections[2].messageFormat, std::string("string"));
    CHECK_EQ(c.webuiPort, uint16_t(18082));
}

TEST(RenamingABotDoesNotNeedReconnect) {
    BotConfig a; a.id = "b"; a.name = "甲"; a.appId = "A"; a.appSecret = "S";
    BotConfig b = a; b.name = "乙"; b.autoAckInteractions = false;
    CHECK(a.sameConnection(b));
    b.appSecret = "S2";
    CHECK(!a.sameConnection(b));
    const auto c = parseConfig(json::parse(R"({"bots":[{"id":"x","type":"onebot","url":"ws://127.0.0.1:3001"},{"id":"y","type":"onebot","port":6801}],
        "webhook":{"path":"/webhook/qqbot","standalone":false,"port":8443},"smtp":{"owner_email":"a@b.c"}})"));
    CHECK_EQ(c.bots[0].connection, std::string("forward"));
    CHECK_EQ(c.bots[1].connection, std::string("reverse"));
    CHECK(!c.webhookStandalone);
    CHECK_EQ(c.smtp.notifyEmails.size(), std::size_t(1));
}

TEST(ConfigRejectsDuplicatePortsAndBadUrls) {
    bool threw = false;
    try { parseConfig(json::parse(R"({"connections":[{"id":"a","type":"ws_server","port":6700},{"id":"b","type":"http_server","port":6700}]})")); }
    catch (const std::exception&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { parseConfig(json::parse(R"({"bots":[{"id":"x","type":"onebot","url":"http://nope"}]})")); }
    catch (const std::exception&) { threw = true; }
    CHECK(threw);
}

TEST(BindCommandPairsOfficialAndLegacySides) {
    const auto path = tempDb("bind");
    auto store = std::make_shared<Store>(utf8(path));
    BindConfig cfg; cfg.groupConfirmUsers = 2;
    auto service = std::make_shared<BindService>(cfg, store, nullptr, nullptr);
    service->setLegacyAvailable(true);
    CHECK(service->parse(".bind 暗号").has_value());
    CHECK(service->parse("\xE3\x80\x82" "BIND 暗号").has_value());
    CHECK(!service->parse(".binder").has_value());

    auto official = [](const std::string& user, const std::string& text) {
        return *event::parseMessage("GROUP_MESSAGE_CREATE", json{{"id", "m-" + user + text}, {"content", text}, {"group_openid", "GOPEN"},
            {"author", {{"member_openid", user}}}}, "e", "BOT", "APP");
    };
    std::vector<std::string> replies;
    auto reply = [&](const std::string& t) { replies.push_back(t); };

    // 普通成员：用户绑定，群还差一票。
    CHECK(service->onOfficial("b", official("U1", ".bind 甲乙丙"), reply));
    service->onLegacy(LegacyMessage{"legacy", 778899, 123456, "member", ".bind 甲乙丙"});
    CHECK_EQ(store->number(Kind::user, "U1"), int64_t(123456));
    CHECK(!store->bound(Kind::group, "GOPEN"));
    CHECK_EQ(replies.size(), std::size_t(1));
    CHECK(replies[0].find("还需要 1 位") != std::string::npos);

    // 第二位成员（原机器人那边先到）：够票，群关联。
    service->onLegacy(LegacyMessage{"legacy", 778899, 654321, "member", ".bind 丁戊"});
    CHECK(service->onOfficial("b", official("U2", ".bind 丁戊"), reply));
    CHECK_EQ(store->number(Kind::user, "U2"), int64_t(654321));
    CHECK_EQ(store->number(Kind::group, "GOPEN"), int64_t(778899));

    // 同一暗号同一侧出现两次：作废并提示。
    replies.clear();
    CHECK(service->onOfficial("b", official("U3", ".bind 撞了"), reply));
    CHECK(service->onOfficial("b", official("U4", ".bind 撞了"), reply));
    CHECK_EQ(replies.size(), std::size_t(2));
    CHECK(replies[0].find("同一个暗号") != std::string::npos);

    // 状态与解绑。
    replies.clear();
    CHECK(service->onOfficial("b", official("U1", ".bind status"), reply));
    CHECK(replies.back().find("12**56") != std::string::npos);
    CHECK(service->onOfficial("b", official("U1", ".bind remove"), reply));
    CHECK(!store->bound(Kind::user, "U1"));
    // 普通消息不拦截。
    CHECK(!service->onOfficial("b", official("U1", "你好"), reply));
}

TEST(CustomRepliesMatchRenderAndKeepBuiltin) {
    const auto file = std::filesystem::temp_directory_path() / "catofficial-test-replies.json";
    std::error_code ec;
    std::filesystem::remove(file, ec);
    ReplyService service(file);
    // 第一次载入时补上自带的状态规则。
    CHECK_EQ(service.rules().size(), std::size_t(1));
    CHECK(service.rules()[0].builtin);
    ReplyInput in{"bot1", true, "G1", "#co"};
    auto m = service.match(in);
    CHECK(m.has_value());
    ReplyVariables vars{{"version", "0.1.0"}, {"platform", "Windows 11"}, {"uptime", "1天2小时3分钟"}};
    CHECK_EQ(service.render(m->result, vars, m->captures), std::string("CatOfficial 状态\n版本：0.1.0\n平台：Windows 11\n运行时长：1天2小时3分钟"));
    in.text = "#co 多余";
    CHECK(!service.match(in).has_value());   // 完全匹配

    // 正则、捕获组、优先级与范围。
    auto rule = parseReplyRule(json{{"name", "掷骰"}, {"priority", 200}, {"scope", "private"},
                                    {"conditions", json::array({json{{"type", "regex"}, {"content", "^roll (\\d+)$"}}})},
                                    {"results", json::array({"你掷出了 {$1}，{a|a}"})}});
    service.save(rule);
    ReplyInput dm{"bot1", false, "U1", "roll 42"};
    m = service.match(dm);
    CHECK(m.has_value());
    CHECK_EQ(service.render(m->result, {}, m->captures), std::string("你掷出了 42，a"));
    dm.group = true;
    CHECK(!service.match(dm).has_value());   // 只在私聊生效

    // 冷却：同一会话第二次不回，试一试（dryRun）不受影响。
    auto cooled = parseReplyRule(json{{"conditions", json::array({json{{"type", "search"}, {"content", "早"}}})},
                                      {"results", json::array({"早安"})}, {"cooldown_sec", 60}});
    service.save(cooled);
    ReplyInput hi{"bot1", true, "G9", "大家早"};
    CHECK(service.match(hi).has_value());
    CHECK(!service.match(hi).has_value());
    CHECK(service.match(hi, true).has_value());

    // 自带规则不能删，可以恢复默认；规则会写进文件。
    {
        bool threw = false;
        try { service.remove("builtin-status"); } catch (const std::exception&) { threw = true; }
        CHECK(threw);
    }
    ReplyService reloaded(file);
    CHECK_EQ(reloaded.rules().size(), std::size_t(3));
    bool badRegex = false;
    try { parseReplyRule(json{{"conditions", json::array({json{{"type", "regex"}, {"content", "("}}})}, {"results", json::array({"x"})}}); }
    catch (const std::exception&) { badRegex = true; }
    CHECK(badRegex);
}

TEST(MessageQueryFiltersAndSearches) {
    auto store = std::make_shared<Store>(tempDb("query").string());
    auto add = [&](const std::string& bot, int scene, const std::string& peer, const std::string& sender, int64_t time, const std::string& text) {
        Store::Message m;
        m.bot = bot; m.scene = scene; m.peer = peer; m.sender = sender; m.time = time; m.self = sender.empty();
        m.message = json::array({onebot::text(text)});
        store->rememberMessage(m);
    };
    add("b1", 2, "G1", "U1", 100, "你好 \"世界\"");
    add("b1", 2, "G1", "U2", 200, "掷骰 .r");
    add("b1", 1, "U1", "U1", 300, "私聊一句");
    add("b2", 1, "U3", "", 400, "机器人发的");
    Store::MessageQuery q;
    auto [all, total] = store->queryMessages(q);
    CHECK_EQ(total, int64_t(4));
    CHECK_EQ(all.front().time, int64_t(400));   // 默认新的在前
    q.ascending = true;
    CHECK_EQ(store->queryMessages(q).first.front().time, int64_t(100));
    q = {}; q.scene = 1;
    CHECK_EQ(store->queryMessages(q).second, int64_t(2));
    q = {}; q.text = "\"世界\"";
    CHECK_EQ(store->queryMessages(q).second, int64_t(1));
    q = {}; q.text = "%";
    CHECK_EQ(store->queryMessages(q).second, int64_t(0));
    q = {}; q.sender = "U1";
    CHECK_EQ(store->queryMessages(q).second, int64_t(2));
    q = {}; q.sender = "@self";
    CHECK_EQ(store->queryMessages(q).second, int64_t(1));
    q = {}; q.from = 150; q.to = 350;
    CHECK_EQ(store->queryMessages(q).second, int64_t(2));
    q = {}; q.bot = "b2";
    CHECK_EQ(store->queryMessages(q).second, int64_t(1));
    q = {}; q.peer = "G1"; q.limit = 1; q.offset = 1;
    auto page = store->queryMessages(q);
    CHECK_EQ(page.second, int64_t(2));
    CHECK_EQ(page.first.size(), std::size_t(1));
    const auto conversations = store->conversations("", 10);
    CHECK_EQ(conversations.size(), std::size_t(3));
    CHECK_EQ(conversations.front().peer, std::string("U3"));
    CHECK_EQ(store->conversations("b1", 10).size(), std::size_t(2));
    CHECK_EQ(store->conversationMessages("G1", 0, 0, 10).size(), std::size_t(2));
}

TEST(GroupMessageCarriesMemberNicknameAndAtAll) {
    const json d{{"id", "m9"}, {"content", "<@all> 开会了"}, {"group_openid", "G1"}, {"union_group_openid", "UG1"},
                 {"author", {{"member_openid", "U1"}, {"username", "希亚"}, {"member_nickname", "群里的希亚"}, {"avatar", "https://a/b"}}}};
    auto e = event::parseMessage("GROUP_MESSAGE_CREATE", d, "ev9", "BOT", "APP");
    CHECK(e.has_value());
    CHECK_EQ(e->memberNickname, std::string("群里的希亚"));
    CHECK_EQ(e->username, std::string("希亚"));
    CHECK_EQ(e->avatar, std::string("https://a/b"));
    CHECK_EQ(e->unionGroupOpenId, std::string("UG1"));
    onebot::Resolver r;
    r.user = [](const std::string&) { return int64_t(2000000000001); };
    const auto segs = onebot::incomingSegments(*e, 0, r);
    CHECK_EQ(segs[0]["type"].get<std::string>(), std::string("at"));
    CHECK_EQ(segs[0]["data"]["qq"].get<std::string>(), std::string("all"));
}

TEST(MastersMustNameABot) {
    auto c = parseConfig(json{{"masters", json::array({json{{"bot_id", ""}, {"openid", "X"}}, json{{"bot_id", "b1"}, {"openid", "Y"}}})}});
    CHECK_EQ(c.masters.size(), std::size_t(1));
    CHECK(c.isMaster("b1", "Y"));
    CHECK(!c.isMaster("b2", "Y"));
    CHECK(!c.isMaster("b1", "X"));
    CHECK_EQ(c.messageRetentionDays, 365);
    CHECK_EQ(c.imageCacheDays, 7);
}

TEST(TrayTextIsTrimmedAndLimited) {
    auto c = parseConfig(json::object());
    CHECK(c.trayStartHidden);
    CHECK_EQ(c.trayText, std::string());
    c = parseConfig(json{{"tray", json{{"text", "  希亚的官机  "}, {"start_hidden", false}}}});
    CHECK_EQ(c.trayText, std::string("希亚的官机"));
    CHECK(!c.trayStartHidden);
    CHECK_EQ(tray_settings::tooltip("", 18082), std::string("CatOfficial(18082)"));
    bool threw = false;
    try { parseConfig(json{{"tray", json{{"text", "一二三四五六七八九十十一"}}}}); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { parseConfig(json{{"tray", json{{"text", "a\nb"}}}}); } catch (const std::exception&) { threw = true; }
    CHECK(threw);
}

TEST(UpdateManifestIsValidatedStrictly) {
    namespace up = update;
    const std::string sha(64, 'a');
    json manifest{{"schema", 1}, {"repository", "DiceZone/CatOfficial"}, {"tag", "v0.1.0-beta.3"}, {"version", "0.1.0"}, {"build", 3},
                  {"release_notes", "### 新功能\n- 在线更新"},
                  {"assets", json::array({json{{"os", "windows"}, {"arch", "amd64"}, {"name", "CatOfficial-0.1.0-beta.3-windows-amd64.zip"}, {"sha256", sha}, {"size", 100}},
                                          json{{"os", "linux"}, {"arch", "arm64"}, {"name", "CatOfficial-0.1.0-beta.3-linux-arm64.tar.gz"}, {"sha256", sha}, {"size", 100}}})}};
    up::ReleaseManifest parsed;
    std::string error;
    CHECK(up::parseReleaseManifest(manifest.dump(), parsed, error));
    CHECK_EQ(parsed.build, 3);
    CHECK_EQ(parsed.releaseUrl, std::string("https://github.com/DiceZone/CatOfficial/releases/tag/v0.1.0-beta.3"));
    CHECK(up::selectAsset(parsed, "windows", "amd64") != nullptr);
    CHECK(up::selectAsset(parsed, "macos", "arm64") == nullptr);

    auto bad = manifest; bad["repository"] = "someone/else";
    CHECK(!up::parseReleaseManifest(bad.dump(), parsed, error));
    bad = manifest; bad["tag"] = "v0.1.0-beta.4";               // 标签与构建号对不上
    CHECK(!up::parseReleaseManifest(bad.dump(), parsed, error));
    bad = manifest; bad["assets"][0]["name"] = "../evil.zip";
    CHECK(!up::parseReleaseManifest(bad.dump(), parsed, error));
    bad = manifest; bad["assets"][1]["os"] = "windows"; bad["assets"][1]["arch"] = "amd64";   // 同一平台两个包
    CHECK(!up::parseReleaseManifest(bad.dump(), parsed, error));
    bad = manifest; bad["assets"][0]["sha256"] = "xyz";
    CHECK(!up::parseReleaseManifest(bad.dump(), parsed, error));
}

TEST(UpdateVersionsAndArchivePaths) {
    namespace up = update;
    CHECK_EQ(up::compareRelease("0.1.0", 1, "0.1.0", 2), -1);
    CHECK_EQ(up::compareRelease("0.2.0", 0, "0.1.0", 9), 1);
    CHECK_EQ(up::compareRelease("0.1.0", 2, "0.1.0", 2), 0);
    CHECK(up::archiveEntrySafe("CatOfficial-beta/app/catofficial-core.exe"));
    CHECK(!up::archiveEntrySafe("../catofficial.exe"));
    CHECK(!up::archiveEntrySafe("/etc/passwd"));
    CHECK(!up::archiveEntrySafe("C:\\Windows\\x.dll"));
    CHECK(!up::archiveEntrySafe("a/../../b"));
    CHECK_EQ(up::buildMirroredUrl("https://github.com/x", "https://m.example/"), std::string("https://m.example/https://github.com/x"));
    // 2026-11-22 00:00 UTC，服务器在 UTC+8 时 04:00 的下一次安装时间是当天北京时间 04:00。
    const std::int64_t midnight = 1795305600;
    CHECK_EQ(up::nextInstallTime(midnight, 480, "04:00"), midnight + 20 * 3600);
    CHECK(!up::validInstallTime("24:00"));
    CHECK(up::releaseNotesPreview("### 新功能\n\n- **app**：在线更新\n\n## 下载\n| a |").find("下载") == std::string::npos);
}

TEST(WindowsPackageNeedsLauncherCoreAndRuntime) {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("catofficial-pkg-test-" + std::to_string(std::time(nullptr)));
    fs::create_directories(dir / "app");
    fs::create_directories(dir / "web");
    CHECK(!update::missingWindowsPackageComponents(dir).empty());
    for (const char* file : {"catofficial.exe", "app/catofficial-core.exe", "app/msvcp140.dll", "app/vcruntime140.dll", "app/vcruntime140_1.dll", "web/index.html"})
        std::ofstream(dir / file) << "x";
    CHECK(update::missingWindowsPackageComponents(dir).empty());
    fs::remove_all(dir);
}

TEST(PortProbeSeesAnotherListener) {
    // 随便挑一个大概率空闲的端口：没人监听时不算占用。
    CHECK(!portInUse(1, "127.0.0.1"));
}

TEST(FileStoreStaysInsideTheInstallRoot) {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("catofficial-files-" + std::to_string(std::time(nullptr)));
    fs::create_directories(root / "data");
    files::FileStore store(root, false);
    bool threw = false;
    try { store.list("../"); } catch (const files::FileError&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { store.list("/.catofficial"); } catch (const files::FileError&) { threw = true; }
    CHECK(threw);

    store.write("/data/牌堆.json", "{\"a\":1}");
    CHECK_EQ(store.read("/data/牌堆.json"), std::string("{\"a\":1}"));
    const auto listed = store.list("/data");
    CHECK_EQ(listed.size(), std::size_t(1));
    CHECK_EQ(listed[0].name, std::string("牌堆.json"));

    // 删除进回收站，还原回原处；回收站目录本身在列表里看不见
    const auto trashed = store.discard("/data/牌堆.json", false, false, "希亚");
    CHECK(trashed.has_value());
    CHECK(!store.exists("/data/牌堆.json"));
    CHECK_EQ(store.trashList().size(), std::size_t(1));
    for (const auto& e : store.list("/")) CHECK(e.name != ".catofficial");
    store.trashRestore(trashed->id, "希亚", false);
    CHECK(store.exists("/data/牌堆.json"));
    CHECK(store.trashList().empty());

    // 目录非空时不加 recursive 不让删
    threw = false;
    try { store.discard("/data", false, false, "希亚"); } catch (const files::FileError&) { threw = true; }
    CHECK(threw);

    // 打包再解压：中文文件名原样回来
    store.compress({"/data"}, "/备份.zip", false, {});
    CHECK(store.exists("/备份.zip"));
    CHECK_EQ(store.countEntries("/备份.zip"), std::int64_t(2));
    store.extract("/备份.zip", "/restore", "utf8", false, {});
    CHECK_EQ(store.read("/restore/data/牌堆.json"), std::string("{\"a\":1}"));
    // 已存在时不覆盖
    threw = false;
    try { store.extract("/备份.zip", "/restore", "utf8", false, {}); } catch (const files::FileError&) { threw = true; }
    CHECK(threw);
    CHECK_EQ(store.peekConflicts("/备份.zip", "/restore", "utf8", 20).size(), std::size_t(1));

    // 操作记录
    files::OpRecord op;
    op.action = "write";
    op.path = "/data/牌堆.json";
    store.record(op);
    CHECK_EQ(store.readOps(10).size(), std::size_t(1));
    fs::remove_all(root);
}

TEST(FullAccessListsTheWholeMachine) {
    files::FileStore store(std::filesystem::temp_directory_path(), true);
    const auto root = store.list("/");
    CHECK(!root.empty());
#ifdef _WIN32
    // Windows 上根目录列出各个盘，路径写成 /C:/...
    CHECK(std::any_of(root.begin(), root.end(), [](const files::Entry& e) { return e.name == "C:"; }));
    CHECK(!store.list("/C:/").empty());
#else
    CHECK(std::any_of(root.begin(), root.end(), [](const files::Entry& e) { return e.name == "tmp" || e.name == "usr"; }));
#endif
}

TEST(ProgramCommandFindsExecutablesInItsWorkingDirectory) {
    namespace fs = std::filesystem;
    // 实际案例：命令写 DiceDriver.OneBot_1.1.1(16).exe、工作目录 dice-suhui，程序就在那个目录里
    const auto dir = fs::temp_directory_path() / ("catofficial-prog-" + std::to_string(std::time(nullptr))) / "dice-suhui";
    fs::create_directories(dir);
    std::ofstream(dir / "DiceDriver.OneBot_1.1.1(16).exe") << "x";
    const auto resolved = terminal::resolveProgramCommand("DiceDriver.OneBot_1.1.1(16).exe --port 1", dir);
    CHECK(resolved.find(utf8(fs::absolute(dir / "DiceDriver.OneBot_1.1.1(16).exe"))) != std::string::npos);
    CHECK(resolved.size() > 8 && resolved.substr(resolved.size() - 9) == " --port 1");
#ifdef _WIN32
    CHECK(terminal::resolveProgramCommand("DiceDriver.OneBot_1.1.1(16)", dir).find(".exe\"") != std::string::npos);
#endif
    // 不在工作目录里的（java、python 之类）原样交给系统去 PATH 里找
    CHECK_EQ(terminal::resolveProgramCommand("java -jar Dice.jar", dir), std::string("java -jar Dice.jar"));
    fs::remove_all(dir.parent_path());
}

TEST(OptionsComeFromArgumentsOrEnvironment) {
    std::map<std::string, std::string> env;
    auto read = [&env](const char* name) { const auto it = env.find(name); return it == env.end() ? std::string() : it->second; };
    // 默认值
    auto o = parseOptions({}, read);
    CHECK(!o.disableFiles && !o.disableTerminal && !o.disablePrograms && !o.container && !o.filesFullAccess);
    CHECK_EQ(o.maxPrograms, 32);
    CHECK(o.errors.empty());
    // 环境变量注入
    env = {{"CATOFFICIAL_DISABLE_FILES", "1"}, {"CATOFFICIAL_DISABLE_TERMINAL", "true"}, {"CATOFFICIAL_DISABLE_PROGRAMS", "Yes"},
           {"CATOFFICIAL_CONTAINER", "on"}, {"CATOFFICIAL_MAX_PROGRAMS", "4"}, {"CATOFFICIAL_CONFIG", "conf/希亚.json"},
           {"CATOFFICIAL_FILES_FULL_ACCESS", "0"}};
    o = parseOptions({}, read);
    CHECK(o.disableFiles && o.disableTerminal && o.disablePrograms && o.container && !o.filesFullAccess);
    CHECK_EQ(o.maxPrograms, 4);
    CHECK_EQ(o.config, std::string("conf/希亚.json"));
    // 命令行覆盖带值的参数；两种写法都认；开关原样记下，重启时带上
    o = parseOptions({"--max-programs=7", "other.json", "--files-full-access"}, read);
    CHECK_EQ(o.maxPrograms, 7);
    CHECK_EQ(o.config, std::string("other.json"));
    CHECK(o.filesFullAccess);
    CHECK_EQ(o.flags.size(), std::size_t(2));
    o = parseOptions({"--max-programs", "0"}, read);
    CHECK_EQ(o.maxPrograms, 0);
    // 认不出的参数、超出范围的值直接报错
    CHECK(!parseOptions({"--disable-file"}, read).errors.empty());
    CHECK(!parseOptions({"--max-programs=-1"}, read).errors.empty());
    CHECK(!parseOptions({"--max-programs=abc"}, read).errors.empty());
}

TEST(ProgramInstancesLiveUnderDataInstances) {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("catofficial-instances-" + std::to_string(std::time(nullptr)));
    fs::create_directories(root / "data");
    fs::create_directories(root / "dice-suhui");
    std::ofstream(root / "dice-suhui" / "DiceDriver.exe") << "x";
    // 早期版本的 programs.json：数组，实例目录相对于安装目录
    std::ofstream(root / "data" / "programs.json") << R"([{"id":"a1","name":"溯洄","command":"DiceDriver.exe","cwd":"dice-suhui"},
                                                        {"id":"b2","name":"希亚的骰子","command":"x"}])";
    auto store = std::make_shared<files::FileStore>(root, false);
    {
        terminal::ProgramManager manager(root / "data" / "programs.json", root, {}, 32, false, store);
        // 旧目录挪进 data/instances；没填目录的按名称起一个
        CHECK(fs::exists(root / "data" / "instances" / "dice-suhui" / "DiceDriver.exe"));
        CHECK(!fs::exists(root / "dice-suhui"));
        const auto list = manager.list();
        CHECK_EQ(list[1].value("cwd", std::string()), std::string("希亚的骰子"));

        std::string error;
        CHECK(manager.save(json{{"name", "越界"}, {"command", "x"}, {"cwd", "../evil"}}, error).is_null());
        CHECK(manager.save(json{{"name", "越界"}, {"command", "x"}, {"cwd", utf8(fs::temp_directory_path())}}, error).is_null());
        CHECK(error.find("--files-full-access") != std::string::npos);
        CHECK(manager.save(json{{"name", "重名"}, {"command", "x"}, {"cwd", "dice-suhui"}}, error).is_null());   // 已被「溯洄」使用
        const auto created = manager.save(json{{"name", "希亚/测试"}, {"command", "x"}}, error);
        CHECK_EQ(created.value("cwd", std::string()), std::string("希亚_测试"));
        CHECK(fs::is_directory(root / "data" / "instances" / fromUtf8("希亚_测试")));

        // 导入压缩包：外面套的一层 Dice/ 自动去掉，旧目录进回收站
        fs::create_directories(root / "pkg" / "Dice");
        std::ofstream(root / "pkg" / "Dice" / fromUtf8("新文件.txt")) << "new";
        store->compress({"/pkg/Dice"}, "/pkg/dice.zip", false, {});
        CHECK(manager.importArchive("a1", root / "pkg" / "dice.zip", "dice.zip", "utf8", error));
        CHECK(fs::exists(root / "data" / "instances" / "dice-suhui" / fromUtf8("新文件.txt")));
        CHECK(!fs::exists(root / "data" / "instances" / "dice-suhui" / "DiceDriver.exe"));
        CHECK(!store->trashList().empty());
        CHECK(!manager.importArchive("a1", root / "pkg" / "dice.zip", "dice.rar", "utf8", error));

        // 删除时选择连目录一起移进回收站
        CHECK(manager.remove(created.value("id", std::string()), true, error));
        CHECK(!fs::exists(root / "data" / "instances" / fromUtf8("希亚_测试")));
    }
    // 保存后变成 {programs, settings}
    std::ifstream in(root / "data" / "programs.json");
    const auto saved = json::parse(in);
    CHECK(saved.is_object() && saved["programs"].size() == 2);
    CHECK_EQ(saved["settings"].value("log_retention_days", 0), 30);
    in.close();
    fs::remove_all(root);
}

TEST(ProgramLogsPersistAndExpire) {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("catofficial-logs-" + std::to_string(std::time(nullptr)));
    terminal::ProgramLogSettings settings;
    settings.retentionDays = 1;
    {
        terminal::ProgramLog log(dir, [&settings] { return settings; });
        log.append("崩溃前的输出\r\n", std::strlen("崩溃前的输出\r\n"));
        CHECK_EQ(log.list().size(), std::size_t(1));
        CHECK(log.tail(1024).find("崩溃前的输出") != std::string::npos);
        // 过期的旧日志被清掉，正在写的那份留着
        std::ofstream(dir / "2020-01-01.log") << "old";
        fs::last_write_time(dir / "2020-01-01.log", fs::file_time_type::clock::now() - std::chrono::hours(72));
        log.prune();
        CHECK(!fs::exists(dir / "2020-01-01.log"));
        CHECK_EQ(log.list().size(), std::size_t(1));
        CHECK(log.file("../x.log").empty());
    }
    // 重新打开（相当于重启 CatOfficial）后还能读到
    terminal::ProgramLog reopened(dir, [&settings] { return settings; });
    CHECK(reopened.tail(1024).find("崩溃前的输出") != std::string::npos);
    fs::remove_all(dir);
}

TEST(PtyRunsACommandAndReadsItsOutput) {
    terminal::PtyOptions options;
#ifdef _WIN32
    options.commandLine = L"cmd.exe /d /c echo catofficial-pty";
#else
    options.argv = {"/bin/sh", "-c", "echo catofficial-pty"};
#endif
    std::string error;
    auto pty = terminal::Pty::start(options, error);
    CHECK(pty != nullptr);
    if (!pty) return;
    std::string output;
    std::vector<char> buffer(4096);
    for (std::size_t n; (n = pty->read(buffer.data(), buffer.size())) > 0;) output.append(buffer.data(), n);
    CHECK_EQ(pty->wait(), 0);
    CHECK(output.find("catofficial-pty") != std::string::npos);
}

TEST(InteractiveShellSurvivesInput) {
    // 网页终端的 shell 收到按键后必须还活着（曾经：PowerShell 一收到输入就退出）
    terminal::PtyOptions options;
#ifdef _WIN32
    options.commandLine = L"\"" + std::filesystem::path(fromUtf8(terminal::defaultShell())).wstring() + L"\" -NoLogo";
#else
    options.argv = {"/bin/sh", "-i"};
#endif
    std::string error;
    auto pty = terminal::Pty::start(options, error);
    CHECK(pty != nullptr);
    if (!pty) return;
    std::atomic<bool> done{false};
    std::string output;
    std::mutex mu;
    std::thread reader([&] {
        std::vector<char> buffer(4096);
        for (std::size_t n; (n = pty->read(buffer.data(), buffer.size())) > 0;) { std::lock_guard lock(mu); output.append(buffer.data(), n); }
        done = true;
    });
    std::this_thread::sleep_for(std::chrono::seconds(3));
    pty->write("echo shell-alive-check\r");
    std::this_thread::sleep_for(std::chrono::seconds(3));
    const bool aliveAfterInput = !done;
    pty->write("exit\r");
    for (int i = 0; i < 50 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!done) pty->kill();
    reader.join();
    pty->wait();
    std::string seen;
    { std::lock_guard lock(mu); seen = output; }
    if (!aliveAfterInput || seen.find("shell-alive-check") == std::string::npos) std::cout << "  shell output: " << seen.substr(0, 400) << "\n";
    CHECK(aliveAfterInput);
    CHECK(seen.find("shell-alive-check") != std::string::npos);
}

// ── NapCat OneBot v11 1:1 Parity Tests ──────────────────────

TEST(NapCatCqFixturesDecodeAndEncode) {
    // 全部 12 组 decode 基准（OneBot11-Acceptance/fixtures.json）
    CHECK_EQ(onebot::parseCq(""), json::array());
    CHECK_EQ(onebot::parseCq("a&#91;b&#93;[CQ:at,qq=123]x&amp;y"),
             json::parse(R"([{"type":"text","data":{"text":"a[b]"}},{"type":"at","data":{"qq":"123"}},{"type":"text","data":{"text":"x&y"}}])"));
    CHECK_EQ(onebot::parseCq("a,b[CQ:face,id=4][CQ:at,qq=all]"),
             json::parse(R"([{"type":"text","data":{"text":"a,b"}},{"type":"face","data":{"id":"4"}},{"type":"at","data":{"qq":"all"}}])"));
    CHECK_EQ(onebot::parseCq("[CQ:json,data=a=b&#44;c&amp;#91;]"),
             json::parse(R"([{"type":"json","data":{"data":"a=b,c&#91;"}}])"));
    CHECK_EQ(onebot::parseCq("坏[CQ:bad,key]段[CQ:at,qq=42]"),
             json::parse(R"([{"type":"text","data":{"text":"坏[CQ:bad,key]段"}},{"type":"at","data":{"qq":"42"}}])"));
    CHECK_EQ(onebot::parseCq("[CQ:x,empty=,a=1,a=2]"),
             json::parse(R"([{"type":"x","data":{"empty":"","a":"2"}}])"));
    CHECK_EQ(onebot::parseCq("[CQ:bad-name,k=0]"),
             json::parse(R"([{"type":"text","data":{"text":"[CQ:bad-name,k=0]"}}])"));
    CHECK_EQ(onebot::parseCq("x[CQ:incomplete"),
             json::parse(R"([{"type":"text","data":{"text":"x[CQ:incomplete"}}])"));
    CHECK_EQ(onebot::parseCq(" &#44; "),
             json::parse(R"([{"type":"text","data":{"text":" , "}}])"));
    CHECK_EQ(onebot::parseCq("[CQ:bad,]ok[CQ:image,file=https://domain.invalid/test?a=1&#44;2]"),
             json::parse(R"([{"type":"text","data":{"text":"[CQ:bad,]ok"}},{"type":"image","data":{"file":"https://domain.invalid/test?a=1,2"}}])"));
    CHECK_EQ(onebot::parseCq("a[CQ:unknown,中文=值]b[CQ:face,id=3]"),
             json::parse(R"([{"type":"text","data":{"text":"a[CQ:unknown,中文=值]b"}},{"type":"face","data":{"id":"3"}}])"));
    CHECK_EQ(onebot::parseCq("a&amp;#91;b&amp;amp;"),
             json::parse(R"([{"type":"text","data":{"text":"a&#91;b&amp;"}}])"));

    // 全部 5 组 encode 基准
    CHECK_EQ(onebot::toCq(json::parse(R"([{"type":"text","data":{"text":"<x>语句&[]=,"}}])")),
             std::string("<x>语句&amp;&#91;&#93;=,"));
    CHECK_EQ(onebot::toCq(json::parse(R"([{"type":"at","data":{"qq":"all"}}])")),
             std::string("[CQ:at,qq=all]"));
    CHECK_EQ(onebot::toCq(json::parse(R"([{"type":"image","data":{"file":"a,b[c]&d","no":null,"sub_type":0}}])")),
             std::string("[CQ:image,file=a&#44;b&#91;c&#93;&amp;d,sub_type=0]"));
    CHECK_EQ(onebot::toCq(json::parse(R"([{"type":"test","data":{"a":false,"b":"","c":0}}])")),
             std::string("[CQ:test,a=false,c=0]"));
    CHECK_EQ(onebot::toCq(json::parse(R"([{"type":"json","data":{"data":{"a":"[b]","c":"&"}}}])")),
             std::string(R"([CQ:json,data={"a":"&#91;b&#93;"&#44;"c":"&amp;"}])"));
}

TEST(Json5ParserHandlesExtendedSyntaxAndRejectsMalformed) {
    const auto parsed = json5::parse(R"(
        // line comment
        {
          unquoted_key: 'single \'quoted\'',
          /* block comment */
          hex: 0x1A,
          negHex: -0x10,
          plusNum: +42,
          leadDot: .5,
          trailDot: 5.,
          arr: [1, 2, 3,],
          uni: '\x41\u4E2D',
        }
    )");
    CHECK(parsed.has_value());
    CHECK(parsed->is_object());
    CHECK_EQ((*parsed)["unquoted_key"].get<std::string>(), std::string("single 'quoted'"));
    CHECK_EQ((*parsed)["hex"].get<int64_t>(), int64_t(26));
    CHECK_EQ((*parsed)["negHex"].get<int64_t>(), int64_t(-16));
    CHECK_EQ((*parsed)["plusNum"].get<int64_t>(), int64_t(42));
    CHECK_EQ((*parsed)["leadDot"].get<double>(), 0.5);
    CHECK_EQ((*parsed)["trailDot"].get<double>(), 5.0);
    CHECK_EQ((*parsed)["arr"].size(), std::size_t(3));
    CHECK_EQ((*parsed)["uni"].get<std::string>(), std::string("A中"));
    CHECK(!json5::parse("{unclosed: 1").has_value());
    CHECK(!json5::parse("/* unterminated").has_value());
    CHECK(!json5::parse("{a: 01}").has_value());
    CHECK(!json5::parse("{a: 1} trailing").has_value());
}

TEST(NapCatResponseEnvelopesSuffixesAndWsMapping) {
    // 响应包结构与 void 省略 data
    const auto v = Relay::okVoid();
    CHECK_EQ(v["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(v["retcode"].get<int>(), 0);
    CHECK(!v.contains("data"));
    CHECK_EQ(v["message"].get<std::string>(), std::string(""));
    CHECK_EQ(v["wording"].get<std::string>(), std::string(""));
    CHECK(v["echo"].is_null());
    CHECK_EQ(v["stream"].get<std::string>(), std::string("normal-action"));

    const auto se = Relay::failed(1200, "boom", "e1", true);
    CHECK_EQ(se["stream"].get<std::string>(), std::string("stream-action"));
    CHECK_EQ(se["data"], json({{"type", "error"}, {"data_type", "error"}}));

    // 后缀剥离：至多剥离一次，拒绝复合后缀
    CHECK_EQ(Relay::stripActionSuffix("get_status_async"), std::string("get_status"));
    CHECK_EQ(Relay::stripActionSuffix("get_status_rate_limited"), std::string("get_status"));
    CHECK_EQ(Relay::stripActionSuffix("get_status_async_rate_limited"), std::string("get_status_async"));

    auto db = std::make_shared<Store>(":memory:");
    BotConfig cfg; cfg.id = "a";
    Config config; config.bots = {cfg};
    auto hub = std::make_shared<Hub>(config, db, nullptr);
    hub->init();
    hub->start();
    hub->relay("a")->bot()->setIdentityForTest("BOT", "10001");
    ConnectionConfig conn; conn.id = "ws"; conn.bots = {"a"};

    auto callWs = [&](const std::string& raw) {
        std::vector<json> frames;
        dispatchAction(hub, conn, 10001, raw, [&](const std::string& s) { frames.push_back(json::parse(s)); });
        return frames;
    };

    // 非法 JSON5 -> 1400 / echo: null
    auto bad = callWs("{invalid");
    CHECK_EQ(bad.size(), std::size_t(1));
    CHECK_EQ(bad[0]["retcode"].get<int>(), 1400);
    CHECK(bad[0]["echo"].is_null());
    CHECK(bad[0]["data"].is_null());

    // 未知动作与复合后缀 -> 1404，保留原始 echo（含 false 与缺省 null）
    auto unk1 = callWs(R"({action: 'not_registered', echo: false})");
    CHECK_EQ(unk1[0]["retcode"].get<int>(), 1404);
    CHECK_EQ(unk1[0]["echo"], json(false));
    auto unk2 = callWs(R"({action: 'get_status_async_rate_limited'})");
    CHECK_EQ(unk2[0]["retcode"].get<int>(), 1404);
    CHECK(unk2[0]["echo"].is_null());

    // 已知动作参数校验失败 -> 1400，省略 echo 时为空串 ""
    auto inv = callWs(R"({action: 'set_group_ban', params: {group_id: 1, user_id: 2, duration: -5}})");
    CHECK_EQ(inv[0]["retcode"].get<int>(), 1400);
    CHECK_EQ(inv[0]["echo"], json(""));

    // 已知动作运行时错误 -> 1200，保留 echo: 0
    auto rterr = callWs(R"({action: 'get_msg', params: {message_id: 99999}, echo: 0})");
    CHECK_EQ(rterr[0]["retcode"].get<int>(), 1200);
    CHECK_EQ(rterr[0]["echo"], json(0));

    // 单后缀 + JSON5 帧 + 复杂 echo
    auto st = callWs(R"(/* comment */ {action: 'get_status_rate_limited', echo: {id: [1, false]}})");
    CHECK_EQ(st[0]["retcode"].get<int>(), 0);
    CHECK_EQ(st[0]["echo"], json({{"id", {1, false}}}));
    CHECK_EQ(st[0]["data"]["stat"], json::object());
    CHECK_EQ(st[0]["stream"].get<std::string>(), std::string("normal-action"));

    hub->stop();
}

TEST(NapCatHttpTransportCorsAuthQueryOverrideAndStatusCodes) {
    auto db = std::make_shared<Store>(":memory:");
    BotConfig cfg; cfg.id = "a";
    Config config; config.bots = {cfg};
    auto hub = std::make_shared<Hub>(config, db, nullptr);
    hub->init();
    hub->start();
    hub->relay("a")->bot()->setIdentityForTest("BOT", "10001");
    ConnectionConfig conn; conn.id = "http"; conn.type = "http_server"; conn.token = "secret123"; conn.bots = {"a"};

    // OPTIONS 预检 -> 204 + CORS
    HttpRequestData optReq{"OPTIONS", "/get_status", {}, ""};
    const auto optRes = handleHttpAction(hub, conn, optReq);
    CHECK_EQ(optRes.status, 204);
    CHECK_EQ(optRes.headers.at("Access-Control-Allow-Origin"), std::string("*"));
    CHECK_EQ(optRes.headers.at("Access-Control-Allow-Methods"), std::string("GET, POST, OPTIONS"));

    // 鉴权：缺失 401，错误 403，非空查询参数 access_token 优先于 Authorization 头
    CHECK_EQ(handleHttpAction(hub, conn, {"GET", "/get_status", {}, ""}).status, 401);
    const auto badAuth = handleHttpAction(hub, conn, {"GET", "/get_status", {{"authorization", "Bearer wrong"}}, ""});
    CHECK_EQ(badAuth.status, 403);
    CHECK_EQ(json::parse(badAuth.body)["message"].get<std::string>(), std::string("token verify failed!"));
    // 查询参数正确、头错误 -> 应放行
    CHECK_EQ(handleHttpAction(hub, conn, {"GET", "/get_status?access_token=secret123", {{"authorization", "Bearer wrong"}}, ""}).status, 200);
    // 查询参数错误、头正确 -> 应拒绝 403
    CHECK_EQ(handleHttpAction(hub, conn, {"GET", "/get_status?access_token=wrong", {{"authorization", "Bearer secret123"}}, ""}).status, 403);
    // Token 前缀与裸令牌均支持
    CHECK_EQ(handleHttpAction(hub, conn, {"GET", "/get_status", {{"authorization", "Token secret123"}}, ""}).status, 200);
    CHECK_EQ(handleHttpAction(hub, conn, {"GET", "/get_status", {{"authorization", "secret123"}}, ""}).status, 200);

    // 根路径 / 健康检查
    const auto rootRes = handleHttpAction(hub, conn, {"GET", "/?access_token=secret123", {}, ""});
    CHECK_EQ(rootRes.status, 200);
    const auto rootJson = json::parse(rootRes.body);
    CHECK_EQ(rootJson["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(rootJson["retcode"].get<int>(), 0);
    CHECK_EQ(rootJson["data"], json::object());
    CHECK_EQ(rootJson["message"].get<std::string>(), std::string("NapCat4 Is Running"));
    CHECK(rootJson["echo"].is_null());

    // 未知动作 -> HTTP 200, retcode 200, 自动生成 11 位 base-36 echo
    const auto unkRes = handleHttpAction(hub, conn, {"POST", "/not_registered?access_token=secret123", {}, "{}"});
    CHECK_EQ(unkRes.status, 200);
    const auto unkJson = json::parse(unkRes.body);
    CHECK_EQ(unkJson["retcode"].get<int>(), 200);
    CHECK(unkJson["echo"].is_string());
    CHECK_EQ(unkJson["echo"].get<std::string>().size(), std::size_t(11));

    // 参数校验失败 -> HTTP 200, retcode 400, echo: null, data: null, normal-action
    const auto valRes = handleHttpAction(hub, conn, {"POST", "/set_group_ban?access_token=secret123", {},
        R"({group_id: 1, user_id: 2, duration: -1, echo: 'keep'})"});
    CHECK_EQ(valRes.status, 200);
    const auto valJson = json::parse(valRes.body);
    CHECK_EQ(valJson["retcode"].get<int>(), 400);
    CHECK(valJson["echo"].is_null());
    CHECK(valJson["data"].is_null());
    CHECK_EQ(valJson["stream"].get<std::string>(), std::string("normal-action"));

    // 运行时错误 -> HTTP 200, retcode 200, 保留 echo: 0
    const auto rtRes = handleHttpAction(hub, conn, {"POST", "/get_msg?access_token=secret123", {},
        R"({message_id: 99999, echo: 0})"});
    CHECK_EQ(rtRes.status, 200);
    const auto rtJson = json::parse(rtRes.body);
    CHECK_EQ(rtJson["retcode"].get<int>(), 200);
    CHECK_EQ(rtJson["echo"], json(0));

    // POST 时 URL 查询参数覆盖同名 JSON5 请求体字段
    const auto ovRes = handleHttpAction(hub, conn, {"POST", "/get_status?access_token=secret123&echo=from_query", {},
        R"({echo: 'from_body',})"});
    CHECK_EQ(ovRes.status, 200);
    CHECK_EQ(json::parse(ovRes.body)["echo"].get<std::string>(), std::string("from_query"));

    hub->stop();
}

TEST(NapCatLiveHttpAndSseStreaming) {
    auto db = std::make_shared<Store>(":memory:");
    BotConfig cfg; cfg.id = "a";
    Config config; config.bots = {cfg};
    auto hub = std::make_shared<Hub>(config, db, nullptr);
    hub->init();
    hub->start();
    auto relay = hub->relay("a");
    relay->bot()->setIdentityForTest("BOT", "10001");

    ConnectionConfig conn;
    conn.id = "sse1";
    conn.type = "http_server";
    conn.host = "127.0.0.1";
    conn.port = 0; // OS 自动分配空闲端口
    conn.bots = {"a"};
    auto listener = std::make_shared<HttpListener>(hub, conn);
    std::string err;
    CHECK(listener->start(err));
    const uint16_t port = listener->boundPort();
    CHECK(port > 0);

    auto connectLocal = [port]() {
#ifdef _WIN32
        SOCKET fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd == INVALID_SOCKET) return fd;
        sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_port = htons(port);
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) { ::closesocket(fd); return INVALID_SOCKET; }
        return fd;
#else
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_port = htons(port);
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) { ::close(fd); return -1; }
        return fd;
#endif
    };
    auto closeLocal = [](auto fd) {
#ifdef _WIN32
        ::closesocket(fd);
#else
        ::close(fd);
#endif
    };
    auto waitReadable = [](auto fd, int ms) {
#ifdef _WIN32
        WSAPOLLFD pfd{fd, POLLIN, 0};
        return ::WSAPoll(&pfd, 1, ms) > 0;
#else
        pollfd pfd{fd, POLLIN, 0};
        return ::poll(&pfd, 1, ms) > 0;
#endif
    };
    auto validSock = [](auto fd) {
#ifdef _WIN32
        return fd != INVALID_SOCKET;
#else
        return fd >= 0;
#endif
    };

    // 1. 真实 TCP 连接 GET /_events 验证实时 SSE 推送
    const auto sseFd = connectLocal();
    CHECK(validSock(sseFd));
    if (validSock(sseFd)) {
        const std::string req = "GET /_events HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        ::send(sseFd, req.data(), static_cast<int>(req.size()), 0);
        std::string headBuf;
        char buf[4096];
        for (int tries = 0; tries < 30 && headBuf.find("\r\n\r\n") == std::string::npos; ++tries) {
            if (waitReadable(sseFd, 100)) {
                const auto n = ::recv(sseFd, buf, sizeof(buf), 0);
                if (n <= 0) break;
                headBuf.append(buf, static_cast<std::size_t>(n));
            }
        }
        CHECK(headBuf.find("text/event-stream") != std::string::npos);
        CHECK(headBuf.find("no-cache") != std::string::npos);

        // 等待服务端挂载 sink 后投递消息事件，确认实时收到 data: {...}\n\n
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        relay->bot()->dispatch("C2C_MESSAGE_CREATE",
            json{{"id", "sse_m1"}, {"content", "hello sse"}, {"author", {{"user_openid", "SSEU"}}}}, "sse_ev1");

        std::string eventBuf = headBuf.substr(headBuf.find("\r\n\r\n") + 4);
        for (int tries = 0; tries < 30 && eventBuf.find("\n\n") == std::string::npos; ++tries) {
            if (waitReadable(sseFd, 100)) {
                const auto n = ::recv(sseFd, buf, sizeof(buf), 0);
                if (n <= 0) break;
                eventBuf.append(buf, static_cast<std::size_t>(n));
            }
        }
        CHECK(eventBuf.rfind("data: ", 0) == 0);
        const auto nl = eventBuf.find("\n\n");
        CHECK(nl != std::string::npos);
        if (nl != std::string::npos) {
            const auto ev = json::parse(eventBuf.substr(6, nl - 6));
            CHECK_EQ(ev["post_type"].get<std::string>(), std::string("message"));
            CHECK_EQ(ev["raw_message"].get<std::string>(), std::string("hello sse"));
        }
        closeLocal(sseFd);
    }

    // 2. 真实 TCP 请求 POST /test_download_stream 验证 \r\n\r\n 流式帧
    const auto stFd = connectLocal();
    CHECK(validSock(stFd));
    if (validSock(stFd)) {
        const std::string body = R"({echo: 'st1'})";
        const std::string req = "POST /test_download_stream HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: "
            + std::to_string(body.size()) + "\r\n\r\n" + body;
        ::send(stFd, req.data(), static_cast<int>(req.size()), 0);
        std::string resp;
        char buf[4096];
        for (int tries = 0; tries < 50; ++tries) {
            if (!waitReadable(stFd, 100)) continue;
            const auto n = ::recv(stFd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            resp.append(buf, static_cast<std::size_t>(n));
        }
        closeLocal(stFd);
        const auto sep = resp.find("\r\n\r\n");
        CHECK(sep != std::string::npos);
        if (sep != std::string::npos) {
            std::string streamBody = resp.substr(sep + 4);
            std::vector<json> packets;
            std::size_t pos = 0;
            while (pos < streamBody.size()) {
                const auto end = streamBody.find("\r\n\r\n", pos);
                if (end == std::string::npos) break;
                const auto chunk = streamBody.substr(pos, end - pos);
                if (!chunk.empty()) packets.push_back(json::parse(chunk));
                pos = end + 4;
            }
            CHECK_EQ(packets.size(), std::size_t(11)); // 10 个 data_chunk + 1 个 data_complete
            if (packets.size() == 11) {
                CHECK_EQ(packets[0]["stream"].get<std::string>(), std::string("stream-action"));
                CHECK_EQ(packets[0]["data"]["data"].get<std::string>(), std::string("Index-> 1"));
                CHECK_EQ(packets[9]["data"]["data"].get<std::string>(), std::string("Index-> 10"));
                CHECK_EQ(packets[10]["data"]["data_type"].get<std::string>(), std::string("data_complete"));
                CHECK_EQ(packets[10]["echo"].get<std::string>(), std::string("st1"));
            }
        }
    }

    listener->stop();
    hub->stop();
}

TEST(NapCatStreamActionsUploadDownloadImageRecordAndClean) {
    auto store = std::make_shared<Store>(":memory:");
    BotConfig cfg; cfg.id = "stream_bot";
    Relay::Hooks hooks;
    auto relay = std::make_shared<Relay>(cfg, store, nullptr, hooks);
    relay->init();
    relay->bot()->setIdentityForTest("BOT", "10001");

    auto call = [&](const std::string& action, const json& params, std::vector<json>* frames = nullptr) {
        json out;
        relay->handle(action, params, [&](json r) { out = std::move(r); },
            [frames](const json& pkt) { if (frames) frames->push_back(pkt); });
        return out;
    };

    // 1. upload_file_stream：分块、重复块、verify_only、SHA-256 校验、文件名清理
    const std::string payload = "Hello NapCat Stream World!";
    const std::string c0 = payload.substr(0, 12);
    const std::string c1 = payload.substr(12);
    const std::string sha = stream::sha256Hex(payload);

    auto r0 = call("upload_file_stream", {{"stream_id", "s1"}, {"chunk_index", 0}, {"total_chunks", 2},
        {"file_size", static_cast<int64_t>(payload.size())}, {"expected_sha256", sha},
        {"filename", "../../evil/demo.txt"}, {"chunk_data", stream::base64Encode(c0)}});
    CHECK_EQ(r0["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(r0["stream"].get<std::string>(), std::string("stream-action"));
    CHECK_EQ(r0["data"]["status"].get<std::string>(), std::string("chunk_received"));
    CHECK_EQ(r0["data"]["received_chunks"].get<int>(), 1);

    // 重复块不重复计数
    auto dup = call("upload_file_stream", {{"stream_id", "s1"}, {"chunk_index", 0}, {"chunk_data", stream::base64Encode(c0)}});
    CHECK_EQ(dup["data"]["received_chunks"].get<int>(), 1);

    // verify_only
    auto ver = call("upload_file_stream", {{"stream_id", "s1"}, {"verify_only", true}});
    CHECK_EQ(ver["data"]["status"].get<std::string>(), std::string("file_created"));

    auto r1 = call("upload_file_stream", {{"stream_id", "s1"}, {"chunk_index", 1}, {"chunk_data", stream::base64Encode(c1)}});
    CHECK_EQ(r1["data"]["received_chunks"].get<int>(), 2);

    auto fin = call("upload_file_stream", {{"stream_id", "s1"}, {"is_complete", true}});
    CHECK_EQ(fin["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(fin["data"]["status"].get<std::string>(), std::string("file_complete"));
    CHECK_EQ(fin["data"]["sha256"].get<std::string>(), sha);
    CHECK_EQ(fin["data"]["file_size"].get<int64_t>(), static_cast<int64_t>(payload.size()));
    const std::string uploadedPath = fin["data"]["file_path"].get<std::string>();
    CHECK(uploadedPath.find("..") == std::string::npos);

    // SHA-256 不匹配失败
    call("upload_file_stream", {{"stream_id", "badsha"}, {"chunk_index", 0}, {"total_chunks", 1},
        {"file_size", 3}, {"expected_sha256", std::string(64, '0')}, {"chunk_data", stream::base64Encode("abc")}});
    auto badFin = call("upload_file_stream", {{"stream_id", "badsha"}, {"is_complete", true}});
    CHECK_EQ(badFin["status"].get<std::string>(), std::string("failed"));
    CHECK_EQ(badFin["data"], json({{"type", "error"}, {"data_type", "error"}}));

    // reset
    auto rst = call("upload_file_stream", {{"stream_id", "badsha"}, {"reset", true}});
    CHECK_EQ(rst["status"].get<std::string>(), std::string("failed"));

    // 2. download_file_stream：按 chunk_size=10 分块还原完整内容
    std::vector<json> dlFrames;
    auto dl = call("download_file_stream", {{"file", "demo.txt"}, {"chunk_size", 10}}, &dlFrames);
    CHECK_EQ(dl["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(dl["data"]["data_type"].get<std::string>(), std::string("file_complete"));
    CHECK_EQ(dl["data"]["total_chunks"].get<int>(), 3);
    CHECK_EQ(dlFrames.size(), std::size_t(4)); // file_info + 3 chunks
    CHECK_EQ(dlFrames[0]["data_type"].get<std::string>(), std::string("file_info"));
    std::string rebuilt;
    for (std::size_t i = 1; i < dlFrames.size(); ++i) rebuilt += stream::base64Decode(dlFrames[i]["data"].get<std::string>());
    CHECK_EQ(rebuilt, payload);

    // 3. download_file_image_stream：解析 PNG 12x34 宽高
    const auto pngPath = relay->streamManager().tempDir() / "test.png";
    {
        const unsigned char pngHdr[24] = {
            0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,
            0,0,0,13,'I','H','D','R',
            0,0,0,12, 0,0,0,34
        };
        std::ofstream out(pngPath, std::ios::binary);
        out.write(reinterpret_cast<const char*>(pngHdr), sizeof(pngHdr));
    }
    std::vector<json> imgFrames;
    auto imgRes = call("download_file_image_stream", {{"file", "test.png"}}, &imgFrames);
    CHECK_EQ(imgRes["status"].get<std::string>(), std::string("ok"));
    CHECK(imgFrames.size() >= 2);
    CHECK_EQ(imgFrames[0]["width"].get<int>(), 12);
    CHECK_EQ(imgFrames[0]["height"].get<int>(), 34);

    // 4. download_file_record_stream：合法与非法 out_format
    std::vector<json> recFrames;
    auto recOk = call("download_file_record_stream", {{"file", "demo.txt"}, {"out_format", "mp3"}}, &recFrames);
    CHECK_EQ(recOk["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(recFrames[0]["out_format"].get<std::string>(), std::string("mp3"));
    auto recBad = call("download_file_record_stream", {{"file", "demo.txt"}, {"out_format", "exe"}});
    CHECK_EQ(recBad["status"].get<std::string>(), std::string("failed"));

    // 5. test_download_stream：正常与触发错误
    std::vector<json> tdFrames;
    auto tdOk = call("test_download_stream", {{"error", false}}, &tdFrames);
    CHECK_EQ(tdFrames.size(), std::size_t(10));
    CHECK_EQ(tdOk["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(tdOk["data"]["data_type"].get<std::string>(), std::string("data_complete"));
    std::vector<json> tdErrFrames;
    auto tdErr = call("test_download_stream", {{"error", true}}, &tdErrFrames);
    CHECK_EQ(tdErrFrames.size(), std::size_t(10));
    CHECK_EQ(tdErr["status"].get<std::string>(), std::string("failed"));
    CHECK_EQ(tdErr["message"].get<std::string>(), std::string("This is a test error"));
    CHECK_EQ(tdErr["data"], json({{"type", "error"}, {"data_type", "error"}}));

    // 6. clean_stream_temp_file：普通动作返回 void（无 data 键），清理临时目录
    auto cln = call("clean_stream_temp_file", json::object());
    CHECK_EQ(cln["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(cln["stream"].get<std::string>(), std::string("normal-action"));
    CHECK(!cln.contains("data"));
    CHECK(!std::filesystem::exists(pngPath));
}

TEST(NapCatMessageFieldsHistoryIsolationNoticesAndActions) {
    auto db = std::make_shared<Store>(":memory:");
    BotConfig cfg1; cfg1.id = "botA";
    BotConfig cfg2; cfg2.id = "botB";
    Config config; config.bots = {cfg1, cfg2};
    auto hub = std::make_shared<Hub>(config, db, nullptr);
    hub->init();
    hub->start();
    auto rA = hub->relay("botA");
    auto rB = hub->relay("botB");
    rA->bot()->setIdentityForTest("BA", "10001");
    rB->bot()->setIdentityForTest("BB", "10002");

    std::vector<json> events;
    ConnectionConfig conn; conn.id = "c1"; conn.bots = {"botA"};
    const int sink = hub->addSink(conn, conn.bots, [&](const json& ev) { events.push_back(ev); });

    // 私聊消息：保留数组空白、CR->LF、raw_message 去首尾空白、target_id == user_id、font == 14
    rA->bot()->dispatch("C2C_MESSAGE_CREATE",
        json{{"id", "dm_off_1"}, {"content", "  a\rb  "}, {"author", {{"user_openid", "UF1"}, {"username", "爱丽丝"}}}}, "ev1");
    CHECK_EQ(events.size(), std::size_t(1));
    const json dm = events[0];
    CHECK_EQ(dm["font"].get<int>(), 14);
    CHECK_EQ(dm["message_format"].get<std::string>(), std::string("array"));
    CHECK_EQ(dm["message_seq"], dm["message_id"]);
    CHECK_EQ(dm["real_id"], dm["message_id"]);
    CHECK_EQ(dm["real_seq"].get<std::string>(), std::string("dm_off_1"));
    CHECK_EQ(dm["target_id"], dm["user_id"]);
    CHECK_EQ(dm["sender"]["card"].get<std::string>(), std::string(""));
    CHECK_EQ(dm["message"][0]["data"]["text"].get<std::string>(), std::string("  a\nb  "));
    CHECK_EQ(dm["raw_message"].get<std::string>(), std::string("a\nb"));

    // get_msg + 跨机器人隔离
    json gotA, gotB;
    rA->handle("get_msg", {{"message_id", dm["message_id"]}}, [&](json r) { gotA = r; });
    rB->handle("get_msg", {{"message_id", dm["message_id"]}}, [&](json r) { gotB = r; });
    CHECK_EQ(gotA["status"].get<std::string>(), std::string("ok"));
    CHECK(gotA["data"]["emoji_likes_list"].is_array());
    CHECK_EQ(gotB["status"].get<std::string>(), std::string("failed"));

    // 群消息、历史与最近会话
    rA->bot()->dispatch("GROUP_MESSAGE_CREATE",
        json{{"id", "gm_off_1"}, {"content", "第一句"}, {"group_openid", "G1"}, {"group_name", "跑团群"},
             {"author", {{"member_openid", "UG1"}, {"username", "张三"}, {"member_nickname", "KP张三"}}}}, "ev2");
    rA->bot()->dispatch("GROUP_MESSAGE_CREATE",
        json{{"id", "gm_off_2"}, {"content", "第二句"}, {"group_openid", "G1"}, {"group_name", "跑团群"},
             {"author", {{"member_openid", "UG1"}, {"username", "张三"}, {"member_nickname", "KP张三"}}}}, "ev3");
    CHECK_EQ(events[1]["group_name"].get<std::string>(), std::string("跑团群"));

    // 字符串模式下历史与最近会话的格式化
    conn.messageFormat = "string";
    json hist, recent;
    hub->handle(conn, 10001, "get_group_msg_history", {{"group_id", events[1]["group_id"]}, {"count", "2"}}, [&](json r) { hist = r; });
    CHECK_EQ(hist["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(hist["data"]["messages"].size(), std::size_t(2));
    CHECK_EQ(hist["data"]["messages"][0]["message_format"].get<std::string>(), std::string("string"));
    CHECK_EQ(hist["data"]["messages"][0]["message"].get<std::string>(), std::string("第一句"));
    CHECK_EQ(hist["data"]["messages"][1]["message"].get<std::string>(), std::string("第二句"));
    CHECK(!hist.contains("message_format")); // 顶层动作响应不能被误加 message_format

    hub->handle(conn, 10001, "get_recent_contact", {{"count", 5}}, [&](json r) { recent = r; });
    CHECK_EQ(recent["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(recent["data"].size(), std::size_t(2));
    CHECK_EQ(recent["data"][0]["lastestMsg"]["message_format"].get<std::string>(), std::string("string"));
    CHECK_EQ(recent["data"][0]["chatType"].get<int>(), 2);

    // 群信息 / 成员信息 / 群详情 / 扩展信息 NapCat 字段核验
    json gInfo, gDetail, gEx, mInfo, mList;
    rA->handle("get_group_info", {{"group_id", events[1]["group_id"]}}, [&](json r) { gInfo = r; });
    CHECK_EQ(gInfo["status"].get<std::string>(), std::string("ok"));
    CHECK(gInfo["data"].contains("group_all_shut") && gInfo["data"].contains("group_remark"));
    rA->handle("get_group_detail_info", {{"group_id", events[1]["group_id"]}}, [&](json r) { gDetail = r; });
    CHECK_EQ(gDetail["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(gDetail["data"]["group_name"].get<std::string>(), std::string("跑团群"));
    rA->handle("get_group_info_ex", {{"group_id", events[1]["group_id"]}}, [&](json r) { gEx = r; });
    CHECK_EQ(gEx["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(gEx["data"]["groupName"].get<std::string>(), std::string("跑团群"));
    rA->handle("get_group_member_info", {{"group_id", events[1]["group_id"]}, {"user_id", events[1]["user_id"]}}, [&](json r) { mInfo = r; });
    CHECK_EQ(mInfo["status"].get<std::string>(), std::string("ok"));
    CHECK(mInfo["data"].contains("qq_level") && mInfo["data"].contains("is_robot") && mInfo["data"].contains("shut_up_timestamp"));
    CHECK_EQ(mInfo["data"]["level"].get<std::string>(), std::string("0"));
    CHECK_EQ(mInfo["data"]["card_changeable"].get<bool>(), true);
    rA->handle("get_group_member_list", {{"group_id", events[1]["group_id"]}}, [&](json r) { mList = r; });
    CHECK_EQ(mList["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(mList["data"].size(), std::size_t(1));

    // 私聊戳一戳含 sender_id 与 raw_info 数组
    rA->bot()->dispatch("C2C_MESSAGE_CREATE",
        json{{"id", "poke_dm_1"}, {"message_type", 104},
             {"nudge", {{"from", {{"user_openid", "UF1"}}}, {"to", {{"user_openid", "BOT_OPENID"}}}, {"action", "戳了戳"}}}}, "ev_poke_dm");
    CHECK_EQ(events.back()["notice_type"].get<std::string>(), std::string("notify"));
    CHECK_EQ(events.back()["sub_type"].get<std::string>(), std::string("poke"));
    CHECK(events.back()["raw_info"].is_array());
    CHECK_EQ(events.back()["sender_id"], events.back()["user_id"]);

    // 通知：GROUP_MEMBER_REMOVE 区分 kick vs leave、FRIEND_DEL 移除好友、PUBLIC_MESSAGE_DELETE -> group_recall
    rA->bot()->dispatch("GROUP_MEMBER_REMOVE",
        json{{"group_openid", "G1"}, {"member_openid", "UG1"}, {"op_member_openid", "ADMIN1"}}, "ev4");
    CHECK_EQ(events.back()["notice_type"].get<std::string>(), std::string("group_decrease"));
    CHECK_EQ(events.back()["sub_type"].get<std::string>(), std::string("kick"));

    rA->bot()->dispatch("GROUP_MEMBER_REMOVE",
        json{{"group_openid", "G1"}, {"member_openid", "UG2"}}, "ev5");
    CHECK_EQ(events.back()["sub_type"].get<std::string>(), std::string("leave"));

    rA->bot()->dispatch("PUBLIC_MESSAGE_DELETE",
        json{{"message", {{"id", "gm_off_1"}, {"group_openid", "G1"}, {"author", {{"member_openid", "UG1"}}}}},
             {"op_user", {{"member_openid", "ADMIN1"}}}}, "ev6");
    CHECK_EQ(events.back()["notice_type"].get<std::string>(), std::string("group_recall"));
    CHECK_EQ(events.back()["message_id"], events[1]["message_id"]);

    // FRIEND_DEL 应从 get_friend_list 移除
    json flBefore, flAfter;
    rA->handle("get_friend_list", json::object(), [&](json r) { flBefore = r; });
    CHECK_EQ(flBefore["data"].size(), std::size_t(1));
    CHECK(flBefore["data"][0].contains("sex"));
    rA->bot()->dispatch("FRIEND_DEL", json{{"openid", "UF1"}}, "ev7");
    rA->handle("get_friend_list", json::object(), [&](json r) { flAfter = r; });
    CHECK_EQ(flAfter["data"].size(), std::size_t(0));

    // 路由冲突、未知段、mediaSource 优先级 url > file > path、set_group_ban 校验
    json badRoute;
    rA->handle("send_msg", {{"message_type", "private"}, {"group_id", events[1]["group_id"]}, {"message", "x"}}, [&](json r) { badRoute = r; });
    CHECK_EQ(badRoute["retcode"].get<int>(), 1400);
    rA->handle("send_msg", {{"group_id", events[1]["group_id"]}, {"message", json::array({json{{"type", "bogus_seg"}, {"data", {}}}})}},
        [&](json r) { badRoute = r; });
    CHECK_EQ(badRoute["retcode"].get<int>(), 1400);

    const auto ms = onebot::mediaSource(json{{"url", "https://u/a.png"}, {"file", "a.png"}, {"path", "/tmp/x"}}, media::kImage);
    CHECK(ms.has_value() && ms->source == onebot::OutMedia::Source::url && ms->ref == "https://u/a.png");
    const auto msData = onebot::mediaSource(json{{"file", "data:image/png;base64,aGk="}}, media::kImage);
    CHECK(msData.has_value() && msData->source == onebot::OutMedia::Source::base64 && msData->ref == "aGk=");
    const auto msPath = onebot::mediaSource(json{{"path", "file:///tmp/my%20pic.png"}}, media::kImage);
    CHECK(msPath.has_value() && msPath->source == onebot::OutMedia::Source::path && msPath->ref == "/tmp/my pic.png");

    // 各类新增/兼容动作与诚实失败边界
    json res;
    rA->handle("get_online_clients", json::object(), [&](json r) { res = r; });
    CHECK_EQ(res["data"], json::array());
    rA->handle("get_robot_uin_range", json::object(), [&](json r) { res = r; });
    CHECK(res["data"].is_array() && !res["data"].empty());
    rA->handle("test_auto_register_01", json::object(), [&](json r) { res = r; });
    CHECK_EQ(res["data"].get<std::string>(), std::string("AutoRegister Router Test"));
    rA->handle("test_auto_register_02", json::object(), [&](json r) { res = r; });
    CHECK_EQ(res["data"].get<std::string>(), std::string("AutoRegister Router Test"));
    rA->handle("_get_model_show", json::object(), [&](json r) { res = r; });
    CHECK_EQ(res["data"][0]["variants"]["model_show"].get<std::string>(), std::string("napcat"));
    rA->handle("_set_model_show", json::object(), [&](json r) { res = r; });
    CHECK(!res.contains("data") && res["retcode"].get<int>() == 0);
    rA->handle(".handle_quick_operation", {{"context", dm}, {"operation", json::object()}}, [&](json r) { res = r; });
    CHECK(!res.contains("data") && res["retcode"].get<int>() == 0);
    rA->handle("clean_cache", json::object(), [&](json r) { res = r; });
    CHECK(!res.contains("data") && res["retcode"].get<int>() == 0);
    rA->handle("download_file", {{"base64", stream::base64Encode("file-bytes")}, {"name", "hello.bin"}}, [&](json r) { res = r; });
    CHECK_EQ(res["status"].get<std::string>(), std::string("ok"));
    const std::string dlFile = res["data"]["file"].get<std::string>();
    // 省略 name 时以 MD5 命名
    json dlMd5;
    rA->handle("download_file", {{"base64", stream::base64Encode("file-bytes")}}, [&](json r) { dlMd5 = r; });
    CHECK_EQ(dlMd5["status"].get<std::string>(), std::string("ok"));
    CHECK(dlMd5["data"]["file"].get<std::string>().find(stream::md5Hex("file-bytes")) != std::string::npos);
    rA->handle("get_file", {{"file", dlFile}}, [&](json r) { res = r; });
    CHECK_EQ(res["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(res["data"]["file_size"].get<std::string>(), std::string("10"));
    rA->handle("get_record", {{"file", dlFile}, {"out_format", "wav"}}, [&](json r) { res = r; });
    CHECK_EQ(res["status"].get<std::string>(), std::string("ok"));
    CHECK_EQ(res["data"]["base64"].get<std::string>(), stream::base64Encode("file-bytes"));
    rA->handle("get_record", {{"file", dlFile}, {"out_format", "invalid_fmt"}}, [&](json r) { res = r; });
    CHECK_EQ(res["status"].get<std::string>(), std::string("failed"));
    rA->handle("get_guild_list", json::object(), [&](json r) { res = r; });
    CHECK(!res.contains("data") && res["retcode"].get<int>() == 0);
    rA->handle("get_guild_service_profile", json::object(), [&](json r) { res = r; });
    CHECK(!res.contains("data") && res["retcode"].get<int>() == 0);
    // set_group_ban 省略 duration 时不报参数错误（默认 0 解禁；离线时走运行时错误 1200）
    json banDefault, banNonNum;
    rA->handle("set_group_ban", {{"group_id", events[1]["group_id"]}, {"user_id", events[1]["user_id"]}}, [&](json r) { banDefault = r; });
    CHECK_EQ(banDefault["retcode"].get<int>(), 1200);
    rA->handle("set_group_ban", {{"group_id", events[1]["group_id"]}, {"user_id", events[1]["user_id"]}, {"duration", "abc"}}, [&](json r) { banNonNum = r; });
    CHECK_EQ(banNonNum["retcode"].get<int>(), 1400);
    rA->handle("get_friends_with_category", json::object(), [&](json r) { res = r; });
    CHECK(res["data"].is_array() && res["data"].size() == 1 && res["data"][0].contains("buddyList"));
    rA->handle("set_restart", json::object(), [&](json r) { res = r; });
    CHECK_EQ(res["retcode"].get<int>(), 1200);
    rA->handle("bot_exit", json::object(), [&](json r) { res = r; });
    CHECK_EQ(res["retcode"].get<int>(), 1200);
    rA->handle("send_like", json::object(), [&](json r) { res = r; });
    CHECK_EQ(res["retcode"].get<int>(), 1404);

    // config.h 支持 http_sse 与 NapCat 字段别名
    const auto cfgParsed = parseConfig(json::parse(R"({
        "connections": [{
            "id": "sse", "type": "http_sse", "port": 5701,
            "accessToken": "tok", "messagePostFormat": "string",
            "reportSelfMessage": true, "heartInterval": 15000
        }]
    })"));
    CHECK_EQ(cfgParsed.connections.size(), std::size_t(1));
    CHECK_EQ(cfgParsed.connections[0].type, std::string("http_sse"));
    CHECK_EQ(cfgParsed.connections[0].token, std::string("tok"));
    CHECK_EQ(cfgParsed.connections[0].messageFormat, std::string("string"));
    CHECK(cfgParsed.connections[0].reportSelf);
    CHECK_EQ(cfgParsed.connections[0].heartbeatInterval, 15000);

    hub->removeSink(sink);
    hub->stop();
}

/// 起一个监听随机端口的 HTTP 服务端，按原始字节收发，用来验证异常客户端不会影响程序。
struct HostileHttpFixture {
#ifdef _WIN32
    using Sock = SOCKET;
#else
    using Sock = int;
#endif
    std::shared_ptr<Store> db = std::make_shared<Store>(":memory:");
    std::shared_ptr<Hub> hub;
    std::shared_ptr<HttpListener> listener;

    explicit HostileHttpFixture(const std::string& token = {}, const std::string& type = "http_server") {
        BotConfig cfg; cfg.id = "a";
        Config config; config.bots = {cfg};
        hub = std::make_shared<Hub>(config, db, nullptr);
        hub->init();
        hub->start();
        hub->relay("a")->bot()->setIdentityForTest("BOT", "10001");
        ConnectionConfig conn; conn.id = "hostile"; conn.type = type; conn.token = token; conn.bots = {"a"};
        listener = std::make_shared<HttpListener>(hub, conn);
        std::string error;
        CHECK(listener->start(error));
    }
    ~HostileHttpFixture() { listener->stop(); hub->stop(); }

    Sock connect() const {
        const Sock fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(listener->boundPort());
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
        CHECK(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
#ifdef _WIN32
        const DWORD timeout = 3000;
#else
        const timeval timeout{3, 0};
#endif
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        return fd;
    }
    static void close(Sock fd) {
#ifdef _WIN32
        ::closesocket(fd);
#else
        ::close(fd);
#endif
    }
    static void send(Sock fd, const std::string& data) { ::send(fd, data.data(), static_cast<int>(data.size()), 0); }
    std::string request(const std::string& raw) const {
        const Sock fd = connect();
        send(fd, raw);
        std::string out;
        char buf[4096];
        for (;;) {
            const auto n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            out.append(buf, static_cast<std::size_t>(n));
        }
        close(fd);
        return out;
    }
    static json body(const std::string& response) {
        const auto split = response.find("\r\n\r\n");
        return split == std::string::npos ? json() : json::parse(response.substr(split + 4), nullptr, false);
    }
};

TEST(HttpServerAnswersInvalidTextInsteadOfStopping) {
    HostileHttpFixture f;
    const auto echo = f.body(f.request("GET /get_status?echo=%FF%C0 HTTP/1.1\r\nHost: x\r\n\r\n"));
    CHECK_EQ(echo.value("status", std::string()), std::string("ok"));
    const std::string bad = "{\"echo\":\"\xff\"}";
    const auto rejected = f.request("POST /get_status HTTP/1.1\r\nHost: x\r\nContent-Length: " + std::to_string(bad.size()) + "\r\n\r\n" + bad);
    CHECK(rejected.rfind("HTTP/1.1 400", 0) == 0);
    const auto unknown = f.body(f.request("GET /\xff\xfe HTTP/1.1\r\nHost: x\r\n\r\n"));
    CHECK_EQ(unknown.value("status", std::string()), std::string("failed"));
    const auto after = f.body(f.request("GET /get_status HTTP/1.1\r\nHost: x\r\n\r\n"));
    CHECK_EQ(after.value("status", std::string()), std::string("ok"));

    ConnectionConfig conn; conn.id = "ws"; conn.bots = {"a"};
    std::vector<std::string> replies;
    dispatchAction(f.hub, conn, 10001, "{\"action\":\"get_status\",\"echo\":\"\xff\"}", [&](const std::string& s) { replies.push_back(s); });
    CHECK_EQ(replies.size(), std::size_t(1));
    CHECK_EQ(json::parse(replies[0])["retcode"].get<int>(), 1400);
}

TEST(Json5TextIsAlwaysValidUtf8) {
    CHECK(!json5::parse("{\"a\":\"\xff\"}"));
    CHECK(!json5::parse("{\"a\":\"\xe4\xbd\"}"));
    CHECK(!json5::parse("{\"a\":\"\xc0\x80\"}"));
    CHECK(!json5::parse("{\"a\":\"\xed\xa0\x80\"}"));
    const auto lone = json5::parse(R"({"a":"\ud800x"})");
    CHECK(lone.has_value());
    CHECK_EQ(lone->at("a").get<std::string>(), std::string("\xef\xbf\xbdx"));
    const auto pair = json5::parse(R"({"a":"\ud83c\udfb2希亚"})");
    CHECK_EQ(pair->at("a").get<std::string>(), std::string("\xf0\x9f\x8e\xb2希亚"));
}

TEST(StalledEventReaderDoesNotDelayOtherEvents) {
    HostileHttpFixture f({}, "http_sse");
    const auto fd = f.connect();
    f.send(fd, "GET /_events HTTP/1.1\r\nHost: x\r\n\r\n");
    char head[64];
    CHECK(::recv(fd, head, sizeof(head), 0) > 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    // 客户端连上后不再读取：事件派发不能等它。
    const std::string filler(256 * 1024, 'x');
    const auto begin = std::chrono::steady_clock::now();
    for (int i = 0; i < 200; ++i) f.hub->emit("a", json{{"post_type", "meta_event"}, {"n", i}, {"filler", filler}});
    CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(5));
    f.close(fd);
}

TEST(HttpServerWithoutTokenRefusesOtherSites) {
    HostileHttpFixture f;
    const auto foreign = f.request("GET /get_login_info HTTP/1.1\r\nHost: 127.0.0.1:5700\r\nOrigin: https://example.com\r\n\r\n");
    CHECK(foreign.rfind("HTTP/1.1 403", 0) == 0);
    CHECK(foreign.find("Access-Control-Allow-Origin") == std::string::npos);
    CHECK(f.request("OPTIONS /get_login_info HTTP/1.1\r\nHost: x\r\nOrigin: null\r\n\r\n").rfind("HTTP/1.1 403", 0) == 0);
    CHECK(f.request("GET /_events HTTP/1.1\r\nHost: x\r\nOrigin: https://example.com\r\n\r\n").rfind("HTTP/1.1 403", 0) == 0);
    for (const char* origin : {"http://localhost:5173", "http://127.0.0.1", "http://[::1]:8080", "http://192.168.1.5:3000"})
        CHECK(f.request(std::string("GET /get_status HTTP/1.1\r\nHost: 192.168.1.5:5700\r\nOrigin: ") + origin + "\r\n\r\n").rfind("HTTP/1.1 200", 0) == 0);

    HostileHttpFixture secured("secret");
    CHECK(secured.request("GET /get_status?access_token=secret HTTP/1.1\r\nHost: x\r\nOrigin: https://example.com\r\n\r\n").rfind("HTTP/1.1 200", 0) == 0);
    // 令牌不对时不等请求体传完。
    CHECK(secured.request("POST /send_msg HTTP/1.1\r\nHost: x\r\nContent-Length: 100000000\r\n\r\n{").rfind("HTTP/1.1 401", 0) == 0);
}

TEST(FileActionsOnlyReadTheirOwnFiles) {
    stream::StreamManager manager("own_files", std::make_shared<Store>(":memory:"));
    manager.cleanTemp();
    const auto outside = std::filesystem::temp_directory_path() / "catofficial-outside-test.txt";
    { std::ofstream out(outside); out << "private"; }
    const auto inside = manager.tempDir() / "ok.txt";
    { std::ofstream out(inside); out << "public"; }
    std::string error;
    CHECK(!manager.resolveFile(utf8(outside), error));
    CHECK(!manager.resolveFile("file:///" + utf8(outside), error));
    CHECK(!manager.resolveFile(utf8(manager.tempDir() / ".." / ".." / "catofficial-outside-test.txt"), error));
    CHECK(manager.resolveFile(utf8(inside), error).has_value());
    CHECK(manager.resolveFile("ok.txt", error).has_value());
    std::filesystem::remove(outside);

    const auto huge = manager.uploadFileStream({{"stream_id", "s"}, {"total_chunks", 2000000000}});
    CHECK(!huge.ok);
    std::vector<json> frames;
    const auto big = manager.downloadFileStream({{"file", "ok.txt"}, {"chunk_size", 4000000000000000000}}, [&](const json& p) { frames.push_back(p); }, false, false);
    CHECK(big.ok);
    // 名称按字节截短时不能切断一个字。
    std::string longName;
    for (int i = 0; i < 100; ++i) longName += "骰";
    const auto cut = stream::sanitizeFilename(longName);
    CHECK(cut.size() <= 180 && cut.size() % 3 == 0);
    manager.cleanTemp();
}

TEST(OneBotRelayConfigAndSelfLoopGuard) {
    // 默认 relay=false，开启后为 true。
    const auto cfg = parseConfig(json{
        {"bots", {
            {{"id", "ob1"}, {"type", "onebot"}, {"connection", "reverse"}, {"port", 6801}},
            {{"id", "ob2"}, {"type", "onebot"}, {"connection", "forward"}, {"url", "ws://192.168.1.99:6700"}, {"relay", true}},
        }},
        {"connections", {
            {{"id", "ws"}, {"type", "ws_server"}, {"host", "0.0.0.0"}, {"port", 6700}},
        }},
    });
    CHECK(!cfg.bot("ob1")->relay);
    CHECK(!cfg.bot("ob1")->servable());
    CHECK(cfg.bot("ob2")->relay);
    CHECK(cfg.bot("ob2")->servable());

    // 防自环：开启透传的正向 OneBot 上游指向本机已启用 ws_server 同端口时拒绝。
    bool threw = false;
    try {
        parseConfig(json{
            {"bots", {{{"id", "loop"}, {"type", "onebot"}, {"connection", "forward"}, {"url", "ws://127.0.0.1:6700/"}, {"relay", true}}}},
            {"connections", {{{"id", "ws"}, {"type", "ws_server"}, {"host", "127.0.0.1"}, {"port", 6700}}}},
        });
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);

    // 反向 WebSocket 连回自己服务的 OneBot 机器人的监听端口，同样拒绝；只服务其他机器人、端口不同或没开透传时放行。
    const auto reverseLoop = [](bool relay, int port, std::vector<std::string> bots) {
        try {
            parseConfig(json{
                {"bots", {{{"id", "rev"}, {"type", "onebot"}, {"connection", "reverse"}, {"port", 6800}, {"relay", relay}}}},
                {"connections", {{{"id", "cli"}, {"type", "ws_client"}, {"url", "ws://localhost:" + std::to_string(port) + "/"}, {"bots", bots}}}},
            });
            return false;
        } catch (const std::exception&) { return true; }
    };
    CHECK(reverseLoop(true, 6800, {}));
    CHECK(reverseLoop(true, 6800, {"rev"}));
    CHECK(!reverseLoop(true, 6800, {"other"}));
    CHECK(!reverseLoop(true, 6801, {}));
    CHECK(!reverseLoop(false, 6800, {}));

    // 未开启透传或连接停用时不误报自环。
    const auto okDisabled = parseConfig(json{
        {"bots", {{{"id", "ob"}, {"type", "onebot"}, {"connection", "forward"}, {"url", "ws://localhost:6700/"}, {"relay", false}}}},
        {"connections", {{{"id", "ws"}, {"type", "ws_server"}, {"host", "127.0.0.1"}, {"port", 6700}}}},
    });
    CHECK_EQ(okDisabled.bots.size(), std::size_t(1));
}

TEST(OneBotRelayIsolationAndHotToggle) {
    auto store = std::make_shared<Store>(":memory:");
    Config cfg;
    BotConfig b;
    b.id = "ob1"; b.name = "NapCat上游"; b.type = "onebot"; b.connection = "reverse"; b.host = "127.0.0.1"; b.port = 0; b.relay = false;
    cfg.bots.push_back(b);
    auto hub = std::make_shared<Hub>(cfg, store, nullptr);
    hub->init();

    // 直接创建非透传 LegacyClient 挂载进 Hub（不绑端口）。
    std::vector<LegacyMessage> boundMsgs;
    cfg.bots[0].enabled = false;
    hub->apply(cfg);
    // 用 start() 路径测试热更新：改用 port=0 不会实际 listen，改测试 direct apply 逻辑：
    // 直接测 LegacyClient 独立隔离与 Hub::apply 热更新开关。
    std::vector<json> relayed;
    auto client = std::make_shared<LegacyClient>(b, LegacyClient::Hooks{
        [&](const LegacyMessage& m) { boundMsgs.push_back(m); },
        [&](const json& ev) { relayed.push_back(ev); },
        {}
    }, nullptr);
    std::vector<std::string> sentUpstream;
    const auto sid = client->attachSession([&](const std::string& raw) { sentUpstream.push_back(raw); return true; }, 20001);
    CHECK(sid > 0);

    // relay=false 时：群消息照常触发官民绑定，但绝不透传事件、也拒绝动作。
    client->receiveRaw(json{
        {"post_type", "message"}, {"message_type", "group"}, {"self_id", 20001},
        {"group_id", 8888}, {"user_id", 7777}, {"message", ".bind 暗号"}, {"sender", {{"role", "member"}}}
    }.dump());
    CHECK_EQ(boundMsgs.size(), std::size_t(1));
    CHECK_EQ(boundMsgs[0].text, std::string(".bind 暗号"));
    CHECK(relayed.empty());

    json blockedResp;
    client->handle("get_login_info", json::object(), [&](json r) { blockedResp = std::move(r); });
    CHECK_EQ(blockedResp.value("retcode", 0), 1400);
    CHECK(sentUpstream.empty());

    // 就地热开启 relay=true：不重连，立即开始透传事件与动作。
    b.relay = true;
    client->update(b);
    CHECK(client->relayEnabled());
    CHECK(client->online());

    client->receiveRaw(json{
        {"post_type", "message"}, {"message_type", "group"}, {"self_id", 20001},
        {"group_id", 8888}, {"user_id", 7777}, {"message", "hello"}, {"sender", {{"role", "member"}}}
    }.dump());
    CHECK_EQ(boundMsgs.size(), std::size_t(2));
    CHECK_EQ(relayed.size(), std::size_t(1));
    CHECK_EQ(client->received(), uint64_t(1));

    // 就地热关闭 relay=false：挂起动作立即失败清理。
    json pendingErr;
    client->handle("get_login_info", json::object(), [&](json r) { pendingErr = std::move(r); });
    CHECK_EQ(sentUpstream.size(), std::size_t(1));
    b.relay = false;
    client->update(b);
    CHECK_EQ(pendingErr.value("retcode", 0), 1200);
}

TEST(OneBotRelayEventsBidirectionalFormatAndMetaSuppression) {
    auto store = std::make_shared<Store>(":memory:");
    Config cfg;
    auto hub = std::make_shared<Hub>(cfg, store, nullptr);
    hub->init();

    BotConfig b;
    b.id = "ob_relay"; b.name = "上游"; b.type = "onebot"; b.relay = true;
    auto client = std::make_shared<LegacyClient>(b, LegacyClient::Hooks{
        {},
        [&](const json& ev) { hub->emit(b.id, ev); },
        {}
    }, nullptr);
    client->attachSession([](const std::string&) { return true; }, 30001);

    ConnectionConfig cArr; cArr.id = "arr"; cArr.messageFormat = "array"; cArr.reportSelf = false;
    ConnectionConfig cStr; cStr.id = "str"; cStr.messageFormat = "string"; cStr.reportSelf = true;
    std::vector<json> arrEvents, strEvents;
    hub->addSink(cArr, {}, [&](const json& e) { arrEvents.push_back(e); });
    hub->addSink(cStr, {}, [&](const json& e) { strEvents.push_back(e); });

    // 1. 上游 meta_event（heartbeat / lifecycle）不直接透传，避免双份心跳。
    client->receiveRaw(json{{"post_type", "meta_event"}, {"meta_event_type", "heartbeat"}, {"self_id", 30001}, {"interval", 5000}}.dump());
    client->receiveRaw(json{{"post_type", "meta_event"}, {"meta_event_type", "lifecycle"}, {"sub_type", "connect"}, {"self_id", 30001}}.dump());
    CHECK(arrEvents.empty());
    CHECK(strEvents.empty());

    // 2. 上游发来 string（CQ 码）消息 → array 下游自动解析成消息段数组，string 下游原样透传。
    client->receiveRaw(json{
        {"post_type", "message"}, {"message_type", "group"}, {"sub_type", "normal"},
        {"self_id", 30001}, {"group_id", 9001}, {"user_id", 42}, {"message_id", 101},
        {"message", "[CQ:at,qq=30001] hi &amp; ok"}, {"message_format", "string"}, {"napcat_ext", "kept"}
    }.dump());
    CHECK_EQ(arrEvents.size(), std::size_t(1));
    CHECK_EQ(strEvents.size(), std::size_t(1));
    CHECK(arrEvents[0]["message"].is_array());
    CHECK_EQ(arrEvents[0]["message"].size(), std::size_t(2));
    CHECK_EQ(arrEvents[0]["message"][0]["type"].get<std::string>(), std::string("at"));
    CHECK_EQ(arrEvents[0]["message"][1]["data"]["text"].get<std::string>(), std::string(" hi & ok"));
    CHECK_EQ(arrEvents[0]["message_format"].get<std::string>(), std::string("array"));
    CHECK_EQ(arrEvents[0]["napcat_ext"].get<std::string>(), std::string("kept"));
    CHECK(strEvents[0]["message"].is_string());
    CHECK_EQ(strEvents[0]["message"].get<std::string>(), std::string("[CQ:at,qq=30001] hi &amp; ok"));
    CHECK_EQ(strEvents[0]["message_format"].get<std::string>(), std::string("string"));

    // 3. 上游发来 array 消息 → string 下游自动转成 CQ 码。
    client->receiveRaw(json{
        {"post_type", "message"}, {"message_type", "private"}, {"sub_type", "friend"},
        {"self_id", 30001}, {"user_id", 42}, {"message_id", 102},
        {"message", json::array({json{{"type", "text"}, {"data", {{"text", "a[b]"}}}}})}
    }.dump());
    CHECK_EQ(strEvents.size(), std::size_t(2));
    CHECK_EQ(strEvents[1]["message"].get<std::string>(), std::string("a&#91;b&#93;"));
    CHECK_EQ(strEvents[1]["message_format"].get<std::string>(), std::string("string"));

    // 4. message_sent 仅送给 report_self=true 的连接。
    client->receiveRaw(json{
        {"post_type", "message_sent"}, {"message_type", "group"}, {"self_id", 30001},
        {"group_id", 9001}, {"user_id", 30001}, {"message", "self msg"}
    }.dump());
    CHECK_EQ(arrEvents.size(), std::size_t(2));
    CHECK_EQ(strEvents.size(), std::size_t(3));

    // 5. notice / request 完整保留扩展字段。
    client->receiveRaw(json{
        {"post_type", "notice"}, {"notice_type", "notify"}, {"sub_type", "poke"},
        {"group_id", 9001}, {"user_id", 42}, {"target_id", 30001}, {"raw_info", json::array({json{{"txt", "戳了戳"}}})}
    }.dump());
    CHECK_EQ(arrEvents.size(), std::size_t(3));
    CHECK_EQ(arrEvents[2]["self_id"].get<int64_t>(), int64_t(30001));
    CHECK_EQ(arrEvents[2]["raw_info"][0]["txt"].get<std::string>(), std::string("戳了戳"));

    // 6. Hub::formatted 不会误改失败响应里的 error message 字符串。
    const auto errFormatted = Hub::formatted(Relay::failed(1400, "invalid param"), false);
    CHECK(errFormatted["message"].is_string());
    CHECK_EQ(errFormatted["message"].get<std::string>(), std::string("invalid param"));
}

TEST(OneBotRelayActionEchoIsolationStreamTimeoutAndDisconnect) {
    BotConfig b;
    b.id = "ob_act"; b.name = "NapCat"; b.type = "onebot"; b.relay = true;
    auto client = std::make_shared<LegacyClient>(b, LegacyClient::Hooks{}, nullptr);
    std::vector<json> upstreamSent;
    const auto s1 = client->attachSession([&](const std::string& raw) {
        upstreamSent.push_back(json::parse(raw));
        return true;
    }, 40001);

    // 1. 两个并发动作在下游即便有相同语义，上游获得互不冲突的内部 echo，乱序回包也能精确匹配。
    json r1, r2;
    client->handle("send_like", {{"user_id", 111}, {"times", 5}}, [&](json r) { r1 = std::move(r); });
    client->handle("send_group_msg_async", {{"group_id", 222}, {"message", "yo"}}, [&](json r) { r2 = std::move(r); });
    CHECK_EQ(upstreamSent.size(), std::size_t(2));
    CHECK_EQ(upstreamSent[0]["action"].get<std::string>(), std::string("send_like"));
    CHECK_EQ(upstreamSent[1]["action"].get<std::string>(), std::string("send_group_msg_async"));
    const std::string echo1 = upstreamSent[0]["echo"].get<std::string>();
    const std::string echo2 = upstreamSent[1]["echo"].get<std::string>();
    CHECK(echo1 != echo2);

    // 乱序先回第 2 个，再回第 1 个。
    client->receiveRaw(json{{"status", "ok"}, {"retcode", 0}, {"data", {{"message_id", 999}}}, {"echo", echo2}}.dump());
    CHECK_EQ(r2["data"]["message_id"].get<int>(), 999);
    CHECK_EQ(client->sent(), uint64_t(1));
    CHECK(r1.is_null());
    client->receiveRaw(json{{"status", "ok"}, {"retcode", 0}, {"data", nullptr}, {"echo", echo1}}.dump());
    CHECK_EQ(r1["status"].get<std::string>(), std::string("ok"));

    // 2. 多帧流式动作（download_file_stream）：中间帧走 streamSink 且续期，最终帧完成 done。
    std::vector<json> chunks;
    json streamDone;
    client->handle("download_file_stream", {{"file", "a.bin"}}, [&](json r) { streamDone = std::move(r); },
        [&](const json& pkt) { chunks.push_back(pkt); }, 5);
    const std::string echoStream = upstreamSent.back()["echo"].get<std::string>();
    client->receiveRaw(json{{"status", "ok"}, {"retcode", 0}, {"stream", "stream-action"}, {"echo", echoStream},
        {"data", {{"type", "stream"}, {"data_type", "file_info"}, {"file_name", "a.bin"}, {"file_size", 4}}}}.dump());
    client->receiveRaw(json{{"status", "ok"}, {"retcode", 0}, {"stream", "stream-action"}, {"echo", echoStream},
        {"data", {{"type", "stream"}, {"data_type", "file_chunk"}, {"index", 0}, {"data", "YWJjZA=="}}}}.dump());
    CHECK_EQ(chunks.size(), std::size_t(2));
    CHECK_EQ(chunks[0]["data_type"].get<std::string>(), std::string("file_info"));
    CHECK_EQ(chunks[1]["data_type"].get<std::string>(), std::string("file_chunk"));
    CHECK(streamDone.is_null());
    client->receiveRaw(json{{"status", "ok"}, {"retcode", 0}, {"stream", "stream-action"}, {"echo", echoStream},
        {"data", {{"type", "response"}, {"data_type", "file_complete"}, {"total_chunks", 1}, {"total_bytes", 4}}}}.dump());
    CHECK_EQ(streamDone["data"]["data_type"].get<std::string>(), std::string("file_complete"));

    // 3. 单帧流式动作（upload_file_stream 返回 type="stream", status="chunk_received"）不能挂死。
    json upDone;
    client->handle("upload_file_stream", {{"stream_id", "u1"}, {"chunk_index", 0}, {"total_chunks", 2}, {"chunk_data", "YQ=="}},
        [&](json r) { upDone = std::move(r); });
    const std::string echoUp = upstreamSent.back()["echo"].get<std::string>();
    client->receiveRaw(json{{"status", "ok"}, {"retcode", 0}, {"stream", "stream-action"}, {"echo", echoUp},
        {"data", {{"type", "stream"}, {"stream_id", "u1"}, {"status", "chunk_received"}, {"received_chunks", 1}, {"total_chunks", 2}}}}.dump());
    CHECK_EQ(upDone["data"]["status"].get<std::string>(), std::string("chunk_received"));

    // 4. 快速操作透传为 .handle_quick_operation。
    const auto beforeQuick = upstreamSent.size();
    client->quickOperation(json{{"post_type", "message"}, {"message_id", 7}}, json{{"reply", "pong"}});
    CHECK_EQ(upstreamSent.size(), beforeQuick + 1);
    CHECK_EQ(upstreamSent.back()["action"].get<std::string>(), std::string(".handle_quick_operation"));
    CHECK_EQ(upstreamSent.back()["params"]["operation"]["reply"].get<std::string>(), std::string("pong"));

    // 5. 超时自动回收。
    json timedOut;
    client->handle("slow_action", json::object(), [&](json r) { timedOut = std::move(r); }, {}, 2);
    client->sweepTimeouts(std::chrono::steady_clock::now() + std::chrono::seconds(3));
    CHECK_EQ(timedOut.value("retcode", 0), 1200);

    // 上传要等文件传完，等待上限 10 分钟；其他动作仍是 60 秒。
    json uploaded, normal;
    const auto began = std::chrono::steady_clock::now();
    client->handle("upload_group_file", {{"group_id", 1}, {"file", "a.txt"}}, [&](json r) { uploaded = std::move(r); });
    const std::string echoUpload = upstreamSent.back()["echo"].get<std::string>();
    client->handle("send_group_msg", {{"group_id", 1}, {"message", "x"}}, [&](json r) { normal = std::move(r); });
    client->sweepTimeouts(began + std::chrono::seconds(65));
    CHECK_EQ(normal.value("retcode", 0), 1200);
    client->sweepTimeouts(began + std::chrono::seconds(590));
    CHECK(uploaded.is_null());
    client->receiveRaw(json{{"status", "ok"}, {"retcode", 0}, {"data", {{"file_id", "f1"}}}, {"echo", echoUpload}}.dump());
    CHECK_EQ(uploaded["data"]["file_id"].get<std::string>(), std::string("f1"));
    json uploadTimeout;
    client->handle("upload_private_file_async", {{"user_id", 1}, {"file", "a.txt"}}, [&](json r) { uploadTimeout = std::move(r); });
    client->sweepTimeouts(std::chrono::steady_clock::now() + std::chrono::seconds(605));
    CHECK_EQ(uploadTimeout.value("retcode", 0), 1200);
    CHECK_EQ(LegacyClient::actionTimeoutSec("download_file"), 60);
    CHECK_EQ(LegacyClient::actionTimeoutSec("upload_file_stream"), 60);

    // 6. 上游重连切换会话或断开连接时，旧会话挂起动作立即返回 1200。
    json switched;
    client->handle("pending_on_s1", json::object(), [&](json r) { switched = std::move(r); });
    const auto s2 = client->attachSession([](const std::string&) { return true; }, 40001);
    CHECK(s2 != s1);
    CHECK_EQ(switched.value("retcode", 0), 1200);
    // 旧会话迟到的 Close 不会把新会话 s2 标离线。
    client->detachSession(s1);
    CHECK(client->online());

    json disconnected;
    client->handle("pending_on_s2", json::object(), [&](json r) { disconnected = std::move(r); });
    client->detachSession(s2);
    CHECK(!client->online());
    CHECK_EQ(disconnected.value("retcode", 0), 1200);
}

TEST(OneBotRelayToleratesNullFields) {
    auto store = std::make_shared<Store>(":memory:");
    auto hub = std::make_shared<Hub>(Config{}, store, nullptr);
    hub->init();
    BotConfig b;
    b.id = "ob_null"; b.type = "onebot"; b.relay = true;
    std::vector<LegacyMessage> bound;
    std::vector<json> events, strings;
    ConnectionConfig cStr; cStr.id = "str"; cStr.messageFormat = "string";
    hub->addSink(cStr, {}, [&](const json& e) { strings.push_back(e); });
    auto client = std::make_shared<LegacyClient>(b, LegacyClient::Hooks{
        [&](const LegacyMessage& m) { bound.push_back(m); },
        [&](const json& e) { events.push_back(e); hub->emit("ob_null", e); }, {}}, nullptr);
    std::vector<json> sent;
    client->attachSession([&](const std::string& raw) { sent.push_back(json::parse(raw)); return true; }, 70001);

    // 上游的字段可能是 null：按没有处理，事件照常转发，不能抛出异常（在网络线程里会终止整个进程）。
    const json base{{"post_type", "message"}, {"message_type", "group"}, {"self_id", 70001}, {"group_id", 1}, {"user_id", 2}, {"message", "hi"}};
    json e = base; e["sender"] = {{"role", nullptr}, {"card", nullptr}};
    client->receiveRaw(e.dump());
    CHECK_EQ(bound.size(), std::size_t(1));
    CHECK_EQ(bound[0].role, std::string("member"));
    e = base; e["message_type"] = nullptr; client->receiveRaw(e.dump());
    e = base; e["message"] = json::array({json{{"type", nullptr}, {"data", nullptr}}, json{{"type", "text"}, {"data", {{"text", nullptr}}}}}); client->receiveRaw(e.dump());
    e = base; e.erase("message"); e["raw_message"] = nullptr; client->receiveRaw(e.dump());
    CHECK_EQ(events.size(), std::size_t(4));
    CHECK_EQ(strings.size(), std::size_t(4));
    const auto vars = hub->variablesForLegacy(client.get(), &events[0]);
    CHECK_EQ(vars.at("sender"), std::string());

    // 回应里的 null 与字符串 retcode 也要给下游一个完整的结果。
    auto reply = [&](json r) {
        json out;
        client->handle("any", json::object(), [&](json x) { out = std::move(x); });
        r["echo"] = sent.back()["echo"];
        client->receiveRaw(r.dump());
        return out;
    };
    auto r = reply({{"status", "ok"}, {"retcode", 0}, {"data", nullptr}, {"message", nullptr}, {"stream", nullptr}});
    CHECK_EQ(r["status"], json("ok")); CHECK_EQ(r["message"], json("")); CHECK_EQ(r["wording"], json("")); CHECK_EQ(r["stream"], json("normal-action"));
    r = reply({{"status", nullptr}, {"retcode", "0"}});
    CHECK_EQ(r["status"], json("ok")); CHECK_EQ(r["retcode"], json(0));
    r = reply({{"status", "failed"}, {"retcode", nullptr}, {"message", "不行"}});
    CHECK_EQ(r["retcode"], json(1200)); CHECK_EQ(r["wording"], json("不行"));
    r = reply({{"status", nullptr}, {"retcode", 100}});
    CHECK_EQ(r["status"], json("failed"));

    // 转换回应时出错：下游仍收到失败结果，不会一直等。
    int calls = 0; json last;
    client->handle("any", json::object(), [&](json x) { last = std::move(x); if (++calls == 1) throw std::runtime_error("boom"); });
    client->receiveRaw(json{{"status", "ok"}, {"retcode", 0}, {"echo", sent.back()["echo"]}}.dump());
    CHECK_EQ(calls, 2);
    CHECK_EQ(last.value("retcode", 0), 1200);
}

TEST(OneBotRelayCustomRepliesAndPassThrough) {
    const auto tmpDir = std::filesystem::temp_directory_path() / ("catofficial-ob-reply-" + std::to_string(std::time(nullptr)));
    std::filesystem::remove_all(tmpDir);
    auto replies = std::make_shared<ReplyService>(tmpDir / "replies.json");

    ReplyRule rStop;
    rStop.name = "拦截回复"; rStop.conditions = {{"keyword", "ping"}}; rStop.results = {"pong {sender} from {bot_name}"};
    rStop.weights = {1}; rStop.passThrough = false;
    replies->save(rStop);

    ReplyRule rPass;
    rPass.name = "透传回复"; rPass.conditions = {{"keyword", "hello"}}; rPass.results = {"hi {sender_id}"};
    rPass.weights = {1}; rPass.passThrough = true;
    replies->save(rPass);

    ReplyRule rOther;
    rOther.name = "仅他号"; rOther.conditions = {{"keyword", "only_other"}}; rOther.results = {"no"};
    rOther.weights = {1}; rOther.bots = {"other_bot"}; rOther.passThrough = false;
    replies->save(rOther);

    auto store = std::make_shared<Store>(":memory:");
    Config cfg;
    BotConfig b;
    b.id = "ob_cr"; b.name = "中继号"; b.type = "onebot"; b.connection = "forward"; b.url = "ws://127.0.0.1:1"; b.relay = true; b.enabled = true;
    cfg.bots.push_back(b);
    auto hub = std::make_shared<Hub>(cfg, store, nullptr);
    hub->init();
    hub->setReplies(replies);
    hub->start();

    auto client = hub->legacy("ob_cr");
    CHECK(client != nullptr);
    std::vector<json> upstreamSent;
    client->attachSession([&](const std::string& raw) { upstreamSent.push_back(json::parse(raw)); return true; }, 50001);

    ConnectionConfig c; c.id = "down"; c.messageFormat = "array";
    std::vector<json> downstream;
    hub->addSink(c, {}, [&](const json& e) { downstream.push_back(e); });

    // 1. 命中 pass_through=false：回复上游，不再推下游。
    client->receiveRaw(json{
        {"post_type", "message"}, {"message_type", "group"}, {"self_id", 50001},
        {"group_id", 7001}, {"user_id", 9001}, {"message", "ping"},
        {"sender", {{"nickname", "小猫"}, {"card", "群猫"}}}
    }.dump());
    CHECK_EQ(upstreamSent.size(), std::size_t(1));
    CHECK_EQ(upstreamSent[0]["action"].get<std::string>(), std::string("send_group_msg"));
    CHECK_EQ(upstreamSent[0]["params"]["group_id"].get<int64_t>(), int64_t(7001));
    CHECK_EQ(upstreamSent[0]["params"]["message"][0]["data"]["text"].get<std::string>(), std::string("pong 小猫 from 中继号"));
    CHECK(downstream.empty());

    // 2. 命中 pass_through=true：回复上游，同时原样推下游。
    client->receiveRaw(json{
        {"post_type", "message"}, {"message_type", "private"}, {"self_id", 50001},
        {"user_id", 9002}, {"message", "hello"},
        {"sender", {{"nickname", "希亚"}}}
    }.dump());
    CHECK_EQ(upstreamSent.size(), std::size_t(2));
    CHECK_EQ(upstreamSent[1]["action"].get<std::string>(), std::string("send_private_msg"));
    CHECK_EQ(upstreamSent[1]["params"]["user_id"].get<int64_t>(), int64_t(9002));
    CHECK_EQ(upstreamSent[1]["params"]["message"][0]["data"]["text"].get<std::string>(), std::string("hi 9002"));
    CHECK_EQ(downstream.size(), std::size_t(1));

    // 3. 规则限定了其他机器人：不拦截，直接透传下游。
    client->receiveRaw(json{
        {"post_type", "message"}, {"message_type", "group"}, {"self_id", 50001},
        {"group_id", 7001}, {"user_id", 9001}, {"message", "only_other"}
    }.dump());
    CHECK_EQ(upstreamSent.size(), std::size_t(2));
    CHECK_EQ(downstream.size(), std::size_t(2));

    hub->stop();
    std::filesystem::remove_all(tmpDir);
}

TEST(OneBotRelayHubRoutingAndHttpWsEndToEnd) {
    auto store = std::make_shared<Store>(":memory:");
    Config cfg;
    BotConfig b;
    b.id = "ob_e2e"; b.name = "透传上游"; b.type = "onebot"; b.connection = "forward"; b.url = "ws://127.0.0.1:1"; b.relay = true; b.enabled = true;
    cfg.bots.push_back(b);
    auto hub = std::make_shared<Hub>(cfg, store, nullptr);
    hub->init();
    hub->start();

    auto client = hub->legacy("ob_e2e");
    CHECK(client != nullptr);
    // 模拟上游即时响应动作（含普通动作、流式动作与 string 格式返回）。
    client->attachSession([weak = std::weak_ptr<LegacyClient>(client)](const std::string& raw) {
        const auto req = json::parse(raw);
        const auto action = req.value("action", std::string());
        const auto echo = req.value("echo", std::string());
        std::thread([weak, action, echo]() {
            auto self = weak.lock();
            if (!self) return;
            if (action == "get_msg") {
                self->receiveRaw(json{
                    {"status", "ok"}, {"retcode", 0}, {"echo", echo},
                    {"data", {{"message_type", "group"}, {"message_id", 55}, {"message", "[CQ:face,id=1]hi"}, {"message_format", "string"}}}
                }.dump());
            } else if (action == "test_download_stream") {
                self->receiveRaw(json{
                    {"status", "ok"}, {"retcode", 0}, {"stream", "stream-action"}, {"echo", echo},
                    {"data", {{"type", "stream"}, {"data_type", "data_chunk"}, {"data", "chunk-1"}}}
                }.dump());
                self->receiveRaw(json{
                    {"status", "ok"}, {"retcode", 0}, {"stream", "stream-action"}, {"echo", echo},
                    {"data", {{"type", "response"}, {"data_type", "data_complete"}, {"data", "done"}}}
                }.dump());
            } else {
                self->receiveRaw(json{
                    {"status", "ok"}, {"retcode", 0}, {"echo", echo},
                    {"data", {{"echoed_action", action}}}
                }.dump());
            }
        }).detach();
        return true;
    }, 60001);

    ConnectionConfig conn;
    conn.id = "http_e2e"; conn.type = "http_server"; conn.host = "127.0.0.1"; conn.port = 0; conn.messageFormat = "array";
    CHECK_EQ(hub->endpointsFor(conn).size(), std::size_t(1));
    CHECK_EQ(hub->endpointsFor(conn)[0].selfId(), int64_t(60001));

    // 1. HTTP 动作透传 + 响应体自动 string → array 转换。
    HttpRequestData req;
    req.method = "POST"; req.uri = "/get_msg"; req.body = R"({"message_id":55,"echo":"cli-1"})";
    const auto res = handleHttpAction(hub, conn, req);
    CHECK_EQ(res.status, 200);
    const auto body = json::parse(res.body);
    CHECK_EQ(body["echo"].get<std::string>(), std::string("cli-1"));
    CHECK(body["data"]["message"].is_array());
    CHECK_EQ(body["data"]["message"][0]["type"].get<std::string>(), std::string("face"));
    CHECK_EQ(body["data"]["message_format"].get<std::string>(), std::string("array"));

    // 2. HTTP 流式动作透传（\r\n\r\n 分帧）。
    HttpRequestData sreq;
    sreq.method = "POST"; sreq.uri = "/test_download_stream"; sreq.body = R"({"echo":"st-1"})";
    std::vector<std::string> frames;
    const auto sres = handleHttpAction(hub, conn, sreq, [&](const std::string& f) { frames.push_back(f); });
    CHECK(sres.alreadyStreamed);
    CHECK_EQ(frames.size(), std::size_t(2));
    CHECK_EQ(json::parse(frames[0])["data"]["data"].get<std::string>(), std::string("chunk-1"));
    CHECK_EQ(json::parse(frames[0])["echo"].get<std::string>(), std::string("st-1"));
    CHECK_EQ(json::parse(frames[1])["data"]["data"].get<std::string>(), std::string("done"));

    // 3. WS dispatchAction 透传任意扩展动作。
    std::promise<std::string> wsDone;
    auto wsFut = wsDone.get_future();
    dispatchAction(hub, conn, 60001, R"({"action":"custom_upstream_api","params":{"k":1},"echo":"ws-9"})",
        [&](const std::string& s) { wsDone.set_value(s); });
    CHECK(wsFut.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    const auto wsJson = json::parse(wsFut.get());
    CHECK_EQ(wsJson["echo"].get<std::string>(), std::string("ws-9"));
    CHECK_EQ(wsJson["data"]["echoed_action"].get<std::string>(), std::string("custom_upstream_api"));

    hub->stop();
}

}  // namespace

/// 参数为测试名的一部分时只跑匹配的测试。
int main(int argc, char** argv) {
    for (auto& [name, fn] : tests()) {
        if (argc > 1 && name.find(argv[1]) == std::string::npos) continue;
        const int before = failures;
        try { fn(); } catch (const std::exception& e) { ++failures; std::cerr << name << " 抛出异常：" << e.what() << "\n"; }
        std::cout << (failures == before ? "  OK   " : "  FAIL ") << name << "\n";
    }
    std::cout << checks << " 项检查，" << failures << " 项失败\n";
    return failures == 0 ? 0 : 1;
}
