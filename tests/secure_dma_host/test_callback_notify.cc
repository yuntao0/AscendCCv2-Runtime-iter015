#include <map>
#include <mutex>
#include <atomic>
#include <thread>
#include <vector>
#include <stdexcept>
#include <cstdio>
#define private public
#include "subscribe.hpp" // Actual production class declaration.
#undef private
using namespace cce::runtime;
std::atomic<unsigned> Notify::setups{0};
bool Notify::failSetup = false;
// Harness supplies preexisting subscription state; the real upgrade implementation is linked.
CbSubscribe::CbSubscribe(uint32_t count) : grpIdBitmap_(count), grpIdWaitBitmap_(count) {}
CbSubscribe::~CbSubscribe()
{
    for (auto& thread : subscribeMapByThreadId_) {
        for (auto& device : thread.second) {
            for (auto& stream : device.second) {
                delete stream.second.u.notify;
            }
        }
    }
}
bool CbSubscribe::CheckExistInThreadMap(
    uint64_t thread, const Stream* stream, ThreadIdMapIt& t, DevIdTsIdMapIt& d, StreamMapIt& s)
{
    t = subscribeMapByThreadId_.find(thread);
    if (t == subscribeMapByThreadId_.end()) {
        return false;
    }
    d = t->second.find(RT_CB_SUBSCRIBE_MK_INFO_KEY(stream->Device_()->DevGetTsId(), stream->Device_()->Id_()));
    if (d == t->second.end()) {
        return false;
    }
    s = d->second.find(stream->Id_());
    return s != d->second.end();
}
void Require(bool condition, const char* message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}
int main()
{
    CbSubscribe subscriptions(1024);
    Stream stream;
    cbSubscribeInfo info{};
    info.threadId = 19;
    info.stream = &stream;
    info.sqId = 81;
    info.cqId = 82;
    info.groupId = 5;
    const auto streamKey = RT_CB_SUBSCRIBE_MK_STREAM_DEV_KEY(3, 7);
    const auto deviceKey = RT_CB_SUBSCRIBE_MK_INFO_KEY(2, 3);
    subscriptions.subscribeMapByStreamId_[streamKey] = info;
    subscriptions.subscribeMapByThreadId_[19][deviceKey][7] = info;
    Notify* notify = nullptr;
    Notify::failSetup = true;
    Require(
        subscriptions.EnsureNotifyByStreamId(3, 7, &notify) == 91 && notify == nullptr,
        "notify setup error propagates");
    Require(
        subscriptions.subscribeMapByStreamId_[streamKey].u.notify == nullptr &&
            subscriptions.subscribeMapByThreadId_[19][deviceKey][7].u.notify == nullptr,
        "failed upgrade changes neither owner");
    Notify::failSetup = false;
    std::vector<Notify*> returned(16);
    std::vector<std::thread> threads;
    for (unsigned i = 0; i < returned.size(); ++i) {
        threads.emplace_back([&, i] {
            Require(
                subscriptions.EnsureNotifyByStreamId(3, 7, &returned[i]) == 0, "upgrade existing null subscription");
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    notify = returned.front();
    Require(notify != nullptr && Notify::setups == 2, "concurrent upgrade allocates exactly one successful notify");
    for (auto* value : returned) {
        Require(value == notify, "all blocking callbacks share the subscription notify");
    }
    Require(
        notify->device == 3 && notify->ts == 2 && notify->flag == RT_NOTIFY_DEFAULT,
        "notify belongs to the correct card and TS");
    const auto& reader = subscriptions.subscribeMapByStreamId_[streamKey];
    const auto& owner = subscriptions.subscribeMapByThreadId_[19][deviceKey][7];
    Require(
        reader.u.notify == notify && owner.u.notify == notify && owner.cqId == 82 && reader.sqId == 81,
        "both maps updated, live CQ/SQ and thread retained");
    Require(
        subscriptions.EnsureNotifyByStreamId(4, 7, &notify) == RT_ERROR_SUBSCRIBE_STREAM && notify == nullptr,
        "same stream ID on another card must not borrow this notify");
    Require(subscriptions.EnsureNotifyByStreamId(3, 7, nullptr) == RT_ERROR_INVALID_VALUE, "null output refused");
    std::puts("Native notify: null-to-blocking upgrade, failure atomicity, concurrency and map ownership passed");
}
