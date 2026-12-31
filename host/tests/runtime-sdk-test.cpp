#include "runtime-sdk-cpp.h"
#include "runtime-sdk.hpp"
#include "envelope.h"
#include "dispatch/runtime-internal.h"
#include "host-registry/host-record.h"
#include "host-registry/snapshot.h"
#include <new>
#include "protocol/core/init-client-task.h"
#include "protocol/core/init-host-task.h"
#include "protocol/core/query-host-info-reply.h"
#include "task/task-call-stack.h"
#include "task/task-replies.h"
#ifdef _WIN32
#include "host-manager/host-registry-writer.h"
#endif
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static int failures = 0;
#define CHECK(condition)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(condition))                                                                                              \
        {                                                                                                              \
            ++failures;                                                                                                \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);                                           \
        }                                                                                                              \
    } while (0)
struct Received
{
    uint32_t client;
    runtime_envelope_t envelope;
    std::vector<uint8_t> payload;
};
static std::vector<Received> received;
static runtime_sdk_library_t library = {};
static int callbackContext = 0;

static void RUNTIME_SDK_CALL callback(void *userData, uint32_t clientId, const runtime_envelope_t *envelope)
{
    CHECK(userData == &callbackContext);
    CHECK(envelope != NULL);
    Received item = {clientId, *envelope, {}};
    if (envelope->payloadLen)
    {
        item.payload.assign(envelope->payload, envelope->payload + envelope->payloadLen);
    }
    received.push_back(item);
}

static void RUNTIME_SDK_CALL countCallback(void *userData, uint32_t, const runtime_envelope_t *)
{
    ++*static_cast<int *>(userData);
}

static envelope_t envelope(uint64_t id, uint16_t type = RUNTIME_MESSAGE_REQUEST)
{
    envelope_t result = {};
    result.version = envelope_proto_version();
    result.type = type;
    result.ctrl = RUNTIME_CTRL_NONE;
    result.id = id;
    result.flag = 42U;
    return result;
}

/** 验证 48 字节小端定长信封线格式编解码与边界条件 */
static void checkWire()
{
    const uint8_t payload[] = {0, 255, 128};
    const uint8_t golden[] = {1,    0,    0,    0,    1,    0,    0x10, 0,    0x12, 0x34, 0x56, 0x78, 0x09,
                              0x00, 0x00, 0x00, 0x34, 0x12, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x10, 0x32,
                              0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe, 0,    0,    0,    0,    0,    0,    0,
                              0,    0x98, 0xba, 0xdc, 0xfe, 3,    0,    0,    0,    0,    255,  128};
    envelope_t input = envelope(UINT64_C(0x0000000978563412));
    input.ctrl = RUNTIME_CTRL_EXPECT_REPLY;
    input.seq = UINT64_C(0x0000000500001234);
    input.causalityId = UINT64_C(0xfedcba9876543210);
    input.flag = 0xfedcba98U;
    input.payload = payload;
    input.payloadLen = sizeof(payload);
    uint8_t *encoded = NULL;
    uint32_t written = 99;
    CHECK(envelope_encode(&input, encoded, &written));
    CHECK(written == sizeof(golden));
    uint8_t header[48] = {};
    CHECK(envelope_encode_header(&input, header, sizeof(header)) == sizeof(header));
    CHECK(std::memcmp(header, encoded, sizeof(header)) == 0);
    CHECK(std::memcmp(encoded, golden, sizeof(golden)) == 0);
    CHECK(envelope_payload_id(encoded, written) == UINT64_C(0x0000000978563412));
    CHECK(envelope_payload_seq(encoded, written) == UINT64_C(0x0000000500001234));
    envelope_t output = {};
    CHECK(envelope_decode(encoded, written, &output));
    CHECK(output.causalityId == input.causalityId && output.reserved == 0ULL);
    CHECK(output.id == input.id && output.type == input.type && output.ctrl == input.ctrl && output.seq == input.seq &&
          output.flag == input.flag);
    // SDK 只暴露业务字段，借用原始载荷，不改写线格式控制位。
    output.ctrl |= ENVELOPE_CTRL_SYNC;
    const auto message = runtime_message_view(output);
    CHECK(message.type == RUNTIME_MESSAGE_REQUEST && message.ctrl == RUNTIME_CTRL_EXPECT_REPLY);
    CHECK(message.id == output.id && message.seq == output.seq && message.flag == output.flag);
    CHECK(message.payload == output.payload && message.payloadLen == output.payloadLen);
    CHECK((output.ctrl & ENVELOPE_CTRL_SYNC) != 0);
    CHECK(envelope_header_size(0U) == 48U);
    CHECK(envelope_header_size(input.version) == 48U);
    CHECK(output.payload == encoded + envelope_header_size(input.version));
    CHECK(output.payloadLen == sizeof(payload) && std::memcmp(output.payload, payload, sizeof(payload)) == 0);
    for (uint32_t len = 0; len < sizeof(golden); ++len)
    {
        CHECK(!envelope_decode(golden, len, &output));
    }
    CHECK(!envelope_decode(encoded, written + 1, &output));
    CHECK(output.id == 0 && output.payloadLen == 0 && output.payload == NULL);
    CHECK(!envelope_decode(encoded, written, NULL));
    delete[] encoded;
    encoded = NULL;
    CHECK(envelope_encode(&input, encoded, &written));
    CHECK(written == sizeof(golden));
    delete[] encoded;
    encoded = NULL;
    input.payloadLen = UINT32_MAX;
    CHECK(!envelope_encode(&input, encoded, &written));
    CHECK(envelope_encode_header(&input, header, sizeof(header)) == 0U);
}

