// Supervisor-only state for a single scene session. Never carry producer watermarks across restarts.
#pragma once

#include "SceneEvidence.h"

namespace rocky_panel
{
    struct SceneProgress
    {
        static constexpr uint64_t maxAgeUs = 100'000;
        static constexpr uint64_t admissionUs = 80'000;
        static constexpr uint64_t motionUs = 60'000;
        SceneEvidence received{}, confirmed{};
        uint64_t changedUs = 0, chartChangedUs = 0;
        uint64_t sceneLatch = 0, chartLatch = 0;

        //! A stream of duplicate poses cannot renew the motion deadline by advancing its own timestamps.
        uint64_t motionDeadline() const
        {
            const auto older = (confirmed.views & chartView) && chartLatch < sceneLatch ? chartLatch : sceneLatch;
            return older + motionUs;
        }

        //! Even a pending atomic flip cannot defer the 100 ms detection budget from the last real motion.
        uint64_t pendingDeadline(const SceneEvidence& frame, bool alreadyMasked) const
        {
            const auto deadline = frame.sampleUs + maxAgeUs;
            if (alreadyMasked || !confirmed.record) return deadline;
            const auto motion = motionDeadline() - motionUs + maxAgeUs;
            return motion < deadline ? motion : deadline;
        }

        //! Advance each camera clock only from its independent flip observation or an intentional hold.
        void confirm(const SceneEvidence& frame, uint64_t latch)
        {
            if (frame.pose != confirmed.pose || (frame.views & stationary)) sceneLatch = latch;
            if (frame.chartPose != confirmed.chartPose || (frame.views & stationary)) chartLatch = latch;
            confirmed = frame;
        }

        //! Consume the next submitted record once. An unchanged camera is legitimate during an explicit hold.
        const char* inspect(const SceneEvidence& frame, uint64_t sent, uint64_t now)
        {
            if (!frame.pose || !frame.sampleUs || frame.sampleUs > sent || frame.record <= received.record ||
                frame.sampleUs <= received.sampleUs || !(frame.views & syntheticView) ||
                (frame.views & ~(sceneViews | stationary)) || (frame.complete & ~(frame.views & sceneViews)) ||
                bool(frame.views & chartView) != bool(frame.chartPose) ||
                (received.record && ((frame.views ^ received.views) & sceneViews)))
                return "bad_content";

            if (frame.pose != received.pose || (frame.views & stationary)) changedUs = frame.sampleUs;
            if (frame.chartPose != received.chartPose || (frame.views & stationary)) chartChangedUs = frame.sampleUs;
            received = frame;
            if (now < frame.sampleUs || now - frame.sampleUs >= admissionUs) return "aged_content";
            if (!(frame.views & stationary))
            {
                if (frame.sampleUs - changedUs >= motionUs ||
                    (frame.pose == confirmed.pose && now >= sceneLatch + motionUs))
                    return "frozen_pose";
                if ((frame.views & chartView) && (frame.sampleUs - chartChangedUs >= motionUs ||
                    (frame.chartPose == confirmed.chartPose && now >= chartLatch + motionUs)))
                    return "frozen_chart";
            }
            return nullptr;
        }

        //! Require all requested pagers to be settled before a hidden frame can count toward requalification.
        static bool settled(const SceneEvidence& frame)
        {
            return frame.complete == (frame.views & sceneViews);
        }
    };
}
