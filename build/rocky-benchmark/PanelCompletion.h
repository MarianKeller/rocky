// Shared Linux presentation fence checks for the pinned WSI layer.
#pragma once

#include <PanelScanout.h>
#include <chrono>
#include <cerrno>
#include <linux/sync_file.h>
#include <poll.h>
#include <sys/ioctl.h>

namespace rocky_panel
{
    //! Wait for the render payload and validate the kernel fence status before a scanout can own this image.
    template<class Image>
    VkResult waitForRender(Image* data, uint64_t timeout, wsi::fence_sync* fallback = nullptr)
    {
        // An already-signalled SYNC_FD exports as -1. The empty optional means
        // export is unavailable, so only that case needs the Vulkan fence wait.
        using namespace std::chrono;
        const auto budget = timeout == UINT64_MAX ? duration_cast<nanoseconds>(seconds(5)) : nanoseconds(timeout);
        VkResult result = VK_SUCCESS;
        if (!data->present_sync_fd)
        {
            result = (fallback ? fallback : &data->present_fence)->wait_payload(budget.count());
        }
        else if (data->present_sync_fd->is_valid())
        {
            const auto deadline = steady_clock::now() + budget;
            pollfd fence{ data->present_sync_fd->get(), POLLIN, 0 };
            int status;
            do
            {
                const auto remaining = std::max(nanoseconds::zero(), duration_cast<nanoseconds>(deadline - steady_clock::now()));
                const auto whole_seconds = duration_cast<seconds>(remaining);
                const timespec interval{ whole_seconds.count(), (remaining - whole_seconds).count() };
                status = ppoll(&fence, 1, &interval, nullptr);
            } while (status < 0 && errno == EINTR);

            if (status == 0)
                result = VK_TIMEOUT;
            else if (status < 0 || (fence.revents & (POLLERR | POLLHUP | POLLNVAL)) || !(fence.revents & POLLIN))
                result = VK_ERROR_DEVICE_LOST;
            if (result == VK_SUCCESS)
            {
                // Linux marks both successful and failed sync files readable.
                sync_file_info info{};
                sync_fence_info fence_info{};
                if (rocky_panel::RenderTimes::enabled())
                {
                    info.num_fences = 1;
                    info.sync_fence_info = reinterpret_cast<uintptr_t>(&fence_info);
                }
                int query;
                do
                {
                    query = ioctl(fence.fd, SYNC_IOC_FILE_INFO, &info);
                } while (query < 0 && errno == EINTR);

                // A merged file can contain more than one fence. Fall back to the original status-only query.
                if (query < 0 && errno == EINVAL && rocky_panel::RenderTimes::enabled())
                {
                    info = {};
                    do
                        query = ioctl(fence.fd, SYNC_IOC_FILE_INFO, &info);
                    while (query < 0 && errno == EINTR);
                }
                if (query == 0 && info.status > 0)
                {
                    data->panel_times.signal = fence_info.timestamp_ns / 1000;
                    data->present_sync_fd.reset();
                }
                else
                    result = VK_ERROR_DEVICE_LOST;
            }
        }

        if (rocky_panel::RenderTimes::enabled())
            data->panel_times.ready = rocky_panel::RenderTimes::now();
        return result;
    }
}
