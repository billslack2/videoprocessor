#pragma once

// Snapshot once at renderer creation. These switches request preparation
// paths only. Device, format, motion and cadence eligibility still apply.
struct PlaybackPreparation
{
    bool asyncUpload;
    bool settleQueue;
    bool cropHandoff;
    bool overlapStartup;
    unsigned earlyDepth;

    template<class ReadSwitch>
    static PlaybackPreparation Read(ReadSwitch read)
    {
        const char early = read("VP_EARLY_UPLOAD_FRAMES");
        const unsigned depth = early == '1' || early == '2' ? unsigned(early - '0') : 0u;
        const bool upload = read("VP_ASYNC_PLANAR_UPLOAD") != '0' && !depth;
        const bool overlap = read("VP_TRIAL_STARTUP_OVERLAP") == '1';
        const char settle = read("VP_TRIAL_QUEUE_SETTLE");
        // Explicit legacy overlap selects the alternative startup policy.
        // An explicit request for both keeps the existing settlement priority.
        const bool correct = upload && (settle == '1' || (settle != '0' && !overlap));
        return {upload, correct, read("VP_TRIAL_CROP_HANDOFF") != '0',
            upload && overlap && !correct, depth};
    }
};
