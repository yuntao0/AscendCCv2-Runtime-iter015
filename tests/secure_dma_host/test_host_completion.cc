#include "memory/secure_dma/secure_dma_completion.h"
#include "memory/secure_dma/secure_dma_capture_resource.h"
#include <cassert>
#include <thread>
using namespace secure_dma;
int main()
{
    assert(HostDrivenCaptureShapeSupported(false, 1, false));
    assert(!HostDrivenCaptureShapeSupported(true, 1, false));
    assert(!HostDrivenCaptureShapeSupported(false, 2, false));
    assert(!HostDrivenCaptureShapeSupported(false, 1, true));
    int stream, event, other;
    assert(HostCompletion::AllowIpcBoundary(&stream));
    auto first = HostCompletion::Append(&stream);
    assert(!HostCompletion::AllowIpcBoundary(&stream));
    HostCompletion::Record(&event, &stream);
    auto second = HostCompletion::Append(&stream);
    assert(HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
    assert(HostCompletion::QueryEvent(&event) == RT_ERROR_EVENT_NOT_COMPLETE);
    first->Finish(RT_ERROR_NONE);
    assert(HostCompletion::QueryEvent(&event) == RT_ERROR_NONE);
    assert(HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
    HostCompletion::Depend(&other, &event);
    assert(HostCompletion::QueryStream(&other) == RT_ERROR_NONE);
    assert(HostCompletion::WaitStream(&stream, 1) == RT_ERROR_STREAM_SYNC_TIMEOUT);
    HostCompletion::Record(&event, &stream);
    assert(HostCompletion::QueryEvent(&event) == RT_ERROR_EVENT_NOT_COMPLETE);
    assert(HostCompletion::QueryStream(&other) == RT_ERROR_NONE); // the old wait never follows a re-record
    second->Finish(RT_ERROR_INVALID_VALUE);
    assert(HostCompletion::QueryStream(&stream) == RT_ERROR_INVALID_VALUE);
    HostCompletion::ForgetStream(&stream);
    assert(HostCompletion::QueryEvent(&event) == RT_ERROR_INVALID_VALUE);
    HostCompletion::ForgetEvent(&event);
    HostCompletion::ForgetStream(&other);
    // Self-event chains and shared diamonds must traverse identities once, never expand paths exponentially.
    auto root = HostCompletion::Append(&stream);
    for (unsigned i = 0; i < 40; ++i) {
        HostCompletion::Record(&event, &stream);
        HostCompletion::Depend(&stream, &event);
    }
    assert(HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
    HostCompletion::Record(&event, &stream); HostCompletion::Depend(&other, &event);
    int third, diamondEvent;
    HostCompletion::Record(&diamondEvent, &other); HostCompletion::Depend(&third, &event);
    HostCompletion::Depend(&third, &diamondEvent);
    root->Finish(RT_ERROR_NONE);
    assert(HostCompletion::WaitStream(&third, 100) == RT_ERROR_NONE);
    assert(HostCompletion::QueryStream(&stream) == RT_ERROR_NONE);
    root->Finish(RT_ERROR_INVALID_VALUE);
    assert(root->Query() == RT_ERROR_NONE); // terminal result and recorded history are immutable
    HostCompletion::ForgetStream(&stream); HostCompletion::ForgetStream(&other); HostCompletion::ForgetStream(&third);
    HostCompletion::ForgetEvent(&event); HostCompletion::ForgetEvent(&diamondEvent);
    // Completed waits must not retain an ever-growing stream history without a later Host completion Append.
    auto completed = HostCompletion::Append(&stream);
    HostCompletion::Record(&event, &stream);
    completed->Finish(RT_ERROR_NONE);
    auto externalSnapshot = HostCompletion::Snapshot(&stream);
    std::weak_ptr<HostTicket> retired = completed;
    completed.reset();
    for (unsigned i = 0; i < 10000; ++i) {
        assert(HostCompletion::Depend(&stream, &event) == RT_ERROR_NONE);
        assert(HostCompletion::Depend(&other, &event) == RT_ERROR_NONE);
        assert(!HostCompletion::Snapshot(&stream) && !HostCompletion::Snapshot(&other));
    }
    assert(!retired.expired()); // extant snapshots remain valid after stream-prefix pruning
    HostCompletion::ForgetEvent(&event);
    assert(!retired.expired());
    externalSnapshot.reset();
    assert(retired.expired());
    auto failed = HostCompletion::Append(&stream);
    failed->Finish(RT_ERROR_INVALID_VALUE);
    auto good = HostCompletion::Append(&other);
    good->Finish(RT_ERROR_NONE);
    HostCompletion::Record(&event, &other);
    assert(HostCompletion::Depend(&stream, &event) == RT_ERROR_NONE);
    assert(HostCompletion::Snapshot(&stream) == failed); // prune success, never failure
    HostCompletion::Record(&event, &stream);
    assert(HostCompletion::Depend(&other, &event) == RT_ERROR_NONE);
    assert(HostCompletion::QueryStream(&other) == RT_ERROR_INVALID_VALUE);
    HostCompletion::ForgetStream(&stream); HostCompletion::ForgetStream(&other); HostCompletion::ForgetEvent(&event);
    // Producer provenance is part of the immutable record generation, even without a secure ticket.
    int clean, marked, forwarded, afterRerecord, cleanEvent, markedEvent;
    assert(HostCompletion::Record(&cleanEvent, &clean) == RT_ERROR_NONE);
    assert(HostCompletion::MarkHostProducer(&clean) == RT_ERROR_NONE); // same marker used for IPC-origin waits
    assert(HostCompletion::Record(&markedEvent, &clean) == RT_ERROR_NONE);
    assert(HostCompletion::Depend(&marked, &markedEvent) == RT_ERROR_NONE);
    assert(HostCompletion::HasHostProducer(&marked));
    assert(HostCompletion::Record(&event, &marked) == RT_ERROR_NONE);
    assert(HostCompletion::Depend(&forwarded, &event) == RT_ERROR_NONE);
    assert(HostCompletion::HasHostProducer(&forwarded));
    assert(HostCompletion::Depend(&afterRerecord, &cleanEvent) == RT_ERROR_NONE);
    assert(!HostCompletion::HasHostProducer(&afterRerecord)); // marking after record cannot alter history
    assert(HostCompletion::Record(&markedEvent, &afterRerecord) == RT_ERROR_NONE);
    assert(HostCompletion::Depend(&other, &markedEvent) == RT_ERROR_NONE);
    assert(!HostCompletion::HasHostProducer(&other));
    assert(HostCompletion::HasHostProducer(&marked)); // re-record cannot clear an already propagated marker
    for (const void* value : {&clean, &marked, &forwarded, &afterRerecord, &other}) { HostCompletion::ForgetStream(value); }
    for (const void* value : {&event, &cleanEvent, &markedEvent}) { HostCompletion::ForgetEvent(value); }
    // Host access readiness does not complete Stream/Event and is never cached as public success.
    auto h2d = HostCompletion::Append(&stream);
    HostCompletion::Record(&event, &stream);
    h2d->MarkHostAccessReady();
    assert(h2d->QueryHostAccess() == RT_ERROR_NONE);
    assert(HostCompletion::QueryStream(&stream) == RT_ERROR_STREAM_NOT_COMPLETE);
    assert(HostCompletion::QueryEvent(&event) == RT_ERROR_EVENT_NOT_COMPLETE);
    assert(HostCompletion::Depend(&other, &event) == RT_ERROR_NONE);
    auto forwardedReady = HostCompletion::Snapshot(&other);
    assert(forwardedReady->QueryHostAccess() == RT_ERROR_NONE);
    assert(forwardedReady->Query() == RT_ERROR_STREAM_NOT_COMPLETE);
    h2d->Finish(RT_ERROR_INVALID_VALUE); // cancellation/Device failure overrides early readiness
    assert(forwardedReady->QueryHostAccess() == RT_ERROR_INVALID_VALUE);
    assert(HostCompletion::QueryEvent(&event) == RT_ERROR_INVALID_VALUE);
    HostCompletion::ForgetStream(&stream); HostCompletion::ForgetStream(&other); HostCompletion::ForgetEvent(&event);
    auto d2h = HostCompletion::Append(&stream);
    assert(d2h->QueryHostAccess() == RT_ERROR_STREAM_NOT_COMPLETE);
    d2h->Finish(RT_ERROR_NONE); // D2H publishes readiness only after Host plaintext delivery
    assert(d2h->QueryHostAccess() == RT_ERROR_NONE);
    HostCompletion::ForgetStream(&stream);
    HostWaitBudget budget(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    assert(budget.Remaining() == 0);

}
