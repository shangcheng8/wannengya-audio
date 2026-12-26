#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct AudioProcessInfo
{
    uint32_t objectID = 0;
    int32_t pid = -1;
    std::string bundleID;
    std::string name;
    bool audioRunning = false;
    bool operator==(const AudioProcessInfo&) const = default;
};

// Core Audio process objects that can be tapped right now. Background helpers
// are only listed while they are actually doing IO.
std::vector<AudioProcessInfo> listAudioProcesses();

// Current Core Audio process object for a pid. Object IDs are not stable across
// audio sessions, so always resolve before creating a tap.
uint32_t processObjectForPID(int32_t pid);
uint32_t verifiedProcessObject(int32_t pid, const std::string& bundleID, uint32_t selectedObject);

// Number of stereo pairs on the process's output devices. macOS attenuates a
// stereo-mixdown tap by exactly this factor; the reciprocal compensates for it.
uint32_t stereoPairsForProcess(uint32_t objectID);
