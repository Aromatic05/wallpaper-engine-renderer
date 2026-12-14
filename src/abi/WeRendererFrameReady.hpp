#pragma once

#include <cerrno>
#include <cstdint>
#if defined(_WIN32)
#include <atomic>
#elif defined(__linux__)
#include <sys/eventfd.h>
#include <unistd.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace wallpaper
{
class RendererFrameReadySignal {
public:
#if defined(_WIN32)
    RendererFrameReadySignal() = default;
    ~RendererFrameReadySignal() = default;
    RendererFrameReadySignal(const RendererFrameReadySignal&) = delete;
    RendererFrameReadySignal& operator=(const RendererFrameReadySignal&) = delete;

    bool valid() const noexcept { return true; }
    int  descriptor() const noexcept { return -1; }
    void notify() const noexcept { m_ready.store(true, std::memory_order_release); }
    void consume() const noexcept { m_ready.store(false, std::memory_order_release); }

private:
    mutable std::atomic<bool> m_ready { false };
#elif defined(__linux__)
    RendererFrameReadySignal()
        : m_descriptor(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {}

    ~RendererFrameReadySignal() {
        if (m_descriptor >= 0) ::close(m_descriptor);
    }

    RendererFrameReadySignal(const RendererFrameReadySignal&) = delete;
    RendererFrameReadySignal& operator=(const RendererFrameReadySignal&) = delete;

    bool valid() const noexcept { return m_descriptor >= 0; }
    int descriptor() const noexcept { return m_descriptor; }

    void notify() const noexcept {
        if (m_descriptor < 0) return;
        const std::uint64_t increment = 1;
        while (::write(m_descriptor, &increment, sizeof(increment)) < 0) {
            if (errno == EINTR) continue;
            break;
        }
    }

    void consume() const noexcept {
        if (m_descriptor < 0) return;
        std::uint64_t count = 0;
        while (true) {
            const ssize_t result = ::read(m_descriptor, &count, sizeof(count));
            if (result == static_cast<ssize_t>(sizeof(count))) continue;
            if (result < 0 && errno == EINTR) continue;
            break;
        }
    }

private:
    int m_descriptor { -1 };
#else
    RendererFrameReadySignal() {
        int fds[2] { -1, -1 };
        if (::pipe(fds) == 0) {
            for (int fd : fds) {
                ::fcntl(fd, F_SETFD, FD_CLOEXEC);
                const int flags = ::fcntl(fd, F_GETFL, 0);
                if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            }
            m_read_fd  = fds[0];
            m_write_fd = fds[1];
        }
    }

    ~RendererFrameReadySignal() {
        if (m_read_fd >= 0) ::close(m_read_fd);
        if (m_write_fd >= 0) ::close(m_write_fd);
    }

    RendererFrameReadySignal(const RendererFrameReadySignal&) = delete;
    RendererFrameReadySignal& operator=(const RendererFrameReadySignal&) = delete;

    bool valid() const noexcept { return m_read_fd >= 0 && m_write_fd >= 0; }
    int descriptor() const noexcept { return m_read_fd; }

    void notify() const noexcept {
        if (m_write_fd < 0) return;
        const std::uint8_t byte = 1;
        while (::write(m_write_fd, &byte, 1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
    }

    void consume() const noexcept {
        if (m_read_fd < 0) return;
        std::uint8_t buf[64];
        while (true) {
            const ssize_t result = ::read(m_read_fd, buf, sizeof(buf));
            if (result > 0) continue;
            if (result < 0 && errno == EINTR) continue;
            break;
        }
    }

private:
    int m_read_fd { -1 };
    int m_write_fd { -1 };
#endif
};
} // namespace wallpaper
