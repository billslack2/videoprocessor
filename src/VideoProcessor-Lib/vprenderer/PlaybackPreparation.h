#pragma once

// Snapshot once at renderer creation. These switches request preparation
// paths only. Device, format, motion and cadence eligibility still apply.
struct PlaybackPreparation
{
    bool asyncUpload;
    bool settleQueue;
    bool cropHandoff;

    template<class ReadSwitch>
    static PlaybackPreparation Read(ReadSwitch read)
    {
        const bool upload = read("VP_ASYNC_PLANAR_UPLOAD") != '0';
        return {upload, upload && read("VP_TRIAL_QUEUE_SETTLE") != '0',
            read("VP_TRIAL_CROP_HANDOFF") != '0'};
    }
};
