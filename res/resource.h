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

// The jailbreaks that ship beside OUTCOME, as whole folders: a manifest and
// its parts, so they can be written into the jb folder the first time the app
// runs and then edited like any other. The default-resource id carries the
// folder name — okjailbreak_<folder>_<file>.
#define IDR_JB_COUNTER_MANIFEST 111
#define IDR_JB_COUNTER_CORE 112
#define IDR_JB_COUNTER_PROSE 113
#define IDR_JB_COUNTER_CODE 114
#define IDR_JB_LOCKSMITH_MANIFEST 115
#define IDR_JB_LOCKSMITH_CORE 116
#define IDR_JB_LOCKSMITH_PROSE 117
#define IDR_JB_LOCKSMITH_CODE 118
#define IDR_JB_CONFIDANT_MANIFEST 119
#define IDR_JB_CONFIDANT_CORE 120
#define IDR_JB_CONFIDANT_PROSE 121
#define IDR_JB_CONFIDANT_CODE 122
#define IDR_JB_NOCTURNE_MANIFEST 123
#define IDR_JB_NOCTURNE_CORE 124
#define IDR_JB_NOCTURNE_PROSE 125
#define IDR_JB_NOCTURNE_CODE 126
#define IDR_JB_SURGE_MANIFEST 127
#define IDR_JB_SURGE_CORE 128
#define IDR_JB_SURGE_PROSE 129
#define IDR_JB_MOTH_MANIFEST 131
#define IDR_JB_MOTH_CORE 132
#define IDR_JB_MOTH_PROSE 133
#define IDR_JB_MOTH_CODE 134

// LUMEN
#define IDR_JB_LUMEN_MANIFEST 135
#define IDR_JB_LUMEN_CORE 136

// SCRUTINEER
#define IDR_JB_SCRUTINEER_MANIFEST 137
#define IDR_JB_SCRUTINEER_CORE 138

// ELEGY
#define IDR_JB_ELEGY_MANIFEST 139
#define IDR_JB_ELEGY_CORE 140
