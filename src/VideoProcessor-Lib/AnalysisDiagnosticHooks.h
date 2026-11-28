#pragma once
#include <AnalysisDiagnosticTrace.h>
#include <ActivePictureDecisionTimeline.h>
#include <array>
#include <atomic>
#include <cstring>
#include <memory>
#include <new>

// Bounded copies only: diagnostics must never scan pixels or mutate decisions.
template<size_t N> inline void AnalysisTraceText(char (&out)[N], const char* text) noexcept {
    if (!text) return;
    size_t n=0; while(n+1<N && text[n]) { out[n]=text[n]; ++n; } out[n]=0;
}
template<class Bounds> inline void AnalysisTraceRect(int32_t (&out)[4],const Bounds& b) noexcept {
    out[0]=b.left;out[1]=b.top;out[2]=b.right;out[3]=b.bottom;
}
inline AnalysisDiagnosticRecordV1 AnalysisTraceRecord(const ActivePictureFrameIdentity& id,
    const void* instance,const char* stage,const char* reason="") noexcept {
    AnalysisDiagnosticRecordV1 r;
    r.structSize=sizeof(r);r.kind=AnalysisDiagnosticRecordKindV1::Frame;
    r.frameIdentity=id.acceptedSequence;
    r.rendererInstanceKey=reinterpret_cast<uintptr_t>(instance);
    r.acceptedSequence=id.acceptedSequence;r.transportGeneration=id.transportGeneration;
    r.sourceFrameNumber=id.sourceFrameNumber;r.captureTimestamp=id.captureTimestamp;
    r.viewportGeneration=id.viewportGeneration;r.rendererGeneration=id.rendererGeneration;
    r.analysisDomainKey=id.analysisDomainKey;
    r.sourceFormatGeneration=id.sourceFormatGeneration;
    AnalysisTraceText(r.stage,stage);AnalysisTraceText(r.reason,reason);return r;
}
// A frame owner is handed to the background recorder only after a bounded,
// allocation-free slot claim. Saturation drops the diagnostic frame. Releasing
// the held owner (which may run its deleter) happens on the recorder thread.
class AnalysisTraceOwnerTokenPool {
public:
    static_assert(ATOMIC_BOOL_LOCK_FREE == 2, "Diagnostic token claim must be lock-free.");
    static_assert(ATOMIC_POINTER_LOCK_FREE == 2, "Diagnostic pool lookup must be lock-free.");
    static constexpr size_t Capacity=4;
    void* TryRetain(const std::shared_ptr<const void>& owner) noexcept {
        if (!owner) return nullptr;
        for (auto& slot:slots_) {
            bool expected=false;
            if (slot.claimed.compare_exchange_strong(expected,true,
                    std::memory_order_acquire,std::memory_order_relaxed)) {
                slot.owner=owner;
                return &slot;
            }
        }
        return nullptr;
    }
    static void Release(void* token) noexcept {
        if (!token) return;
        auto* slot=static_cast<Slot*>(token);
        slot->owner.reset();
        slot->claimed.store(false,std::memory_order_release);
    }
private:
    struct Slot { std::atomic<bool> claimed{false};std::shared_ptr<const void> owner; };
    std::array<Slot,Capacity> slots_{};
};
namespace AnalysisTraceOwnerDetail {
    // Raw process-lifetime storage has no destructor: a recorder can still own
    // a token after its renderer instance has been destroyed. This one-time
    // construction is invoked by plugin setup, before the sink is installed.
    inline AnalysisTraceOwnerTokenPool& Storage() noexcept {
        struct Holder {
            alignas(AnalysisTraceOwnerTokenPool) unsigned char bytes[sizeof(AnalysisTraceOwnerTokenPool)]{};
            AnalysisTraceOwnerTokenPool* pool;
            Holder() noexcept : pool(::new (static_cast<void*>(bytes)) AnalysisTraceOwnerTokenPool{}) {}
        };
        static Holder holder;
        return *holder.pool;
    }
    // Constant-initialized atomic lookup avoids a first-use static-init guard
    // on the render callback. If setup was skipped, the frame is dropped.
    inline std::atomic<AnalysisTraceOwnerTokenPool*>& Pointer() noexcept {
        static std::atomic<AnalysisTraceOwnerTokenPool*> value{nullptr};
        return value;
    }
}
inline void InitializeAnalysisTraceOwnerPool() noexcept {
    AnalysisTraceOwnerDetail::Pointer().store(&AnalysisTraceOwnerDetail::Storage(),std::memory_order_release);
}
inline void* __cdecl RetainAnalysisTraceOwner(const void* context) noexcept {
    if (!context) return nullptr;
    auto* pool=AnalysisTraceOwnerDetail::Pointer().load(std::memory_order_acquire);
    if (!pool) return nullptr;
    return pool->TryRetain(*static_cast<const std::shared_ptr<const void>*>(context));
}
inline void __cdecl ReleaseAnalysisTraceOwner(void* token) noexcept {
    AnalysisTraceOwnerTokenPool::Release(token);
}
