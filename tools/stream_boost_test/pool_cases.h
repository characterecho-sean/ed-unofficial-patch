#pragma once

#include <array>
#include <cstdio>

namespace {
int poolChecks = 0, poolFailures = 0;
void checkPool(bool ok, const char* label) {
    ++poolChecks;
    if (!ok) { ++poolFailures; std::printf("FAIL: %s\n", label); }
}
template<class T, size_t N> void putPool(std::array<uint8_t, N>& bytes, size_t offset, T value) {
    std::memcpy(bytes.data() + offset, &value, sizeof(value));
}
template<class T, size_t N> T getPool(const std::array<uint8_t, N>& bytes, size_t offset) {
    T value{};
    std::memcpy(&value, bytes.data() + offset, sizeof(value));
    return value;
}
void __fastcall poolLock(uintptr_t);
void __fastcall poolUnlock(uintptr_t);
struct PoolFixture {
    std::array<uintptr_t, 2> vtable{{reinterpret_cast<uintptr_t>(&poolLock), reinterpret_cast<uintptr_t>(&poolUnlock)}};
    uintptr_t scheduler = reinterpret_cast<uintptr_t>(vtable.data());
    std::array<uint8_t, 0x18> service{};
    std::array<uint8_t, 0x18> replacementService{};
    std::array<uint8_t, 0x28> manager{};
    std::array<uint8_t, 0x30> pool{};
    std::array<uint8_t, 0x20> active{};
    enum class OnLock { None, Checkout, Raised, BadManager, ServiceChanged, SchedulerChanged } onLock = OnLock::None;
    bool locked = false, setterFault = false, boundaryViolation = false;
    unsigned locks = 0, unlocks = 0, setters = 0;
    uintptr_t badMemory = 0;
    PoolFixture() {
        putPool(service, kOffFresServiceSched, reinterpret_cast<uintptr_t>(&scheduler));
        putPool(service, kOffFresServiceMgr, reinterpret_cast<uintptr_t>(manager.data()));
        putPool(manager, kOffFresMgrPool, reinterpret_cast<uintptr_t>(pool.data()));
        putPool(manager, kOffFresMgrActive, reinterpret_cast<uintptr_t>(active.data()));
        putPool(pool, kOffFresPoolAlloc, uint64_t(16));
        putPool(pool, kOffFresPoolFree, uint64_t(16));
        putPool(pool, kOffFresPoolCap, uint64_t(16));
    }
};
PoolFixture* currentPool = nullptr;
uintptr_t poolImageBase = 0;
void __fastcall poolLock(uintptr_t scheduler) {
    auto& f = *currentPool;
    ++f.locks;
    f.boundaryViolation |= scheduler != reinterpret_cast<uintptr_t>(&f.scheduler) || f.locked;
    f.locked = true;
    if (f.onLock == PoolFixture::OnLock::Checkout) {
        putPool(f.pool, kOffFresPoolFree, uint64_t(15));
        putPool(f.active, kOffFresActiveCount, uint64_t(1));
    } else if (f.onLock == PoolFixture::OnLock::Raised) {
        putPool(f.pool, kOffFresPoolAlloc, uint64_t(63));
        putPool(f.pool, kOffFresPoolFree, uint64_t(63));
        putPool(f.pool, kOffFresPoolCap, uint64_t(63));
    } else if (f.onLock == PoolFixture::OnLock::BadManager) {
        putPool(f.service, kOffFresServiceMgr, f.badMemory);
    } else if (f.onLock == PoolFixture::OnLock::ServiceChanged) {
        f.replacementService = f.service;
        const uintptr_t replacement = reinterpret_cast<uintptr_t>(f.replacementService.data());
        std::memcpy(reinterpret_cast<void*>(poolImageBase + kFresServiceGlobalRva), &replacement, sizeof(replacement));
    } else if (f.onLock == PoolFixture::OnLock::SchedulerChanged) {
        putPool(f.service, kOffFresServiceSched, uintptr_t(0));
    }
}
void __fastcall poolUnlock(uintptr_t scheduler) {
    auto& f = *currentPool;
    ++f.unlocks;
    f.boundaryViolation |= scheduler != reinterpret_cast<uintptr_t>(&f.scheduler) || !f.locked;
    f.locked = false;
}
void __fastcall poolSetter(uintptr_t service, uint64_t capacity) {
    auto& f = *currentPool;
    ++f.setters;
    f.boundaryViolation |= !f.locked || service != reinterpret_cast<uintptr_t>(f.service.data()) || capacity != 63;
    if (f.setterFault) RaiseException(0xE0000404u, 0, 0, nullptr);
    putPool(f.pool, kOffFresPoolAlloc, capacity);
    putPool(f.pool, kOffFresPoolFree, capacity);
    putPool(f.pool, kOffFresPoolCap, capacity);
}
bool resizePool(uintptr_t exeBase, PoolFixture& f, PoolSnapshot& before, uintptr_t scheduler = 0) {
    currentPool = &f;
    poolImageBase = exeBase;
    const uintptr_t service = reinterpret_cast<uintptr_t>(f.service.data());
    std::memcpy(reinterpret_cast<void*>(exeBase + kFresServiceGlobalRva), &service, sizeof(service));
    return setMaxStreamsIfPoolIdleLocked(exeBase, reinterpret_cast<uintptr_t>(f.service.data()),
                                         scheduler ? scheduler : reinterpret_cast<uintptr_t>(&f.scheduler), 63, &before);
}
int runPoolCases() {
    // The production entry address calls a fake setter; every pool read and lock route remains production code.
    auto* image = static_cast<uint8_t*>(VirtualAlloc(nullptr, kFresServiceGlobalRva + 4096u,
                                                   MEM_RESERVE, PAGE_NOACCESS));
    void* inaccessible = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    if (!image || !inaccessible) return 2;
    for (uint32_t rva : {kFresSetMaxStreamsRva, kFresServiceGlobalRva}) {
        if (!VirtualAlloc(image + (rva & ~uint32_t(4095)), 4096, MEM_COMMIT, PAGE_READWRITE)) return 2;
    }
    auto* entry = image + kFresSetMaxStreamsRva;
    const uint8_t jump[] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    std::memcpy(entry, jump, sizeof(jump));
    const uintptr_t target = reinterpret_cast<uintptr_t>(&poolSetter);
    std::memcpy(entry + 2, &target, sizeof(target));
    DWORD oldProtect = 0;
    if (!VirtualProtect(entry, sizeof(jump), PAGE_EXECUTE_READ, &oldProtect) ||
        !FlushInstructionCache(GetCurrentProcess(), entry, sizeof(jump))) return 2;
    const uintptr_t exeBase = reinterpret_cast<uintptr_t>(image);
    {
        PoolFixture f;
        PoolSnapshot before{};
        checkPool(resizePool(exeBase, f, before), "idle pool is resized");
        checkPool(f.setters == 1 && getPool<uint64_t>(f.pool, kOffFresPoolCap) == 63, "setter changes idle capacity exactly once");
        checkPool(before.valid && before.poolCap == 16 && before.poolFree == 16 && before.activeCount == 0,
                  "success reports the actual locked pre-resize state");
        checkPool(f.locks == 1 && f.unlocks == 1 && !f.locked && !f.boundaryViolation, "resize holds the scheduler lock through setter and releases it");
    }
    for (auto mode : {PoolFixture::OnLock::Checkout, PoolFixture::OnLock::Raised,
                     PoolFixture::OnLock::ServiceChanged, PoolFixture::OnLock::SchedulerChanged}) {
        PoolFixture f;
        f.onLock = mode;
        PoolSnapshot before{};
        checkPool(!resizePool(exeBase, f, before) && f.setters == 0, "changed pool state while acquiring lock prevents resize");
        checkPool(!before.valid && !f.locked && f.unlocks == 1 && !f.boundaryViolation, "refused resize releases lock without publishing a result");
    }
    for (unsigned missing = 0; missing < 4; ++missing) {
        PoolFixture f;
        uintptr_t scheduler = reinterpret_cast<uintptr_t>(&f.scheduler);
        if (missing == 0) scheduler = 1;
        if (missing == 1) f.scheduler = 0;
        if (missing == 2) f.vtable[0] = 0;
        if (missing == 3) f.vtable[1] = 0;
        PoolSnapshot before{};
        checkPool(!resizePool(exeBase, f, before, scheduler) && f.setters == 0 && !before.valid,
                  "missing scheduler or lock pair refuses mutation");
        checkPool(f.locks == 0 && f.unlocks == 0 && !f.boundaryViolation, "missing lock interface has no partial acquisition or unlocked setter");
    }
    {
        PoolFixture f;
        putPool(f.manager, kOffFresMgrActive, uintptr_t(0));
        PoolSnapshot before{};
        checkPool(!resizePool(exeBase, f, before) && f.setters == 0 && !before.valid,
                  "unknown active-list state is not accepted as idle");
        checkPool(!f.locked && f.unlocks == 1, "unknown active state releases scheduler lock");
    }
    for (unsigned busy = 0; busy < 5; ++busy) {
        PoolFixture f;
        if (busy == 0) {
            putPool(f.pool, kOffFresPoolAlloc, uint64_t(15));
            putPool(f.pool, kOffFresPoolFree, uint64_t(15));
        }
        if (busy == 1) putPool(f.pool, kOffFresPoolFree, uint64_t(15));
        if (busy == 2) putPool(f.active, kOffFresActiveCount, uint64_t(1));
        if (busy == 3) {
            putPool(f.pool, kOffFresPoolAlloc, uint64_t(8));
            putPool(f.pool, kOffFresPoolFree, uint64_t(8));
            putPool(f.pool, kOffFresPoolCap, uint64_t(8));
        }
        if (busy == 4) putPool(f.pool, kOffFresPoolCap, uint64_t(63));
        PoolSnapshot before{};
        checkPool(!resizePool(exeBase, f, before) && f.setters == 0 && !before.valid,
                  "busy, undersized or already sufficient pool is unchanged");
        checkPool(!f.locked && f.unlocks == 1 && !f.boundaryViolation, "no-op pool route releases lock");
    }
    for (bool setterFault : {false, true}) {
        PoolFixture f;
        f.setterFault = setterFault;
        f.badMemory = reinterpret_cast<uintptr_t>(inaccessible);
        if (!setterFault) f.onLock = PoolFixture::OnLock::BadManager;
        PoolSnapshot before{};
        checkPool(!resizePool(exeBase, f, before) && !before.valid, "faulted read or setter reports no successful resize");
        checkPool(f.setters == unsigned(setterFault) && !f.locked && f.unlocks == 1 && !f.boundaryViolation,
                  "fault after acquisition still releases the scheduler lock");
    }
    VirtualFree(inaccessible, 0, MEM_RELEASE);
    VirtualFree(image, 0, MEM_RELEASE);
    std::printf("stream pool routes: %d checks, %d failures\n", poolChecks, poolFailures);
    return poolFailures ? 1 : 0;
}
}  // namespace
