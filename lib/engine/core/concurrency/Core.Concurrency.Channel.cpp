module;
#include "pP/Macros.h"
module engine.core;
import :concurrency.channel;
import std;

namespace pP {
    // ------------------------------------------------------------------
    // a channel is a lock-free MPSC circular buffer for fast message passing between threads
    // ------------------------------------------------------------------

    class ChannelErrorCategory final : public std::error_category {
    public:
        [[nodiscard]] const char *name() const noexcept override {
            return "channel";
        }

        [[nodiscard]] std::string message(const int ev) const override {
            switch (static_cast<RawChannel::errc>(ev)) {
                case RawChannel::error_closed: return "channel is closed";
                case RawChannel::error_empty: return "channel is empty";
                case RawChannel::error_full: return "channel is full";
                case RawChannel::error_invalid: return "invalid channel argument";
                default: return std::format("unknown channel result ({})", ev);
            }
        }

        [[nodiscard]] std::error_condition default_error_condition(const int ev) const noexcept override {
            switch (static_cast<RawChannel::errc>(ev)) {
                case RawChannel::error_invalid: return std::errc::invalid_argument;
                default: return {ev, *this};
            }
        }
    };

    static const ChannelErrorCategory g_channel_error_category{};

    [[nodiscard]] const std::error_category &error_category() noexcept {
        return g_channel_error_category;
    }

    [[nodiscard]] std::error_code make_error_code(const RawChannel::errc error) noexcept {
        return std::error_code{static_cast<int>(error), g_channel_error_category};
    }

    RawChannel::RawChannel(const std::size_t buffer_size)
        : m_data{hal::ringBufferAlloc(buffer_size)}, m_capacity(buffer_size) {
        PPR_ASSERT(std::has_single_bit(m_capacity) && "buffer size must be a power of 2");
        mem::poisonReserved(m_data, m_capacity);
    }

    RawChannel::RawChannel() : RawChannel(static_cast<std::size_t>(hal::page_granularity)) {
    }

    RawChannel::RawChannel(const std::size_t num_elements, const std::size_t element_size)
        : RawChannel(std::bit_ceil(alignForward(num_elements * alignSize(element_size), hal::page_granularity))) {
    }

    RawChannel::~RawChannel() noexcept {
        if (m_data == nullptr) [[unlikely]] {
            return;
        }
        if (not isClosedOrClosing()) {
            [[maybe_unused]] auto _ = close();
        }
        mem::poisonDestroyed(m_data, m_capacity);
        hal::ringBufferFree(m_data, m_capacity);
    }

    bool RawChannel::isOpened() const noexcept {
        return m_status.load(std::memory_order_acquire) == status_opened;
    }

    bool RawChannel::isClosed() const noexcept {
        return m_status.load(std::memory_order_acquire) == status_closed;
    }

    bool RawChannel::isClosedOrClosing() const noexcept {
        return m_status.load(std::memory_order_acquire) != status_opened;
    }

    std::size_t RawChannel::capacity() const noexcept {
        return m_capacity;
    }

    TagPtr<ISignal> RawChannel::subscribeEvent(TagPtr<ISignal> signal) noexcept {
        return m_on_produced.subscribeEvent(std::move(signal));
    }

    void RawChannel::unsubscribeEvent(TagPtr<ISignal> signal, TagPtr<ISignal> restore) noexcept {
        return m_on_produced.unsubscribeEvent(std::move(signal), std::move(restore));
    }

    bool RawChannel::pollEvent() noexcept {
        return m_on_produced.pollEvent() ||
               m_read.load(std::memory_order_acquire) != m_commit.load(std::memory_order_acquire);
    }

    void RawChannel::resetEvent() noexcept {
        m_on_produced.resetEvent();
        if (m_read.load(std::memory_order_acquire) != m_commit.load(std::memory_order_acquire)) {
            m_on_produced.emitEvent();
        }
    }

    auto RawChannel::flush() noexcept -> std::error_code {
        auto hdr = producerReserve(sizeof(std::atomic_flag), wait_if_full);

        if (not hdr.has_value()) [[unlikely]] {
            return make_error_code(hdr.error());
        }

        alignas(hal::cacheline_size_v) std::atomic_flag flush_signal{};

        // C++23 std::start_lifetime_as is unavailable in this libc++; launder over
        // reinterpreted storage is the portable spelling (MSVC accepts both).
        // noinspection ClangdErrorsAndWarnings
        *std::launder(static_cast<std::atomic_flag **>(hdr->data())) = &flush_signal;

        producerSubmit_(*hdr, RecordHeader::flag_flush);

        flush_signal.wait(false, std::memory_order_acquire);
        return {};
    }

