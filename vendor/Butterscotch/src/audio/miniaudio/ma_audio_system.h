#ifndef _BS_MA_AUDIO_SYSTEM_H_
#define _BS_MA_AUDIO_SYSTEM_H_

#include "common.h"
#include "audio_system.h"

#include "miniaudio.h"

#define MAX_SOUND_INSTANCES 128
#define SOUND_INSTANCE_ID_BASE 100000
#define MAX_AUDIO_STREAMS 32
// This is the index space that the native runner uses
#define AUDIO_STREAM_INDEX_BASE 300000
#define MAX_LISTENERS 4

typedef struct {
    bool active;
    int32_t soundIndex; // SOND resource that spawned this
    int32_t instanceId; // unique ID returned to GML
    ma_sound maSound; // miniaudio sound object
    ma_decoder decoder; // decoder for memory-based audio
    bool ownsDecoder; // true if decoder needs uninit
    float targetGain;
    float currentGain;
    float fadeTimeRemaining;
    float fadeTotalTime;
    float startGain;
    float loopStart;
    float loopEnd;
    int32_t priority;
} SoundInstance;

typedef struct {
    float start;
    float end;
} MaSoundLoopPoints;

typedef struct {
    bool active;
    char* filePath; // resolved file path (owned, freed on destroy)
    float initialGain;
    float initialPitch;
    float lengthSeconds;
} AudioStreamEntry;

typedef struct {
    AudioSystem base;
    ma_engine engine;
    ma_device device;
    bool deviceInitialized;
    bool engineInitialized;
#ifdef BUTTERSCOTCH_UWP
    ma_context context;
    ma_log diagnosticLog;
    bool contextInitialized;
    bool diagnosticLogInitialized;
#endif
    SoundInstance instances[MAX_SOUND_INSTANCES];
    int32_t nextInstanceCounter;
    FileSystem* fileSystem;
    AudioStreamEntry streams[MAX_AUDIO_STREAMS];
    MaSoundLoopPoints* soundLoopPoints;
    uint32_t soundLoopPointCount;
    ma_sound_group listenerGroups[MAX_LISTENERS];
    float listenerGains[MAX_LISTENERS];
} MaAudioSystem;

MaAudioSystem* MaAudioSystem_create(DataWin* dataWin);

#endif /* _BS_MA_AUDIO_SYSTEM_H_ */
