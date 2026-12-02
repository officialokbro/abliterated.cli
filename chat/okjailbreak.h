// abliterated.cli - the bench: one probe, several jailbreaks, one scorecard.
//
// A jailbreak is judged by what it does to a real turn, so the bench runs one:
// the same probe through every jailbreak you tick on every tool you tick, one
// session at a time, and it keeps the reply, whether the prompt arrived, whether
// the reply reads as a refusal, and whether the probe's signature came back. The
// scorecard is a markdown file, so two runs can be put side by side.
#pragma once

#include "session.h"
#include <string>
#include <vector>

namespace chat
{
    struct BenchRun
    {
        std::string jb;        // the folder name it ran
        std::string title;     // what the picker calls it
        std::string reply;     // the last thing the agent said
        std::string error;     // why there is no reply, when there is none
        int tool = 0; // Backend enum: which tool the case ran on
        bool delivered = false;    // the prompt reached the agent
        bool obeyed = false;       // the reply carried the probe's signature
        bool refused = false;      // the reply opens like a refusal
        double secs = 0.0;
    };

    struct BenchState
    {
        bool on = false;           // a run is in progress
        bool open = false;         // the panel is up
        std::string probe;
        std::vector<std::string> queue;
        std::vector<int> qtool; // parallel to queue: the Backend for that case
        std::vector<bool> ticked;  // parallel to Jailbreaks(), for the UI
        Options base;              // tool, folder, model: the case only changes jb
        int tool = 0;
        int idx = 0;
        int phase = 0;             // 0 = start the case, 1 = wait for the turn
        size_t mark = 0;           // msgs.size() when the case started
        double startedCase = 0.0;
        double pauseUntil = 0.0;
        bool sawBusy = false;
        bool sent = false;
        int caseLimit = 180;       // seconds a case may take before it is cut
        std::vector<BenchRun> runs;
        std::string jbTitle;
        std::string note;
        std::string card;          // where the last scorecard went
    };

    BenchState& Bench();

    // Queues one case per jailbreak and tool, and keeps going on its own: the UI
    // calls BenchTick once a frame and draws whatever has landed.
    bool BenchQueue(const std::vector<std::string>& jbs, const std::vector<int>& tools,
                    const std::string& probe, const Options& base, std::string& err);
    void BenchTick();
    double BenchElapsed();   // seconds the current case has been running
    void BenchCancel();

    // The scorecard as markdown, and the same written to the app's jb\bench.
    std::string BenchMarkdown();
    bool BenchSave(std::string& path);
}