    auto RawChannel::close() noexcept -> std::error_code {
        if (int expected_status = status_opened; not m_status.compare_exchange_strong(
                expected_status, status_closing, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            return make_error_code(error_closed);
        }

        auto hdr = producerReserve_(0u, wait_if_full, status_closing);
        if (not hdr.has_value()) [[unlikely]] {
            m_status.store(status_closed, std::memory_order_release);

            m_commit.notify_one();
            m_on_produced.emitEvent();

            return make_error_code(hdr.error());
        }

        producerSubmit_(*hdr, RecordHeader::flag_close);
        return {};
    }

    auto RawChannel::producerReserve(const std::size_t size_bytes, const EBackPressure policy) noexcept
        -> std::expected<Record, errc> {
        if (isClosedOrClosing()) [[unlikely]] {
            return std::unexpected(error_closed);
        }

        return producerReserve_(size_bytes, policy, status_opened);
    }

    auto RawChannel::producerReserve_(
        const std::size_t size_bytes, const EBackPressure policy, const EStatus_ admitted_status) noexcept
        -> std::expected<Record, errc> {
        const std::size_t record_size = alignSize(size_bytes);
        if (not PPR_ENSURE(record_size <= m_capacity)) [[unlikely]] {
            return std::unexpected(error_full);
        }

        std::unique_lock lock(m_producer_mutex);
        while (true) {
            // Normal writers must stop once close starts; only the closer may
            // reserve the terminal record while the channel is closing.
            if (m_status.load(std::memory_order_acquire) != admitted_status) [[unlikely]] {
                return std::unexpected(error_closed);
            }

            const std::size_t read_pos = m_read.load(std::memory_order_acquire);
            if (const std::size_t used = m_write - read_pos; used + record_size > m_capacity) [[unlikely]] {
                switch (policy) {
                    case drop_if_full: return std::unexpected(error_full);
                    case wait_if_full:
                        // A busy head must be submitted before the consumer can
                        // free space. Let its producer take the mutex.
                        lock.unlock();
                        m_read.wait(read_pos, std::memory_order_acquire);
                        lock.lock();
                        continue;
                    case yield_if_full:
                        lock.unlock();
                        std::this_thread::yield();
                        lock.lock();
                        continue;
                }
            }

            const std::size_t offset = m_write & (m_capacity - 1u);
            void *const p_reserved_block = static_cast<std::byte *>(m_data) + offset;
            m_write += record_size;

            mem::unpoisonUninitialized(p_reserved_block, record_size);

            return Record{*new (p_reserved_block) RecordHeader{
                .m_flags = RecordHeader::flag_busy,
                .m_available_size = safe_narrowing{record_size - sizeof(RecordHeader)}}};
        }
    }

    void RawChannel::advanceCommit_() noexcept {
        std::size_t commit = m_commit.load(std::memory_order_relaxed);

        while (commit < m_write) {
            const std::size_t offset = commit & (m_capacity - 1u);
            // noinspection ClangdErrorsAndWarnings
            const auto *hdr = std::launder(reinterpret_cast<RecordHeader *>(static_cast<std::byte *>(m_data) + offset));

            if (hdr->m_flags & RecordHeader::flag_busy) {
                break;
            }

            commit += alignSize(hdr->m_available_size);
        }

        m_commit.store(commit, std::memory_order_release);
        m_commit.notify_one();

        m_on_produced.emitEvent();
    }

    void RawChannel::producerSubmit(RecordHeader &written) noexcept {
        producerSubmit_(written, RecordHeader::none);
    }

    void RawChannel::producerSubmit_(RecordHeader &written, const RecordHeader::EFlags flags) noexcept {
        const std::lock_guard lock(m_producer_mutex);
        // Publish the marker kind and clear busy together under the commit lock.
        written.m_flags = (written.m_flags | flags) & ~RecordHeader::flag_busy;
        advanceCommit_();
    }

    void RawChannel::producerDiscard(RecordHeader &written) noexcept {
        const std::lock_guard lock(m_producer_mutex);
        written.m_flags = RecordHeader::flag_discard;
        advanceCommit_();
    }

    auto RawChannel::consumerAcquire(const EPolling policy) noexcept -> std::expected<Record, errc> {
        while (true) {
            const std::size_t read_pos = m_read.load(std::memory_order_relaxed);
            const std::size_t commit_pos = m_commit.load(std::memory_order_acquire);

            if (read_pos == commit_pos) {
                switch (policy) {
                    case block_until_available: m_commit.wait(commit_pos, std::memory_order_acquire); continue;
                    case peek_without_blocking: return std::unexpected(error_empty);
                }
            }

            const std::size_t offset = read_pos & (m_capacity - 1u);
            // noinspection ClangdErrorsAndWarnings
            auto *const hdr = std::launder(reinterpret_cast<RecordHeader *>(static_cast<std::byte *>(m_data) + offset));

            const std::uint32_t f = hdr->m_flags;
            PPR_ASSERT(!(f & RecordHeader::flag_busy));

            if (f & (RecordHeader::flag_close | RecordHeader::flag_discard | RecordHeader::flag_flush)) [[unlikely]] {
                PPR_ASSERT(not (f & RecordHeader::flag_close) || hdr->m_available_size == 0u);
                const std::size_t record_size = alignSize(hdr->m_available_size);

                if (f & RecordHeader::flag_flush) {
                    PPR_ASSERT(hdr->m_available_size >= sizeof(std::atomic_flag));
                    // noinspection ClangdErrorsAndWarnings
                    auto *const p_atomic_signal = *std::launder(
                        reinterpret_cast<std::atomic_flag *const *>(hdr->data()));

                    p_atomic_signal->test_and_set(std::memory_order_release);
                    p_atomic_signal->notify_all();
                }

                mem::poisonDestroyed(static_cast<void *>(hdr), record_size);

                m_read.fetch_add(record_size, std::memory_order_release);
                m_read.notify_all();

                if (f & RecordHeader::flag_close) {
                    m_status.store(status_closed, std::memory_order_release);
                    return std::unexpected(error_closed);
                }
                continue;
            }

            return Record{*hdr};
        }
    }

    void RawChannel::consumerRelease(const RecordHeader &read) noexcept {
        const std::size_t record_size = alignSize(read.m_available_size);
        mem::poisonDestroyed(static_cast<void *>(const_cast<RecordHeader *>(&read)), record_size);

        m_read.fetch_add(record_size, std::memory_order_release);
        m_read.notify_all();
    }
}
