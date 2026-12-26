#pragma once

#include <algorithm>
#include <cstdlib>
#include <new>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "RingBuffer.h"

#include "Config.h"

namespace wng {

inline constexpr uint64_t kPluginTimeout = 5'000'000'000ull;
inline bool liveBeat(uint64_t beat, uint64_t now) noexcept
{
    return beat != 0 && (beat >= now || now - beat <= kPluginTimeout);
}

// One SPSC endpoint per role. A standby instance never touches another
// instance's selections or cursors. The timestamp and owner change together.
class Endpoint
{
public:
    bool claim(std::atomic<uint64_t>& slot, uint64_t now) const noexcept
    {
        auto current = slot.load(std::memory_order_acquire);
        const uint32_t tick = static_cast<uint32_t>(now / 1'000'000);
        const int32_t age = static_cast<int32_t>(tick - static_cast<uint32_t>(current));
        if (current && (current >> 32) != id && age <= 5000)
            return false;
        return slot.compare_exchange_strong(current, (id << 32) | tick, std::memory_order_acq_rel);
    }

    bool owns(const std::atomic<uint64_t>& slot) const noexcept
    {
        return (slot.load(std::memory_order_acquire) >> 32) == id;
    }

    void release(std::atomic<uint64_t>& slot) const noexcept
    {
        auto current = slot.load(std::memory_order_acquire);
        if ((current >> 32) == id)
            slot.compare_exchange_strong(current, 0, std::memory_order_acq_rel);
    }

private:
    const uint64_t id = arc4random() | 1u;
};

struct SharedText
{
    std::atomic<char> bytes[kRingNameSize] {};
    void set(const std::string& text)
    {
        const auto count = std::min(text.size(), kRingNameSize - 1);
        for (size_t i = 0; i < count; ++i) bytes[i].store(text[i], std::memory_order_relaxed);
        bytes[count].store(0, std::memory_order_relaxed);
    }
    std::string get() const
    {
        std::string result;
        for (const auto& byte : bytes)
        {
            const auto ch = byte.load(std::memory_order_relaxed);
            if (! ch) break;
            result += ch;
        }
        return result;
    }
};

struct alignas(64) ControlBlock
{
    std::atomic<uint32_t> magic { 0 };
    std::atomic<uint32_t> version { 0 };

    // ---- Capture plug-in -> Agent -------------------------------------------
    std::atomic<uint32_t> captureSeq { 0 };
    std::atomic<uint32_t> mode { 0 };          // CaptureMode
    std::atomic<int32_t>  appPID { -1 };
    std::atomic<uint32_t> appObjectID { 0 };
    std::atomic<int32_t>  capturePair { kDefaultCapturePair };
    std::atomic<uint32_t> hostRate { 0 };
    SharedText appBundleID;
    SharedText appName;
    std::atomic<uint64_t> captureOwner { 0 };
    std::atomic<uint64_t> returnOwner { 0 };
    std::atomic<uint32_t> captureApplied { 0 };
    std::atomic<uint32_t> returnApplied { 0 };

    // Plug-ins bump these from their UI timer. When a heartbeat goes stale the
    // Agent releases the tap, so a crashed DAW cannot leave an App muted.
    std::atomic<uint64_t> captureHeartbeat { 0 };
    std::atomic<uint64_t> returnHeartbeat { 0 };

    // ---- Return plug-in -> Agent -------------------------------------------
    std::atomic<uint32_t> returnSeq { 0 };
    std::atomic<int32_t>  returnPair { kDefaultReturnPair };
    std::atomic<uint32_t> returnHostRate { 0 };

