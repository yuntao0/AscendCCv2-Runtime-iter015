#include "memory/secure_dma/secure_dma_completion.h"
#include <cassert>
int main() {
    int stream, event;
    auto ticket = secure_dma::HostCompletion::Append(&stream);
    secure_dma::HostCompletion::Record(&event, &stream);
    rtEventStatus_t status = RT_EVENT_RECORDED;
    assert(secure_dma::HostCompletion::CheckEventStatus(&event, &status) == cce::runtime::RT_ERROR_EVENT_NOT_COMPLETE);
    assert(status == RT_EVENT_INIT);
    ticket->Finish(RT_ERROR_NONE);
    assert(secure_dma::HostCompletion::CheckEventStatus(&event, &status) == RT_ERROR_NONE);
    secure_dma::HostCompletion::ForgetStream(&stream); secure_dma::HostCompletion::ForgetEvent(&event);
}
