#include "route_test_helpers.hpp"
#include "memory/secure_dma/secure_dma_route.h"
#include "memory/secure_dma/secure_dma_completion.h"
#include "memory/secure_dma/secure_dma_engine.h"
#include "memory/secure_dma/secure_dma_log.h"
#include "api.hpp"
#include "context.hpp"
#include "model/capture_model.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include <sys/mman.h>
#include <thread>
#include <new>
#include <unistd.h>
using namespace secure_dma;
using namespace cce::runtime;

template<class F> std::string Capture(F action) {
    FILE* file = std::tmpfile(); assert(file);
    std::fflush(stderr);
    const int saved = dup(STDERR_FILENO); assert(saved >= 0);
    assert(dup2(fileno(file), STDERR_FILENO) >= 0);
    action();
    std::fflush(stderr);
    assert(dup2(saved, STDERR_FILENO) >= 0); close(saved);
    std::rewind(file);
    std::string result; char bytes[1024]; std::size_t n;
    while ((n = std::fread(bytes, 1, sizeof(bytes), file)) != 0) { result.append(bytes, n); }
    assert(!std::ferror(file)); std::fclose(file);
    return result;
}
using Fields = std::map<std::string, std::string>;
std::vector<Fields> Records(const std::string& logs) {
    std::istringstream input(logs); std::string line;
    std::vector<Fields> rows;
    while (std::getline(input, line)) {
        std::istringstream words(line); std::string prefix, event, token;
        words >> prefix >> event;
        if (prefix != "[SECDMA]") { continue; }
        Fields row{{"event", event}};
        while (words >> token) {
            const auto at = token.find('=');
            if (at != std::string::npos) { row[token.substr(0, at)] = token.substr(at + 1); }
        }
        rows.push_back(std::move(row));
    }
    return rows;
}
const Fields& Find(const std::vector<Fields>& rows, const Fields& want) {
    for (const auto& row : rows) {
        bool matches = true;
        for (const auto& value : want) {
            const auto at = row.find(value.first);
            matches = matches && at != row.end() && at->second == value.second;
        }
        if (matches) { return row; }
    }
    for (const auto& value : want) { std::printf("missing %s=%s ", value.first.c_str(), value.second.c_str()); }
    std::printf("\n"); std::fflush(stdout); std::abort();
}
int main(int argc, char** argv) {
    assert(argc == 2);
    const bool info = std::string(argv[1]) == "info";
    if (info) { setenv("ASCEND_SECURE_DMA_LOG", "info", 1); }
    else { unsetenv("ASCEND_SECURE_DMA_LOG"); }
    setenv("ASCEND_SECURE_MEMCPY_KEY", "0000000000000000000000000000000000000000000000000000000000000000", 1);
    setenv("ASCEND_SECURE_DMA_WORKERS", "3", 1);
    SetCopyLimits("512");
    setenv("ASCEND_SECURE_MEMCPY_SYNC_MAX_BYTES", "384", 1);
    Driver driver; Device device(driver, 3); Key key{}; key.valid = 1;
    Api api(device, key); std::shared_ptr<Engine> engine;
    Stream defaultStream(&device), caller(&device), internal(&device);
    defaultStream.id = 7; caller.id = 17; caller.flags = 64; internal.id = 23;
    std::vector<std::uint8_t> source(513, 0x73), output(513);
    const auto quiet = Capture([&] { engine = Engine::Create(api, device); });
    assert(engine);
    Context context(device, defaultStream, engine); caller.context = &context;
    const auto success = Capture([&] {
        rtError_t result;
        assert(TryRouteSync(&context, output.data(), source.data(), 257, RT_MEMCPY_HOST_TO_DEVICE, result));
        assert(result == 0);
        assert(TestCopyAsync(&context, &caller, output.data(), source.data(), 257, RT_MEMCPY_DEVICE_TO_HOST, result));
        assert(result == 0 && caller.Synchronize() == 0);
        HostCompletion::ForgetStream(&defaultStream); HostCompletion::ForgetStream(&caller);
        CaptureModel graph; graph.id = 42;
        caller.capturing = true; caller.captureOwner = &internal; internal.model = &graph;
        // Allocation can redirect the two tasks independently after the entry snapshot.
        api.waitTaskStream = 37; api.operatorTaskStream = 41;
        assert(TestCopyAsync(&context, &caller, output.data(), source.data(), 257, RT_MEMCPY_HOST_TO_DEVICE, result));
        api.waitTaskStream = -1; api.operatorTaskStream = -1;
        assert(result == 0 && graph.resources.size() == 1);
        if (info) {
            Stream refused(&device); refused.id = 27;
            HostCompletion::MarkHostProducer(&refused);
            assert(!graph.resources.front()->Activate(&refused));
            HostCompletion::ForgetStream(&refused);
        }
        for (int id : {29, 31}) {
            Stream replay(&device); replay.id = id; replay.context = &context;
            assert(graph.resources.front()->Activate(&replay));
            caller.Replay();
            assert(HostCompletion::WaitStream(&replay, 2000) == 0);
            HostCompletion::ForgetStream(&replay);
        }
        caller.tasks.clear(); caller.capturing = false; caller.captureOwner = nullptr;
    });
    if (!info) { assert(quiet.empty() && success.empty()); }
    else {
        const auto settings = Records(quiet);
        const auto& workers = Find(settings, {{"event", "WORKERS"}, {"device", "3"}, {"scope", "device"}});
        assert(workers.at("compute_workers") == "3" && workers.at("transport_workers") == "1" &&
               workers.at("total_workers") == "4" && workers.at("pid") == std::to_string(getpid()));
        const auto rows = Records(success);
        const auto& sync = Find(rows, {{"event", "ROUTE"}, {"call", "sync"}, {"mode", "eager"}});
        assert(sync.at("stream") == "7" && sync.at("default_stream") == "yes");
        assert(sync.at("task_stream_snapshot") == "7" && sync.at("device") == "3");
        assert(sync.at("pid") == std::to_string(getpid()));
        assert(sync.at("path") == "small-eager" && sync.at("direction") == "H2D");
        assert(sync.at("limit") == "384");
        assert(sync.at("requested_threshold") == "384" && sync.at("native_limit") == "268435456");
        assert(sync.at("plain_slice") == "257" && sync.at("wire_frame") == "297");
        const auto& async = Find(rows, {{"event", "ROUTE"}, {"call", "async"}, {"mode", "eager"}});
        assert(async.at("stream") == "17" && async.at("default_stream") == "no");
        assert(async.at("stream_flags") == "0x40" && async.at("direction") == "D2H");
        assert(async.at("limit") == "512");
        assert(async.at("requested_threshold") == "512");
        assert(async.at("plain_slice") == "257" && async.at("wire_frame") == "297");
        const auto& setup = Find(rows, {{"event", "SETUP"}, {"mode", "capture"}});
        assert(setup.at("stream") == "17" && setup.at("task_stream_snapshot") == "23" && setup.at("model") == "42");
        assert(setup.at("ctrl") != "0x0" && setup.at("context") != "0x0");
        const auto& waitTask = Find(rows, {{"event", "TASK"}, {"task", "value-wait"}, {"mode", "capture"}});
        const auto& operatorTask = Find(rows, {{"event", "TASK"}, {"task", "aicpu"}, {"mode", "capture"}});
        assert(waitTask.at("task_stream") == "37" && operatorTask.at("task_stream") == "41");
        assert(waitTask.at("task_id_snapshot") == "5" && operatorTask.at("task_id_snapshot") == "6");
        assert(waitTask.at("task_sn") == "105" && operatorTask.at("task_sn") == "106");
        assert(waitTask.at("xfer") == setup.at("xfer") && operatorTask.at("ctrl") == setup.at("ctrl"));
        Find(rows, {{"event", "RUN"}, {"mode", "replay"}, {"round", "0"},
                    {"replay_stream", "27"}, {"decision", "refuse"}, {"reason", "host-producer"}});
        const auto& first = Find(rows, {{"event", "RUN"}, {"mode", "replay"}, {"round", "1"}});
        const auto& second = Find(rows, {{"event", "RUN"}, {"mode", "replay"}, {"round", "2"}});
        assert(first.at("replay_stream") == "29" && second.at("replay_stream") == "31");
        assert(first.at("xfer") == setup.at("xfer") && second.at("xfer") == setup.at("xfer"));
        assert(first.at("ctrl") == setup.at("ctrl") && second.at("ctrl") == setup.at("ctrl"));
        const auto& done = Find(rows, {{"event", "DONE"}, {"mode", "replay"}, {"round", "2"}});
        assert(done.at("status") == "0" && done.at("transport") == "driver-sync");
    }
    const auto largeSuccess = Capture([&] {
        rtError_t result;
        std::fill(output.begin(), output.end(), 0);
        assert(TestCopyAsync(&context, &caller, output.data(), source.data(), 513, RT_MEMCPY_HOST_TO_DEVICE, result));
        assert(result == RT_ERROR_NONE && caller.Synchronize() == RT_ERROR_NONE && source == output);
        HostCompletion::ForgetStream(&caller);
    });
    if (!info) { assert(largeSuccess.empty()); }
    else {
        const auto rows = Records(largeSuccess);
        const auto& route = Find(rows, {{"event", "ROUTE"}, {"path", "large-pipeline"}, {"decision", "select"}});
        assert(route.at("bytes") == "513" && route.at("limit") == "512");
        assert(route.at("requested_threshold") == "512");
        assert(route.at("plain_slice") == "512" && route.at("wire_frame") == "576");
        assert(route.at("stream") == "17" && route.at("task_stream_snapshot") == "17");
        assert(route.at("mode") == "eager" && route.at("call") == "async" && route.at("transport") == "driver-sync");
        const auto& first = Find(rows, {{"event", "SLICE"}, {"phase", "ready"}, {"slice", "0"}});
        const auto& tail = Find(rows, {{"event", "SLICE"}, {"phase", "ready"}, {"slice", "1"}});
        assert(first.at("slices") == "2" && first.at("capacity") == "512" && first.at("slice_bytes") == "512");
        assert(tail.at("slice_bytes") == "1" && first.at("slot") == "A" && tail.at("slot") == "B");
        assert(first.at("slot_addr") != tail.at("slot_addr") && first.at("ctrl") != tail.at("ctrl"));
        assert(first.at("xfer") == route.at("xfer") && tail.at("xfer") == route.at("xfer"));
        assert(first.at("pid") == route.at("pid") && tail.at("stream") == "17");
        for (const auto& row : rows) {
            const auto& event = row.at("event");
            if (event == "SUBMIT" || event == "RUN" || event == "PROGRESS" || event == "SLICE" || event == "DONE") {
                assert(row.at("round") == "1"); // All eager frames belong to the same wire execution.
            }
        }
        Find(rows, {{"event", "TASK"}, {"ctrl", tail.at("ctrl")}, {"task", "aicpu"}, {"task_stream", "17"}});
    }
    const auto boundedNative = Capture([&] {
        rtError_t result;
        assert(TestCopyAsync(&context, &caller, output.data(), source.data(), 129U,
            RT_MEMCPY_DEVICE_TO_HOST, result, 192U));
        assert(result == RT_ERROR_NONE && caller.Synchronize() == RT_ERROR_NONE);
        HostCompletion::ForgetStream(&caller);
    });
    if (!info) { assert(boundedNative.empty()); }
    else {
        const auto rows = Records(boundedNative);
        const auto& route = Find(rows, {{"event", "ROUTE"}, {"path", "small-eager"}});
        assert(route.at("requested_threshold") == "512" && route.at("native_limit") == "192");
        assert(route.at("limit") == "152" && route.at("plain_slice") == "129" && route.at("wire_frame") == "169");
    }
    const auto capturedLarge = Capture([&] {
        CaptureModel graph; graph.id = 47;
        caller.capturing = true; caller.model = &graph;
        rtError_t result;
        assert(TestCopyAsync(&context, &caller, output.data(), source.data(), 513, RT_MEMCPY_HOST_TO_DEVICE, result));
        assert(result == RT_ERROR_NONE && graph.resources.size() == 1);
        for (int id : {61, 63}) {
            Stream replay(&device); replay.id = id;
            source.assign(source.size(), static_cast<uint8_t>(id));
            assert(graph.resources.front()->Activate(&replay)); caller.Replay();
            assert(HostCompletion::WaitStream(&replay, 2000) == 0 && output == source);
            HostCompletion::ForgetStream(&replay);
        }
        caller.tasks.clear(); caller.capturing = false; caller.model = nullptr;
    });
    if (!info) { assert(capturedLarge.empty()); }
    else {
        const auto rows = Records(capturedLarge);
        const auto& setup = Find(rows, {{"event", "SETUP"}, {"mode", "capture"}, {"model", "47"}});
        Find(rows, {{"event", "SUBMIT"}, {"mode", "capture"}, {"round", "0"}});
        const auto& first = Find(rows, {{"event", "SLICE"}, {"mode", "replay"}, {"round", "1"},
            {"replay_stream", "61"}, {"model", "47"}, {"slice", "0"}, {"slot", "A"}});
        const auto& again = Find(rows, {{"event", "SLICE"}, {"mode", "replay"}, {"round", "2"},
            {"replay_stream", "63"}, {"slice", "0"}});
        assert(first.at("xfer") == setup.at("xfer") && again.at("xfer") == first.at("xfer"));
        assert(first.at("slot_addr") == again.at("slot_addr") && first.at("ctrl") == again.at("ctrl"));
        Find(rows, {{"event", "PROGRESS"}, {"mode", "replay"}, {"round", "2"}, {"replay_stream", "63"}});
        Find(rows, {{"event", "DONE"}, {"mode", "replay"}, {"round", "2"}, {"replay_stream", "63"}});
    }
    const auto allocations = driver.deviceAllocs; const auto submissions = api.anchors.size();
    const auto failure = Capture([&] {
        CaptureModel graph; graph.softwareSq = false;
        caller.capturing = true; caller.model = &graph;
        rtError_t result;
        assert(TestCopyAsync(&context, &caller, output.data(), source.data(), 513, RT_MEMCPY_HOST_TO_DEVICE, result));
        assert(result == RT_ERROR_FEATURE_NOT_SUPPORT);
        caller.capturing = false; caller.model = nullptr;
    });
    const auto refused = Records(failure);
    const auto& large = Find(refused, {{"event", "ROUTE"}, {"path", "large"}, {"decision", "refuse"}});
    assert(large.at("reason") == "unsupported-platform-or-graph" && large.at("bytes") == "513");
    assert(large.at("limit") == "512" && large.at("stream") == "17" && large.at("device") == "3");
    assert(large.at("ctrl") == "0x0" && large.at("status") != "0");
    assert(large.at("transport") == "none");
    assert(driver.deviceAllocs == allocations && api.anchors.size() == submissions);
    const auto driverFailure = Capture([&] {
        driver.failCopies = true; rtError_t result;
        assert(TestCopyAsync(&context, &caller, output.data(), source.data(), 513, RT_MEMCPY_HOST_TO_DEVICE, result));
        assert(result != 0); driver.failCopies = false;
    });
    const auto driverRows = Records(driverFailure);
    const auto& failed = Find(driverRows, {{"event", "ROUTE"}, {"decision", "refuse"}});
    assert(driverFailure.find("control copy failed, xfer=" + failed.at("xfer") + " ") != std::string::npos);
    assert(failed.at("path") == "large-pipeline" && failed.at("transport") == "driver-sync");
    // Logging must not retain a recycled TaskInfo/Stream, leak identity across threads,
    // or lose the outer request when an inner launch throws.
    struct TaskView { std::uint32_t id, taskSn; };
    struct StreamView { int id; int Id_() const { return id; } };
    struct Page { TaskView task; StreamView stream; };
    const auto identityChecks = Capture([&] {
        CopyLogContext outer; outer.serial = 777; outer.device = 3;
        TaskSubmitLogScope scope(outer, 0xABC);
        std::thread unrelated([] {
            assert(!TaskSubmitLogScope::Active());
            TaskView task{99, 199}; StreamView stream{99};
            assert(ObserveTaskSubmission("unrelated", &task, &stream, [] { return RT_ERROR_INVALID_VALUE; }) != 0);
        });
        unrelated.join();
        try {
            CopyLogContext inner; inner.serial = 778;
            TaskSubmitLogScope nested(inner, 0xDEF);
            throw 1;
        } catch (int) {}
        TaskView direct{0, 0}; StreamView stream{53};
        assert(ObserveTaskSubmission("aicpu-direct", &direct, &stream, [] { return RT_ERROR_NONE; }, false) == 0);
        const auto pageSize = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
        void* memory = mmap(nullptr, pageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        assert(memory != MAP_FAILED);
        auto* page = new(memory) Page{{9, 109}, {51}};
        const auto status = ObserveTaskSubmission("value-wait", &page->task, &page->stream, [&] {
            assert(mprotect(memory, pageSize, PROT_NONE) == 0);
            return RT_ERROR_INVALID_VALUE;
        });
        assert(status == RT_ERROR_INVALID_VALUE && munmap(memory, pageSize) == 0);
    });
    assert(!TaskSubmitLogScope::Active());
    const auto identityRows = Records(identityChecks);
    const auto& recycled = Find(identityRows, {{"event", "TASK"}, {"xfer", "777"}, {"task", "value-wait"}});
    assert(recycled.at("task_stream") == "51" && recycled.at("task_id_snapshot") == "9" && recycled.at("task_sn") == "109");
    if (info) {
        const auto& direct = Find(identityRows, {{"event", "TASK"}, {"task", "aicpu-direct"}, {"xfer", "777"}});
        assert(direct.at("task_id_snapshot") == "-1" && direct.at("task_sn") == "-1");
    }
    assert(identityRows.size() == (info ? 2U : 1U));
    engine->Shutdown();
}