    // ---- Agent -> plug-ins -------------------------------------------------
    std::atomic<uint64_t> heartbeat { 0 };
    std::atomic<uint32_t> state { 0 };         // State
    std::atomic<uint32_t> fault { 0 };         // Fault
    std::atomic<uint32_t> tapState { 0 };      // State
    std::atomic<uint32_t> tapFault { 0 };
    std::atomic<uint32_t> channelState { 0 };
    std::atomic<uint32_t> channelFault { 0 };
    std::atomic<uint32_t> returnState { 0 };
    std::atomic<uint32_t> returnFault { 0 };
    std::atomic<uint32_t> permissionRaw { 0xFFFFFFFFu };
    std::atomic<uint32_t> microphoneRaw { 0xFFFFFFFFu };
    std::atomic<uint32_t> permissionRequestSeq { 0 };
    std::atomic<uint32_t> tapRate { 0 };
    std::atomic<float>    tapGain { 1.0f };    // inverse of the tap headroom loss
    std::atomic<float>    tapPeak { 0.0f };
    std::atomic<float>    channelPeak { 0.0f };
    std::atomic<float>    returnPeak { 0.0f };
    std::atomic<uint32_t> returnActive { 0 };
};

enum class CaptureMode : uint32_t { Off = 0, App = 1, Channel = 2, Both = 3 };

// Shared-memory control block mapping. Both the Agent and the plug-ins use it;
// the first process to run creates the object 0600 and owns its lifetime.
class ControlMapping
{
public:
    ControlMapping() = default;
    ~ControlMapping();

    ControlMapping(const ControlMapping&) = delete;
    ControlMapping& operator= (const ControlMapping&) = delete;

    bool open();
    void close();
    ControlBlock* block() const noexcept { return block_; }

private:
    int fd_ = -1;
    void* base_ = nullptr;
    size_t size_ = 0;
    ControlBlock* block_ = nullptr;
};

// shm_open names are per-machine, so the uid is part of every name and each
// object is created mode 0600: no other local account can read or inject audio.
inline std::string controlName()
{
    return "/wng4." + std::to_string(static_cast<unsigned>(getuid())) + ".ctl";
}

inline std::string tapRingName()
{
    return "/wng4." + std::to_string(static_cast<unsigned>(getuid())) + ".tap";
}

inline std::string channelRingName()
{
    return "/wng4." + std::to_string(static_cast<unsigned>(getuid())) + ".ch";
}

inline std::string returnRingName()
{
    return "/wng4." + std::to_string(static_cast<unsigned>(getuid())) + ".ret";
}

inline ControlMapping::~ControlMapping()
{
    close();
}

inline bool ControlMapping::open()
{
    if (block_ != nullptr)
        return true;

    size_ = sizeof(ControlBlock);
    const std::string name = controlName();

    fd_ = ::shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    const bool fresh = fd_ >= 0;

    if (fresh)
    {
        if (::ftruncate(fd_, static_cast<off_t>(size_)) != 0)
        {
            close();
            ::shm_unlink(name.c_str());
            return false;
        }
    }
    else
    {
        fd_ = ::shm_open(name.c_str(), O_RDWR, 0600);
    }

    if (fd_ < 0)
        return false;

    struct stat st {};
    if (::fstat(fd_, &st) != 0 || st.st_size < static_cast<off_t>(size_))
    {
        close();
        return false;
    }
    base_ = ::mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);

    if (base_ == MAP_FAILED)
    {
        base_ = nullptr;
        ::close(fd_);
        fd_ = -1;
        return false;
    }

    block_ = static_cast<ControlBlock*>(base_);

    if (! fresh && (block_->magic.load(std::memory_order_acquire) != kRingMagic
                    || block_->version.load(std::memory_order_relaxed) != kRingVersion))
    {
        close();
        return false;
    }
    if (fresh)
    {
        new (block_) ControlBlock();
        block_->version.store(kRingVersion, std::memory_order_relaxed);
        block_->capturePair.store(kDefaultCapturePair, std::memory_order_relaxed);
        block_->returnPair.store(kDefaultReturnPair, std::memory_order_relaxed);
        block_->magic.store(kRingMagic, std::memory_order_release);
    }

    return true;
}

inline void ControlMapping::close()
{
    if (base_ != nullptr)
        ::munmap(base_, size_);

    if (fd_ >= 0)
        ::close(fd_);

    base_ = nullptr;
    block_ = nullptr;
    fd_ = -1;
    size_ = 0;
}

} // namespace wng
