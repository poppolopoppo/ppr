#pragma once

// Private checkpoint implementation header, included after the module imports.
namespace pP::colony {
    PPR_DEFINE_LOG_CATEGORY(CheckpointStorage, info, none)

    namespace {
        // ------------------------------------------------------------------
        // native publication handles
        // ------------------------------------------------------------------

        enum class ECheckpointOpen {
            read,
            temporary,
            lock,
            synchronize
        };

        [[nodiscard]] std::error_code nativeCheckpointError() noexcept {
#if defined(_WIN32)
            return {static_cast<int>(::GetLastError()), std::system_category()};
#else
            return {errno, std::generic_category()};
#endif
        }

        class CheckpointFile {
#if defined(_WIN32)
            HANDLE m_file{INVALID_HANDLE_VALUE};
            static inline const HANDLE invalid_file = INVALID_HANDLE_VALUE;
#else
            int m_file{-1};
            static constexpr int invalid_file = -1;
#endif

        public:
            CheckpointFile() = default;
            CheckpointFile(const CheckpointFile &) = delete;
            CheckpointFile &operator=(const CheckpointFile &) = delete;

            ~CheckpointFile() noexcept {
                // Best-effort during exceptional unwinding; normal paths retain close errors.
                PPR_LOG_WARNING_ON_FAIL(CheckpointStorage, close());
            }

            [[nodiscard]] std::error_code open(const std::filesystem::path &path, const ECheckpointOpen mode) {
                PPR_ASSERT(m_file == invalid_file);
#if defined(_WIN32)
                const DWORD access = mode == ECheckpointOpen::read ? GENERIC_READ : GENERIC_READ | GENERIC_WRITE;
                const DWORD disposition = mode == ECheckpointOpen::temporary ? CREATE_NEW
                                          : mode == ECheckpointOpen::lock    ? OPEN_ALWAYS
                                                                             : OPEN_EXISTING;
                const DWORD shares = mode == ECheckpointOpen::temporary
                                         ? 0u
                                         : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
                m_file = ::CreateFileW(
                    path.c_str(), access, shares, nullptr, disposition, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
                const int flags = mode == ECheckpointOpen::temporary ? O_CREAT | O_EXCL | O_RDWR
                                  : mode == ECheckpointOpen::lock    ? O_CREAT | O_RDWR
                                                                     : O_RDONLY;
                do {
                    m_file = ::open(path.c_str(), flags | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
                } while (m_file == invalid_file and errno == EINTR);
#endif
                const auto error = m_file == invalid_file ? nativeCheckpointError() : std::error_code{};
                if (mode == ECheckpointOpen::read and error == std::errc::no_such_file_or_directory) {
                    return error; // The slot may not have two final names yet.
                }

                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, error);
                return {};
            }

            [[nodiscard]] std::error_code lock() {
#if defined(_WIN32)
                OVERLAPPED range{};
                const bool locked = ::LockFileEx(m_file, LOCKFILE_EXCLUSIVE_LOCK, 0u, 1u, 0u, &range) != 0;
#else
                int result;
                do {
                    result = ::flock(m_file, LOCK_EX);
                } while (result == -1 and errno == EINTR);
                const bool locked = result == 0;
#endif
                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, locked ? std::error_code{} : nativeCheckpointError());
                return {};
            }

