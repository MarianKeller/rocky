// Optional, bounded FIFO timing for the Radxa panel benchmark.
#pragma once

#include "supervisor/SceneEvidence.h"
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <new>
#include <time.h>

namespace rocky_panel
{
    //! Timestamps follow a Vulkan image until the FIFO worker submits its scanout buffer.
    struct RenderTimes
    {
        uint64_t queued = 0, signal = 0, ready = 0;
        SceneEvidence evidence{};

        //! Match DRM and sync_file timestamps on the Linux target.
        static uint64_t now()
        {
            using namespace std::chrono;
            return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
        }

        //! Sample only on request, leaving uninstrumented FIFO timing unchanged.
        static bool enabled()
        {
            static const bool active = std::getenv("ROCKY_KMS_CSV") && std::getenv("ROCKY_PANEL_FD");
            return active;
        }
    };

    //! Optional XRGB classification after a visible latch. Zero status means no read was attempted.
    struct TerrainAudit
    {
        int status = 0;
        unsigned direct = 0, inherited = 0, unknown = 0;
        unsigned minX = 1200, minY = 960, maxX = 0, maxY = 0;
    };

    //! Single FIFO worker. Stage samples in RAM and write only after the presentation thread stops.
    class PanelTrace
    {
        struct Sample
        {
            RenderTimes render;
            uint64_t prepared = 0, submit = 0, returned = 0, vblank = 0, read = 0;
            unsigned slot = 0, sequence = 0;
            uint64_t cpu = 0;
            uint64_t serial = 0;
            bool hidden = false;
            TerrainAudit terrain{};
        };
        // Fits the complete 22-site, 20 s per leg replay at 60 Hz with headroom.
        static constexpr unsigned limit = 131072;
        std::unique_ptr<Sample[]> rows;
        std::FILE* output = nullptr;
        unsigned count = 0;
        bool supervisedOutput = false;

    public:
        //! Refuse to overwrite an existing trace. Keep a failed trace distinguishable from a clean run.
        bool start(bool viaSupervisor = false)
        {
            if (!RenderTimes::enabled()) return true;
            supervisedOutput = viaSupervisor;
            if (const auto* path = std::getenv("ROCKY_KMS_CSV"))
            {
                rows.reset(new (std::nothrow) Sample[limit]);
                if (rows) output = std::fopen(path, "wx");
            }
            if (!output) std::fprintf(stderr, "Cannot start exclusive KMS timing capture\n");
            return output != nullptr;
        }

        //! Record the ioctl interval after any wait for a preceding flip.
        void submit(const RenderTimes& render, unsigned slot, uint64_t prepared)
        {
            if (output && count < limit) rows[count] = {render, prepared, RenderTimes::now(), 0, 0, 0, slot, 0};
        }

        //! Mark kernel acceptance without assuming the new image is visible yet.
        void accepted()
        {
            if (output && count < limit) rows[count].returned = RenderTimes::now();
        }

        //! Keep the event timestamp separate from the time the FIFO worker reads it.
        void complete(unsigned sequence, unsigned seconds, unsigned micros)
        {
            if (!output || count == limit) return;
            auto& row = rows[count++];
            row.read = RenderTimes::now();
            // Count all renderer threads, including tile paging, while keeping the untraced path untouched.
            timespec cpu{};
            if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu) == 0)
                row.cpu = uint64_t(cpu.tv_sec) * 1000000 + cpu.tv_nsec / 1000;
            row.vblank = uint64_t(seconds) * 1000000 + micros;
            row.sequence = sequence;
            if (count == limit) std::fprintf(stderr, "KMS trace capacity reached\n");
        }

        //! Record the exact supervisor receipt, including frames retired behind the scene mask.
        void supervised(const RenderTimes& render, unsigned slot, uint64_t sent, uint64_t serial,
            uint64_t latch, unsigned sequence, bool hidden)
        {
            if (!output || count == limit) return;
            auto& row = rows[count++];
            row.read = RenderTimes::now();
            row.render = render;
            row.slot = slot;
            row.submit = sent;
            row.serial = serial;
            row.vblank = latch;
            row.sequence = sequence;
            row.hidden = hidden;
            if (count == limit) std::fprintf(stderr, "Supervised trace capacity reached\n");
        }

        //! Attach a synchronized scene read to the just-recorded receipt.
        void audit(const TerrainAudit& result)
        {
            if (output && count && count < limit) rows[count - 1].terrain = result;
        }

        //! Flush completed flips only. An initial modeset has no page-flip event.
        ~PanelTrace()
        {
            if (!output) return;
            if (supervisedOutput)
                std::fprintf(output, "serial,slot,queued_us,signal_us,ready_us,sent_us,vblank_us,read_us,sequence,hidden,"
                    "record,sample_us,pose,views,complete,chart_pose,audit,direct_px,inherited_px,unknown_px,"
                    "unknown_x0,unknown_y0,unknown_x1,unknown_y1\n");
            else
                std::fprintf(output, "sequence,slot,queued_us,signal_us,ready_us,prepared_us,"
                "submit_us,return_us,vblank_us,read_us,cpu_us\n");
            for (unsigned i = 0; i < count; ++i)
            {
                const auto& row = rows[i];
                if (supervisedOutput)
                {
                    std::fprintf(output, "%" PRIu64 ",%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
                        ",%" PRIu64 ",%" PRIu64 ",%u,%d,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%u,%u,%" PRIu64,
                        row.serial, row.slot, row.render.queued, row.render.signal, row.render.ready,
                        row.submit, row.vblank, row.read, row.sequence, int(row.hidden),
                        row.render.evidence.record, row.render.evidence.sampleUs, row.render.evidence.pose,
                        row.render.evidence.views, row.render.evidence.complete, row.render.evidence.chartPose);
                    const auto& a = row.terrain;
                    std::fprintf(output, ",%d,%u,%u,%u,%u,%u,%u,%u\n", a.status, a.direct, a.inherited, a.unknown,
                        a.minX, a.minY, a.maxX, a.maxY);
                    continue;
                }
                std::fprintf(output, "%u,%u,%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64
                    ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 ",%" PRIu64 "\n",
                    row.sequence, row.slot, row.render.queued, row.render.signal, row.render.ready,
                    row.prepared, row.submit, row.returned, row.vblank, row.read, row.cpu);
            }
            const bool failed = std::ferror(output);
            if (std::fclose(output) || failed) std::fprintf(stderr, "KMS trace write failed\n");
        }
    };
}