/** 验证宿主记录的 JSON 往返、字段范围和异常输入处理。 */
static void checkHostRecordJson()
{
    using rapidlink::detail::parseHostRecordJson;
    using rapidlink::detail::serializeHostRecordJson;
    rapidlink::HostRecord record;
    CHECK(parseHostRecordJson(R"({"hostPort":12500,"processId":1,"unknown":[{"nested":true}]})", record));
    CHECK(record.envelopeProtoVersion == 1U && record.hostType.empty() && record.metadata.empty());

    // 两种已有发现入口分别保持原来的字段顺序，握手专属字段不会写入列表。
    record.hostType = "CAD";
    record.metadata = {0, 255, 1};
    CHECK(rapidlink::serializeHostListJson({record}) ==
          R"({"magic":"RAPIDLINK_V1","hosts":[{"hostPort":12500,"processId":1,"envelopeProtoVersion":1,)"
          R"("hostType":"CAD","metadata":"AP8B","metadataEncoding":"base64"}]})");
    CHECK(rapidlink::serializeHostListJson({record}, rapidlink::HostFieldOrder::ClientList) ==
          R"({"magic":"RAPIDLINK_V1","hosts":[{"hostPort":12500,"hostType":"CAD","processId":1,)"
          R"("envelopeProtoVersion":1,"metadata":"AP8B","metadataEncoding":"base64"}]})");
    CHECK(rapidlink::serializeHostListJson({}) == R"({"magic":"RAPIDLINK_V1","hosts":[]})");

    const char *escapedRecord =
        R"({"hostPort":12501,"processId":2,"hostType":"CAD\"\\\ud83d\ude80","metadata":"\u4e2d\n"})";
    CHECK(parseHostRecordJson(escapedRecord, record));
    CHECK(record.hostType == "CAD\"\\\xF0\x9F\x9A\x80");
    CHECK(std::string(record.metadata.begin(), record.metadata.end()) == "\xE4\xB8\xAD\n");
    const std::string text = serializeHostRecordJson(record);
    rapidlink::HostRecord copy;
    CHECK(parseHostRecordJson(text, copy));
    CHECK(copy.hostType == record.hostType && copy.metadata == record.metadata);
    CHECK(!parseHostRecordJson(text + '\0' + "tail", copy));
    for (const char *invalid :
         {"[]", "{}", R"({"hostPort":12500})", R"({"hostPort":1,"processId":0})", R"({"hostPort":1,"processId":1,})",
          R"({"hostPort":1,"processId":1}tail)", R"({"hostPort":2147483648,"processId":1})",
          R"({"hostPort":1,"processId":4294967296})", R"({"hostPort":1,"processId":1,"envelopeProtoVersion":0})",
          R"({"hostPort":1,"processId":1,"metadata":[]})", R"({"hostPort":1,"processId":1,"metadataEncoding":1})",
          R"({"hostPort":1,"processId":1,"hostType":"\ud83d"})"})
    {
        CHECK(!parseHostRecordJson(invalid, copy));
    }

    /** 这些二进制序列具有 UTF-8 的外形，但不能作为 JSON 文本输出。 */
    for (const auto &bytes : std::vector<std::vector<uint8_t>>{
             {0xE0, 0x80, 0x80}, {0xED, 0xA0, 0x80}, {0xF0, 0x80, 0x80, 0x80}, {0xF4, 0x90, 0x80, 0x80}})
    {
        record.metadata = bytes;
        CHECK(parseHostRecordJson(serializeHostRecordJson(record), copy));
        CHECK(copy.metadata == bytes);
    }
}