            [[nodiscard]] std::error_code openDurabilityScope(const std::filesystem::path &directory) {
                PPR_ASSERT(m_file == invalid_file);
#if defined(_WIN32)
                // Win32 documents a volume flush as the persistent namespace barrier.
                // Acquire it before writing; Windows requires administrative access.
                std::wstring mount(32768u, L'\0');
                PPR_RETURN_ERROR_ON_FAIL(
                    CheckpointStorage, ::GetVolumePathNameW(directory.c_str(), mount.data(), DWORD(mount.size()))
                                           ? std::error_code{}
                                           : nativeCheckpointError());

                std::array<wchar_t, 64u> volume{};
                PPR_RETURN_ERROR_ON_FAIL(
                    CheckpointStorage,
                    ::GetVolumeNameForVolumeMountPointW(mount.c_str(), volume.data(), DWORD(volume.size()))
                        ? std::error_code{}
                        : nativeCheckpointError());
                const std::wstring_view name{volume.data()};
                const std::wstring device{name.substr(0u, name.size() - 1u)};
                m_file = ::CreateFileW(
                    device.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0u,
                    nullptr);
#else
                do {
                    m_file = ::open(directory.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY);
                } while (m_file == invalid_file and errno == EINTR);
#endif
                PPR_RETURN_ERROR_ON_FAIL(
                    CheckpointStorage, m_file == invalid_file ? nativeCheckpointError() : std::error_code{});
                return {};
            }

            [[nodiscard]] std::error_code close() noexcept {
                if (m_file == invalid_file) {
                    return {};
                }

                const auto file = std::exchange(m_file, invalid_file);
#if defined(_WIN32)
                const bool closed = ::CloseHandle(file) != 0;
#else
                // Linux closes the descriptor even on EINTR; retry could close a reused descriptor.
                const bool closed = ::close(file) == 0;
#endif
                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, closed ? std::error_code{} : nativeCheckpointError());
                return {};
            }

            [[nodiscard]] std::error_code sync() const {
#if defined(_WIN32)
                const bool synced = ::FlushFileBuffers(m_file) != 0;
#else
                int result;
                do {
                    result = ::fsync(m_file);
                } while (result == -1 and errno == EINTR);
                const bool synced = result == 0;
#endif
                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, synced ? std::error_code{} : nativeCheckpointError());
                return {};
            }

            [[nodiscard]] Expected<u64> size() const {
#if defined(_WIN32)
                LARGE_INTEGER status{};
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    CheckpointStorage, ::GetFileSizeEx(m_file, &status) ? std::error_code{} : nativeCheckpointError());
                return static_cast<u64>(status.QuadPart);
#else
                struct stat status{};
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    CheckpointStorage, ::fstat(m_file, &status) == 0 ? std::error_code{} : nativeCheckpointError());
                PPR_RETURN_UNEXPECTED_ON_FAIL(
                    CheckpointStorage,
                    S_ISREG(status.st_mode) ? std::error_code{} : std::make_error_code(std::errc::bad_message));
                return static_cast<u64>(status.st_size);
