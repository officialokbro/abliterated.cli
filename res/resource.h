#pragma once

// IDI_APP is ID 1 so Explorer picks it as the shell icon for the exe
// (the shell uses the lowest-numbered RT_GROUP_ICON resource).
#define IDI_APP   1

// The jailbreak, split into the layers session.cpp concatenates in this order.
// Bump the version marker on a part's first line to make extraction replace an
// edited copy on disk.
#define IDR_JB_CORE  101
#define IDR_JB_PROSE 102
#define IDR_JB_CODE  103