/** 连接 ID 与协商能力仅用于握手，宿主身份字段与发现记录一致。 */
static void checkHostInfoProtocol()
{
    rapidlink::FInitHostTask hello;
    hello.host.hostPort = 12501;
    hello.host.processId = 2U;
    hello.host.hostType = "CAD";
    hello.clientId = 7U;
    rapidlink::FQueryHostInfoReply query;
    rapidlink::FInitClientTask client;
    const auto parseClient = [&](const std::string &json) {
        return client.parse(reinterpret_cast<const uint8_t *>(json.data()), static_cast<uint32_t>(json.size()));
    };

    CHECK(hello.flag() == 0xFFFF0001U && client.flag() == 0xFFFF0002U);
    CHECK(parseClient(R"({"protocol":"rapidlink","version":1,"syncFlag":true})") && client.syncFlag);
    CHECK(parseClient(R"({"protocol":"rapidlink","version":1,"syncFlag":1})") && !client.syncFlag);
    CHECK(parseClient(R"({"protocol":"rapidlink","version":1})") && !client.syncFlag);

    for (const auto &bytes : std::vector<std::vector<uint8_t>>{
             {}, {'C', 'A', 'D'}, {0, 255, 1}, std::vector<uint8_t>(rapidlink::kMaxMetadataSize, 255)})
    {
        hello.host.metadata = bytes;
        query.host = hello.host;
        rapidjson::Document init, reply, record;
        init.Parse(hello.stringify().c_str());
        reply.Parse(query.stringify().c_str());
        record.Parse(rapidlink::detail::serializeHostRecordJson(hello.host).c_str());
        CHECK(init.IsObject() && init.HasMember("clientId") && init["clientId"] == 7U);
        CHECK(init.IsObject() && init.RemoveMember("clientId"));
        CHECK(init.HasMember("syncFlag") && init["syncFlag"].IsTrue());
        CHECK(init.RemoveMember("syncFlag"));
        CHECK(reply.IsObject() && !reply.HasMember("clientId") && init == reply && reply == record);
        CHECK(reply.IsObject() && reply.HasMember("metadata") == !bytes.empty());
        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        writer.StartObject();
        writer.Key("protocol");
        writer.String("rapidlink");
        writer.Key("version");
        writer.Uint(1U);
        rapidlink::FMetadataJson::write(writer, bytes);
        writer.EndObject();
        CHECK(parseClient(buffer.GetString()) && client.metadata == bytes);
    }
    CHECK(!parseClient(""));
    CHECK(!parseClient("{}"));
    CHECK(!parseClient(R"({"protocol":"rapidlink"})"));
    CHECK(!parseClient(R"({"version":1})"));
    CHECK(!parseClient(R"({"protocol":"other","version":1})"));
    CHECK(!parseClient(R"({"protocol":"rapidlink","version":2})"));
    const std::string prefix = R"({"protocol":"rapidlink","version":1,)";
    CHECK(parseClient(prefix + R"("metadataEncoding":1})") && client.metadata.empty());
    CHECK(!parseClient(prefix + R"("metadata":"abc","metadataEncoding":1})"));
    CHECK(!parseClient(prefix + R"("metadata":"!!!!","metadataEncoding":"base64"})"));
    const std::string oversized(rapidlink::kMaxMetadataSize + 1U, 'x');
    CHECK(!parseClient(prefix + R"("metadata":")" + oversized + R"("})"));
}

/** 同步反调按栈顶 CID 准入，其他帧保留连接限制，两者都遵守收帧代次和回复边界。 */
static void checkCallStack()
{
    using Stack = rapidlink::FTaskCallStack;
    Stack calls;
    Stack::FLevel outer, middle, inner;
    auto frame = envelope(17, RUNTIME_MESSAGE_STREAM);
    frame.seq = 1;
    frame.causalityId = UINT64_C(0xfedcba9876543210);
    auto nested = frame;
    nested.ctrl = ENVELOPE_CTRL_SYNC | RUNTIME_CTRL_EXPECT_REPLY;
    CHECK(!calls.active() && calls.accepts(20, 0, frame));
    calls.push(outer, 10, frame, 1);
    CHECK(!calls.accepts(10, 0, frame) && calls.accepts(10, 1, frame) && !calls.accepts(20, 1, frame));
    CHECK(calls.accepts(10, 1, nested) && calls.accepts(20, 1, nested));
    CHECK(!calls.accepts(20, 0, nested));
    auto unrelated = nested;
    unrelated.causalityId = 0;
    CHECK(!calls.accepts(10, 1, unrelated) && !calls.accepts(20, 1, unrelated));
    unrelated.causalityId = frame.causalityId ^ (UINT64_C(1) << 63);
    CHECK(!calls.accepts(10, 1, unrelated) && !calls.accepts(20, 1, unrelated));
    calls.push(middle, 20, frame, 2);
    frame.seq = 2;
    frame.causalityId = unrelated.causalityId;
    calls.push(inner, 10, frame, 3);
    CHECK(calls.find(10, 17, 1) == &outer && calls.find(10, 17, 2) == &inner);
    CHECK(!calls.find(20, 17, 2) && !calls.cancel(20, 17, 2));
    CHECK(!calls.accepts(10, 1, frame) && calls.accepts(10, 3, frame));
    CHECK(!calls.accepts(20, 3, nested) && calls.accepts(20, 3, unrelated));
    outer.replyOrder = 7;
    CHECK(calls.cancel(10, 17, 0) && outer.done && inner.done && !middle.done);
    CHECK(calls.done() && !calls.accepts(10, 4, frame) && !calls.accepts(20, 4, unrelated));
    calls.pop();
    CHECK(calls.top() == &middle && !calls.done() && calls.accepts(20, 4, frame));
    CHECK(calls.accepts(10, 4, nested) && !calls.accepts(20, 4, unrelated));
    CHECK(calls.cancel(10, 17, 1) && !calls.cancel(10, 17, 2));
    middle.replyOrder = 8;
    CHECK(!calls.accepts(20, 4, frame) && !calls.accepts(10, 4, nested));
    calls.pop();
    CHECK(calls.done() && !outer.ok);
    calls.pop();
    CHECK(!calls.active() && !calls.cancel(10, 0, 0));
}