#endif
            }

            [[nodiscard]] std::error_code rewind() const {
#if defined(_WIN32)
                const bool moved = ::SetFilePointerEx(m_file, LARGE_INTEGER{}, nullptr, FILE_BEGIN) != 0;
#else
                const bool moved = ::lseek(m_file, 0, SEEK_SET) == 0;
#endif
                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, moved ? std::error_code{} : nativeCheckpointError());
                return {};
            }

            [[nodiscard]] std::error_code read(std::span<u8> bytes) const {
                while (not bytes.empty()) {
#if defined(_WIN32)
                    DWORD count{};
                    const bool transferred = ::ReadFile(m_file, bytes.data(), DWORD(bytes.size()), &count, nullptr) !=
                                             0;
#else
                    ssize_t count;
                    do {
                        count = ::read(m_file, bytes.data(), bytes.size());
                    } while (count == -1 and errno == EINTR);
                    const bool transferred = count >= 0;
#endif
                    PPR_RETURN_ERROR_ON_FAIL(
                        CheckpointStorage, transferred ? std::error_code{} : nativeCheckpointError());
                    PPR_RETURN_ERROR_ON_FAIL(
                        CheckpointStorage,
                        count != 0 ? std::error_code{} : std::make_error_code(std::errc::bad_message));

                    bytes = bytes.subspan(static_cast<std::size_t>(count));
                }
                return {};
            }

            [[nodiscard]] std::error_code write(std::span<const u8> bytes) const {
                while (not bytes.empty()) {
#if defined(_WIN32)
                    DWORD count{};
                    const bool transferred = ::WriteFile(m_file, bytes.data(), DWORD(bytes.size()), &count, nullptr) !=
                                             0;
#else
                    ssize_t count;
                    do {
                        count = ::write(m_file, bytes.data(), bytes.size());
                    } while (count == -1 and errno == EINTR);
                    const bool transferred = count >= 0;
#endif
                    PPR_RETURN_ERROR_ON_FAIL(
                        CheckpointStorage, transferred ? std::error_code{} : nativeCheckpointError());
                    PPR_RETURN_ERROR_ON_FAIL(
                        CheckpointStorage, count != 0 ? std::error_code{} : std::make_error_code(std::errc::io_error));

                    bytes = bytes.subspan(static_cast<std::size_t>(count));
                }
                return {};
            }
        };

        // ------------------------------------------------------------------
        // generation names and envelopes
        // ------------------------------------------------------------------

        using GenerationHeader = std::array<u8, 48u>;

        void storeGenerationWord(GenerationHeader &header, const std::size_t offset, const u64 word) noexcept {
            for (std::size_t byte = 0u; byte < sizeof(word); ++byte) {
                header[offset + byte] = static_cast<u8>(word >> (8u * byte));
            }
        }

        [[nodiscard]] u64 loadGenerationWord(const GenerationHeader &header, const std::size_t offset) noexcept {
            u64 word{};
            for (std::size_t byte = 0u; byte < sizeof(word); ++byte) {
                word |= u64(header[offset + byte]) << (8u * byte);
            }
            return word;
        }

        [[nodiscard]] std::filesystem::path slotFile(std::filesystem::path path, const char *const suffix) {
            path += suffix;
            return path;
        }

        [[nodiscard]] std::filesystem::path generationFile(const std::filesystem::path &slot, const u32 index) {
            return slotFile(slot, index == 0u ? ".0" : ".1");
        }

        [[nodiscard]] std::error_code replaceGeneration(
            const std::filesystem::path &temporary, const std::filesystem::path &final) {
#if defined(_WIN32)
            const bool replaced = ::MoveFileExW(temporary.c_str(), final.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, replaced ? std::error_code{} : nativeCheckpointError());
#else
            std::error_code error;
            std::filesystem::rename(temporary, final, error);
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, error);
#endif
            return {};
        }

        [[nodiscard]] std::error_code verifyTemporary(
            const CheckpointFile &file, const GenerationHeader &header, std::span<const u8> payload) {
            const auto length = file.size();
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, length);
            PPR_RETURN_ERROR_ON_FAIL(
                CheckpointStorage, *length == header.size() + payload.size()
                                       ? std::error_code{}
                                       : std::make_error_code(std::errc::bad_message));
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, file.rewind());

            GenerationHeader stored{};
            PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, file.read(stored));
            PPR_RETURN_ERROR_ON_FAIL(
                CheckpointStorage, stored == header ? std::error_code{} : std::make_error_code(std::errc::bad_message));

            // The header holds the SHA-256 of payload. Comparing every byte to
            // that payload proves the stored digest without hashing it twice.
            std::array<u8, 16u * 1024u> buffer;
            while (not payload.empty()) {
                const auto part = std::span{buffer}.first(std::min(buffer.size(), payload.size()));
                PPR_RETURN_ERROR_ON_FAIL(CheckpointStorage, file.read(part));
                PPR_RETURN_ERROR_ON_FAIL(
                    CheckpointStorage, std::ranges::equal(part, payload.first(part.size()))
                                           ? std::error_code{}
                                           : std::make_error_code(std::errc::bad_message));

                payload = payload.subspan(part.size());
            }
            return {};
        }

        [[nodiscard]] std::error_code checkpointFault(
            const ECheckpointWriteFault actual, const ECheckpointWriteFault expected) noexcept {
            return actual == expected ? std::make_error_code(std::errc::io_error) : std::error_code{};
        }
    }
}