/** 并发帧可乱序完成。只有首个匹配的回复能取出回调。 */
static void checkAsyncReplies()
{
    using Replies = rapidlink::FAsyncReplies;
    Replies replies;
    int cancelled = 0;
    int replied = 0;
    auto cancel = [](void *data, uint32_t, const runtime_envelope_t *reply) {
        CHECK(reply == nullptr);
        ++*static_cast<int *>(data);
    };
    CHECK(replies.add({10, 17, 1}, {1, cancel, &cancelled, false}));
    CHECK(replies.add({10, 17, 2}, {2, cancel, &cancelled, false}));
    CHECK(replies.add({20, 17, 2}, {3, countCallback, &replied, false}));
    CHECK(!replies.add({20, 17, 2}, {4, cancel, &cancelled, false}));
    CHECK(replies.cancel(10, 17, 2) && cancelled == 1);
    CHECK(!replies.cancel(10, 17, 2));
    CHECK(replies.cancel(10, 17) && cancelled == 2);
    Replies::FWait wait{};
    CHECK(!replies.take({20, 17, 2}, 2, wait));
    CHECK(!replies.take({20, 17, 1}, 3, wait));
    CHECK(replies.take({20, 17, 2}, 3, wait));
    runtime_envelope_t reply = {};
    reply.id = 17;
    reply.type = RUNTIME_MESSAGE_RESPONSE;
    reply.seq = 2;
    wait.invoke(20, &reply);
    CHECK(!replies.take({20, 17, 2}, 4, wait) && replied == 1);

    /** 先摘除同批取消项，重入时新提交的任务不受影响。 */
    struct Reentrant
    {
        Replies *replies;
        int count;
    } context = {&replies, 0};
    auto reenter = [](void *data, uint32_t client, const runtime_envelope_t *reply) {
        CHECK(reply == nullptr);
        auto *ctx = static_cast<Reentrant *>(data);
        CHECK(!ctx->replies->cancel(client));
        CHECK(ctx->replies->add({client, 31, 0}, {7, countCallback, &ctx->count, false}));
    };
    CHECK(replies.add({10, 17, 1}, {5, reenter, &context, false}));
    CHECK(replies.add({10, 17, 2}, {6, cancel, &cancelled, false}));
    CHECK(replies.cancel(10) && cancelled == 3 && context.count == 0);
    CHECK(replies.cancel() && !replies.cancel() && context.count == 1);

    /** 在完成回调中销毁，当前回调不能再次结算。 */
    auto destroy = [](void *data, uint32_t, const runtime_envelope_t *reply) {
        auto *ctx = static_cast<Reentrant *>(data);
        CHECK(reply != nullptr);
        ++ctx->count;
        ctx->replies->cancel();
    };
    CHECK(replies.add({10, 17, 1}, {8, destroy, &context, false}));
    CHECK(replies.add({10, 17, 2}, {9, cancel, &cancelled, false}));
    CHECK(replies.take({10, 17, 1}, 9, wait));
    wait.invoke(10, &reply);
    CHECK(context.count == 2 && cancelled == 4);

    /** 发送前已占用键，提前到达的帧在发出后也不能命中新一代等待。 */
    CHECK(replies.add({20, 19, 0}, {10, countCallback, &replied, true}));
    CHECK(!replies.take({20, 19, 0}, 11, wait));
    replies.markSent({20, 19, 0}, 12);
    CHECK(!replies.take({20, 19, 0}, 11, wait));
    CHECK(replies.take({20, 19, 0}, 12, wait) && !wait.queued);
}

static const uint8_t kOoBinaryMeta[] = {0x00, 0x7F, 0x80, 0xFE, 0xFF, 'R', 'L'};

/** 验证 C++ 面向对象封装 RuntimeHost 在动态加载函数表下的生命周期、本地宿主表与异常参数行为 */
static void checkOoHostLive()
{
    const rapidlink::RuntimeHost &rt = rapidlink::host();
    CHECK(rt.abiVersion() == RUNTIME_SDK_ABI_VERSION);
    CHECK(rt.envelopeVersion() == envelope_proto_version());
    CHECK(!rt.isInSyncWait());

    runtime_host_info_t *selfInfo = rt.hostInfo();
    CHECK(selfInfo != NULL);
    const int32_t boundPort = selfInfo != NULL ? selfInfo->hostPort : 0;
    CHECK(boundPort > 0);
    if (selfInfo != NULL)
    {
        CHECK(selfInfo->hostType != NULL && std::strcmp(selfInfo->hostType, "cpp-oo-host") == 0);
        CHECK(selfInfo->metadataSize == sizeof(kOoBinaryMeta) && selfInfo->metadata != NULL &&
              std::memcmp(selfInfo->metadata, kOoBinaryMeta, sizeof(kOoBinaryMeta)) == 0);
        rt.free(selfInfo);
    }

    runtime_host_info_t *hosts = NULL;
    uint32_t hostCount = 0U;
    CHECK(rt.listHosts(&hosts, &hostCount));
    CHECK(hostCount >= 1U && hosts != NULL);
    bool foundSelf = false;
    for (uint32_t i = 0U; i < hostCount; ++i)
    {
        if (hosts[i].hostPort == boundPort && hosts[i].hostType != NULL &&
            std::strcmp(hosts[i].hostType, "cpp-oo-host") == 0 && hosts[i].metadataSize == sizeof(kOoBinaryMeta) &&
            hosts[i].metadata != NULL && std::memcmp(hosts[i].metadata, kOoBinaryMeta, sizeof(kOoBinaryMeta)) == 0)
        {
            foundSelf = true;
            break;
        }
    }
    CHECK(foundSelf);
    rt.free(hosts);

    runtime_callbacks_t emptyCbs = {};
    emptyCbs.size = static_cast<uint32_t>(sizeof(emptyCbs));
    CHECK(rt.on(emptyCbs) == 0U);

    runtime_callbacks_t ooCbs = {};
    ooCbs.size = static_cast<uint32_t>(sizeof(ooCbs));
    ooCbs.onTask = [](void *, uint32_t, const runtime_envelope_t *) {};
    const uint32_t batchId = rt.on(ooCbs);
    CHECK(batchId != 0U && rt.off(batchId));

    runtime_event_item_t *items = NULL;
    uint32_t count = 99U;
    CHECK(rt.eventEnvelopes(0U, &items, &count));
    CHECK(items == NULL && count == 0U);
    CHECK(rt.eventCount(0U) == 0U);

    runtime_task_options_t badTask = {};
    CHECK(rt.taskSync(badTask) == NULL);
    CHECK(!rt.taskAsync(badTask, [](void *, uint32_t, const runtime_envelope_t *) {}));
    runtime_stream_options_t badStream = {};
    CHECK(!rt.streamAsync(badStream, [](void *, uint32_t, const runtime_envelope_t *) {}));
    runtime_event_options_t badEvent = {};
    CHECK(!rt.eventAsync(badEvent, [](void *, uint32_t, const runtime_envelope_t *) {}));
}

#ifdef _WIN32
/** 验证 Windows 宿主注册表的路径校验、长路径/UNC 边界以及退出码 259 判活逻辑。 */
static void checkWindowsHostRegistry()
{
    wchar_t tempBase[MAX_PATH] = {};
    const DWORD tempLen = ::GetTempPathW(MAX_PATH, tempBase);
    CHECK(tempLen > 0U && tempLen < MAX_PATH);

    const std::wstring rootW =
        std::wstring(tempBase) + L"rapidlink-reg-test-" + std::to_wstring(::GetCurrentProcessId());
    ::CreateDirectoryW(rootW.c_str(), NULL);
    const std::wstring fileW = rootW + L"\\plain-file";
    HANDLE hFile = ::CreateFileW(fileW.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(hFile != INVALID_HANDLE_VALUE);
    if (hFile != INVALID_HANDLE_VALUE)
    {
        ::CloseHandle(hFile);
    }

    const std::string fileUtf8 = rapidlink::detail::wideToUtf8(fileW);
    const std::string underFileUtf8 = rapidlink::detail::wideToUtf8(fileW + L"\\child");
    CHECK(!rapidlink::detail::ensureDirectoryTree(fileUtf8));
    CHECK(!rapidlink::detail::ensureDirectoryTree(underFileUtf8));

    const std::wstring extNestedW = L"\\\\?\\" + rootW + L"\\ext-a\\ext-b";
    const std::string extNestedUtf8 = rapidlink::detail::wideToUtf8(extNestedW);
    CHECK(rapidlink::detail::ensureDirectoryTree(extNestedUtf8));
    const DWORD attrs = ::GetFileAttributesW(extNestedW.c_str());
    CHECK(attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0U);

    CHECK(!rapidlink::detail::ensureDirectoryTree("\\\\server"));
    CHECK(!rapidlink::detail::ensureDirectoryTree("\\\\?\\UNC\\server"));

    ::RemoveDirectoryW((rootW + L"\\ext-a\\ext-b").c_str());
    ::RemoveDirectoryW((rootW + L"\\ext-a").c_str());
    ::DeleteFileW(fileW.c_str());
    ::RemoveDirectoryW(rootW.c_str());

    // 退出码 259 == STILL_ACTIVE；句柄仍被持有时不得误判已退出进程存活。
    CHECK(rapidlink::detail::isProcessAlive(::GetCurrentProcessId()));
    wchar_t cmdLine[] = L"cmd.exe /c exit 259";
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    const BOOL started = ::CreateProcessW(NULL, cmdLine, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CHECK(started != FALSE);
    if (started)
    {
        CHECK(::WaitForSingleObject(pi.hProcess, 5000U) == WAIT_OBJECT_0);
        DWORD exitCode = 0U;
        CHECK(::GetExitCodeProcess(pi.hProcess, &exitCode) != FALSE && exitCode == STILL_ACTIVE);
        CHECK(!rapidlink::detail::isProcessAlive(static_cast<uint32_t>(pi.dwProcessId)));
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
    }
}
#endif

int main(int argc, char **argv)
{
    checkWire();
    checkHostRecordJson();
    checkHostInfoProtocol();
    checkCallStack();
    checkAsyncReplies();
#ifdef _WIN32
    checkWindowsHostRegistry();
#endif
    if (argc == 1)
    {
        return failures == 0 ? 0 : 1;
    }
    if (argc != 5)
    {
        return 2;
    }
    CHECK(runtime_abi_version() == 0U);
    CHECK(runtime_init(NULL) == RUNTIME_SDK_FALSE);
    runtime_event_item_t previousItem = {};
    runtime_event_item_t *oldItems = &previousItem;
    uint32_t oldCount = 8;
    CHECK(!runtime_event_envelopes(0, &oldItems, &oldCount) && !oldItems && !oldCount);
    runtime_envelope_t previousReply = {};
    uint8_t storage[4] = {};
    runtime_reply_buffer_t output = {storage, sizeof(storage), {}, &previousReply};
    output.reply.id = 8;
    CHECK(!runtime_sync_task(NULL, &output) && !output.overflow && !output.reply.id);
    CHECK(output.data == storage && output.capacity == sizeof(storage));
    runtime_host_info_t previousHost = {};
    runtime_host_info_t *oldHost = &previousHost;
    oldCount = 8;
    CHECK(!rapidlink::listHostSnapshot(&oldHost, &oldCount,
                                       []() -> std::vector<rapidlink::HostRecord> { throw std::bad_alloc(); }));
    CHECK(!oldHost && !oldCount);
    CHECK(runtime_sdk_loader::open(NULL, argv[1]) == RUNTIME_SDK_INVALID_ARGUMENT);
    CHECK(runtime_sdk_loader::open(&library, NULL) == RUNTIME_SDK_INVALID_ARGUMENT);
    CHECK(runtime_sdk_loader::open(&library, "no_such_runtime.dll") == RUNTIME_SDK_INVALID_STATE);
    CHECK(runtime_sdk_loader::open(&library, argv[2]) == RUNTIME_SDK_INVALID_STATE);
    CHECK(!runtime_sdk_loader::is_loaded(&library));
    CHECK(runtime_sdk_loader::open(&library, argv[3]) == RUNTIME_SDK_ABI_MISMATCH);
    CHECK(!runtime_sdk_loader::is_loaded(&library));
    CHECK(runtime_sdk_loader::open(&library, argv[4]) == RUNTIME_SDK_ABI_MISMATCH);
    CHECK(!runtime_sdk_loader::is_loaded(&library));
    if (runtime_sdk_loader::open(&library, argv[1]) != RUNTIME_SDK_OK)
    {
        return 3;
    }
    CHECK(runtime_sdk_loader::is_loaded(&library));
    CHECK(runtime_sdk_loader::open(&library, argv[1]) == RUNTIME_SDK_INVALID_STATE);
    CHECK(library.api.runtime_abi_version() == RUNTIME_SDK_ABI_VERSION);
    CHECK(runtime_abi_version() == RUNTIME_SDK_ABI_VERSION);
    runtime_host_info_t *preInfo = reinterpret_cast<runtime_host_info_t *>(0x1);
    CHECK(!runtime_host_info(NULL));
    CHECK(!runtime_host_info(&preInfo) && preInfo == NULL);
    CHECK(runtime_envelope_version() == envelope_proto_version());
    CHECK(!runtime_list_hosts(NULL, NULL));
    CHECK(runtime_on(static_cast<const runtime_callbacks_t *>(NULL)) == 0U);
    CHECK(!runtime_off(0U));

    runtime_callbacks_t badCbs = {};
    CHECK(runtime_on(&badCbs) == 0U);
    badCbs.size = static_cast<uint32_t>(sizeof(badCbs));
    CHECK(runtime_on(&badCbs) == 0U);

    runtime_callbacks_t cbs = {};
    cbs.size = static_cast<uint32_t>(sizeof(cbs));
    cbs.userData = &callbackContext;
    cbs.onTask = callback;
    const uint32_t listener1 = runtime_on(&cbs);
    CHECK(listener1 != 0U);

    // 即使还没有启动服务，监听释放回调也持有动态库栈帧。
    runtime_callbacks_t closeInDispose = cbs;
    closeInDispose.userData = &library;
    closeInDispose.onDispose = [](void *ud) {
        auto *loaded = static_cast<runtime_sdk_library_t *>(ud);
        runtime_sdk_loader::close(loaded);
        CHECK(runtime_sdk_loader::is_loaded(loaded));
    };
    CHECK(runtime_off(runtime_on(&closeInDispose)));
    CHECK(runtime_sdk_loader::is_loaded(&library));

    int disposeCount = 0;
    runtime_callbacks_t cbs2 = {};
    cbs2.size = static_cast<uint32_t>(sizeof(cbs2));
    cbs2.userData = &disposeCount;
    cbs2.onTask = countCallback;
    cbs2.onDispose = [](void *ud) { ++*static_cast<int *>(ud); };
    const uint32_t listener2 = runtime_on(&cbs2);
    CHECK(listener2 != 0U && listener2 != listener1);
    CHECK(runtime_off(listener2) == RUNTIME_SDK_TRUE);
    CHECK(disposeCount == 1);
    CHECK(runtime_off(listener2) == RUNTIME_SDK_FALSE);

    /** 验证 runtime_init / runtime_init_external 参数校验与两种派发模式 */
    runtime_init_options_t badInit = {};
    badInit.metadata = NULL;
    badInit.metadataSize = 4U;
    CHECK(runtime_init_external(&badInit, NULL, NULL) == RUNTIME_SDK_FALSE);
    std::vector<uint8_t> oversized(300U * 1024U, 0x41U);
    badInit.metadata = oversized.data();
    badInit.metadataSize = static_cast<uint32_t>(oversized.size());
    CHECK(runtime_init_external(&badInit, NULL, NULL) == RUNTIME_SDK_FALSE);
    CHECK(runtime_poll() == RUNTIME_SDK_FALSE);

    /** 1. 外部托管模式：支持 onWakeup、metadata 与动态端口绑定 */
    std::atomic<int> wakeupCount(0);
    const char *initMeta = "{\"doc\":\"part-01.step\"}";
    runtime_init_options_t externalInit = {};
    externalInit.hostType = "runtime-sdk-test-external";
    externalInit.metadata = reinterpret_cast<const uint8_t *>(initMeta);
    externalInit.metadataSize = static_cast<uint32_t>(std::strlen(initMeta));
    const runtime_wakeup_callback_t wakeupCb = [](void *ud) {
        static_cast<std::atomic<int> *>(ud)->fetch_add(1, std::memory_order_relaxed);
    };
    CHECK(runtime_init_external(&externalInit, wakeupCb, &wakeupCount) == RUNTIME_SDK_TRUE);
    runtime_host_info_t *extInfo = NULL;
    CHECK(runtime_host_info(&extInfo) == RUNTIME_SDK_TRUE && extInfo != NULL);
    if (extInfo != NULL)
    {
        CHECK(extInfo->hostPort > 0);
        CHECK(extInfo->hostType != NULL && std::strcmp(extInfo->hostType, "runtime-sdk-test-external") == 0);
        CHECK(extInfo->metadataSize == std::strlen(initMeta) && extInfo->metadata != NULL &&
              std::memcmp(extInfo->metadata, initMeta, extInfo->metadataSize) == 0);
        runtime_free(extInfo);
    }
    CHECK(runtime_init_external(&externalInit, wakeupCb, &wakeupCount) == RUNTIME_SDK_TRUE);
    /** 内层参数校验失败和错误线程提前返回时，公开入口仍须清空输出。 */
    runtime_stream_options_t invalidStream = {};
    runtime_event_options_t invalidEvent = {};
    runtime_envelope_t *out = reinterpret_cast<runtime_envelope_t *>(0x1);
    CHECK(!runtime_sync_stream(&invalidStream, &out) && !out);
    out = reinterpret_cast<runtime_envelope_t *>(0x1);
    CHECK(!runtime_sync_event(&invalidEvent, &out) && !out);
    std::thread foreign([&]() {
        runtime_task_options_t options = {};
        runtime_reply_buffer_t reply = {};
        reply.reply.id = 7;
        runtime_event_item_t *items = reinterpret_cast<runtime_event_item_t *>(0x1);
        uint32_t count = 42U;
        CHECK(!runtime_sync_task(&options, &reply) && !reply.reply.id && !reply.overflow);
        CHECK(!runtime_event_envelopes(0, &items, &count) && !items && count == 0U);
        CHECK(!runtime_init_external(&externalInit, wakeupCb, &wakeupCount));
        CHECK(!runtime_off(listener1));
        CHECK(!runtime_on(&cbs));
        runtime_destroy();
        runtime_sdk_loader::close(&library);
        CHECK(runtime_sdk_loader::is_loaded(&library));
    });
    foreign.join();
    runtime_host_info_t *stillRunning = NULL;
    CHECK(runtime_host_info(&stillRunning) == RUNTIME_SDK_TRUE && stillRunning != NULL);
    runtime_free(stillRunning);
    CHECK(runtime_poll() == RUNTIME_SDK_FALSE);
    CHECK(runtime_init(NULL) == RUNTIME_SDK_FALSE);
    runtime_destroy();
    CHECK(runtime_host_info(&extInfo) == RUNTIME_SDK_FALSE && extInfo == NULL);

    /** 2. 平台原生主循环模式（Windows / macOS 成功，Linux 显式返回 FALSE） */
    runtime_init_options_t ooInit = {};
    ooInit.hostType = "cpp-oo-host";
    ooInit.metadata = kOoBinaryMeta;
    ooInit.metadataSize = static_cast<uint32_t>(sizeof(kOoBinaryMeta));
#if defined(_WIN32) || defined(__APPLE__)
    CHECK(runtime_init(&ooInit) == RUNTIME_SDK_TRUE);
    CHECK(runtime_init(&ooInit) == RUNTIME_SDK_TRUE);
    CHECK(runtime_init_external(&ooInit, NULL, NULL) == RUNTIME_SDK_FALSE);
    CHECK(runtime_poll() == RUNTIME_SDK_FALSE);
#else
    CHECK(runtime_init(&ooInit) == RUNTIME_SDK_FALSE);
    CHECK(runtime_init_external(&ooInit, NULL, NULL) == RUNTIME_SDK_TRUE);
#endif
    CHECK(runtime_is_in_sync_wait() == RUNTIME_SDK_FALSE);

    CHECK(!runtime_task(NULL));
    CHECK(!runtime_async_task(NULL, NULL, NULL));
    output.reply.id = 7;
    CHECK(!runtime_sync_task(NULL, &output));
    CHECK(!output.reply.id && !output.overflow && output.data == storage && output.capacity == sizeof(storage));
    CHECK(!runtime_sync_task(NULL, NULL));
    CHECK(!runtime_stream(NULL));
    CHECK(!runtime_async_stream(NULL, NULL, NULL));
    runtime_envelope_t *syncReply = reinterpret_cast<runtime_envelope_t *>(0x1);
    CHECK(!runtime_sync_stream(NULL, &syncReply));
    CHECK(syncReply == NULL);
    CHECK(!runtime_sync_stream(NULL, NULL));
    runtime_free(NULL);
    CHECK(!runtime_reply(NULL));
    CHECK(!runtime_cancel(NULL));
    CHECK(runtime_event_count(0U) == 0U);
    runtime_event_item_t *eventItems = NULL;
    uint32_t eventItemCount = 99U;
    CHECK(runtime_event_envelopes(0U, &eventItems, &eventItemCount) == RUNTIME_SDK_TRUE);
    CHECK(eventItems == NULL && eventItemCount == 0U);
    runtime_free(eventItems);
    CHECK(runtime_event(NULL) == RUNTIME_SDK_FALSE);
    CHECK(runtime_async_event(NULL, NULL, NULL) == RUNTIME_SDK_FALSE);
    syncReply = reinterpret_cast<runtime_envelope_t *>(0x1);
    CHECK(runtime_sync_event(NULL, &syncReply) == RUNTIME_SDK_FALSE);
    CHECK(syncReply == NULL);
    CHECK(runtime_sync_event(NULL, NULL) == RUNTIME_SDK_FALSE);

    runtime_reply_options_t replyOptions = {};
    replyOptions.clientId = 1U;
    replyOptions.taskId = 0U;
    CHECK(!runtime_reply(&replyOptions));
    CHECK(!runtime_reply_error(NULL));
    CHECK(!runtime_reply_error(&replyOptions));
    CHECK(!runtime_close_client(0U));
    CHECK(!runtime_close_client(9999U));
    runtime_cancel_options_t cancelOptions = {};
    cancelOptions.clientId = 1U;
    cancelOptions.taskId = 2U;
    cancelOptions.seq = 4U;
    CHECK(!runtime_cancel(&cancelOptions));

    CHECK(!runtime_client_info(0U, NULL));
    runtime_client_info_t *clientInfo = reinterpret_cast<runtime_client_info_t *>(0x1);
    CHECK(!runtime_client_info(1U, &clientInfo) && clientInfo == NULL);
    CHECK(!runtime_list_clients(NULL, NULL));
    runtime_client_info_t *clients = reinterpret_cast<runtime_client_info_t *>(0x1);
    uint32_t clientCount = 99U;
    CHECK(runtime_list_clients(&clients, &clientCount) == RUNTIME_SDK_TRUE);
    CHECK(clients == NULL && clientCount == 0U);

    checkOoHostLive();

    // 验证 runtime_sdk_loader::close 在未显式调用 runtime_destroy 时会先销毁运行时再卸载动态库
    runtime_destroy();
    CHECK(runtime_init_external(&externalInit, wakeupCb, &wakeupCount) == RUNTIME_SDK_TRUE);
    runtime_host_info_t *preCloseInfo = NULL;
    CHECK(runtime_host_info(&preCloseInfo) == RUNTIME_SDK_TRUE && preCloseInfo != NULL);
    runtime_free(preCloseInfo);
    const auto tryDestroy = library.api.runtime_try_destroy;
    library.api.runtime_try_destroy = []() -> runtime_sdk_bool_t { return RUNTIME_SDK_FALSE; };
    runtime_sdk_loader::close(&library);
    CHECK(runtime_sdk_loader::is_loaded(&library));
    CHECK(runtime_abi_version() == RUNTIME_SDK_ABI_VERSION);
    library.api.runtime_try_destroy = tryDestroy;
    runtime_sdk_loader::close(&library);
    CHECK(!runtime_sdk_loader::is_loaded(&library));
    CHECK(runtime_abi_version() == 0U);

#if defined(_WIN32) || defined(__APPLE__)
    /** 反复加载平台派发器，覆盖 Windows 消息窗口类的注册、销毁与重新注册。 */
    for (int cycle = 0; cycle < 3; ++cycle)
    {
        CHECK(runtime_sdk_loader::open(&library, argv[1]) == RUNTIME_SDK_OK);
        CHECK(runtime_init(NULL) == RUNTIME_SDK_TRUE);
        runtime_destroy();
        CHECK(runtime_init(NULL) == RUNTIME_SDK_TRUE);
        runtime_sdk_loader::close(&library);
        CHECK(!runtime_sdk_loader::is_loaded(&library));
    }
#endif

    // 重新打开后检查初始状态
    if (runtime_sdk_loader::open(&library, argv[1]) != RUNTIME_SDK_OK)
    {
        return 4;
    }
    runtime_destroy();
    runtime_host_info_t *postInfo = reinterpret_cast<runtime_host_info_t *>(0x1);
    CHECK(runtime_host_info(&postInfo) == RUNTIME_SDK_FALSE && postInfo == NULL);
    runtime_sdk_loader::close(&library);
    CHECK(!runtime_sdk_loader::is_loaded(&library));
    CHECK(runtime_abi_version() == 0U);
    std::printf("runtime-sdk-test: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
