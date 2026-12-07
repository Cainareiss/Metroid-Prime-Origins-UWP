// On Windows, include windows.h first so its headers are processed before stb_vorbis
// defines single-letter macros (L, C, R) that conflict with winnt.h struct field names.
#ifdef _WIN32
#include <windows.h>
#endif

// Include stb_vorbis BEFORE miniaudio so that STB_VORBIS_INCLUDE_STB_VORBIS_H is defined,
// which enables miniaudio's built-in OGG Vorbis decoding support.
#include "stb_vorbis.c"

#if defined(BUTTERSCOTCH_UWP) && !defined(MA_FORCE_UWP)
// Some VS Store toolchains define WINAPI_FAMILY as the alias
// WINAPI_FAMILY_APP, which miniaudio cannot reliably classify before its
// platform headers expand the alias. Force its documented UWP WASAPI path.
#define MA_FORCE_UWP
#endif
#define MA_NO_FLAC
#define MA_NO_MP3
#define MINIAUDIO_IMPLEMENTATION
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#include "miniaudio.h"
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

// You may be wondering wtf is this:
// The web version tries to load audio from onaudioprocess, that onaudioprocess tries reading files from OSPF
// Because the onaudioprocess is not JSPI-aware, the entire game CRASHES AND BURNS
// So instead of doing that, we just load everything up front
#ifdef __EMSCRIPTEN__
#define BS_SOUND_FLAG_STREAM 0
#define BS_SOUND_FLAG_ASYNC  0
#else
#define BS_SOUND_FLAG_STREAM MA_SOUND_FLAG_STREAM
#define BS_SOUND_FLAG_ASYNC  MA_SOUND_FLAG_ASYNC
#endif

#include "ma_audio_system.h"
#include "fmod/fmod.h"
#include "data_win.h"
#include "utils.h"

#include "stdio_compat.h"
#include <stdlib.h>
#include <math.h>
#include "string_compat.h"
#include "stb_ds.h"

#ifdef BUTTERSCOTCH_UWP
static volatile LONG uwpAudioCallbackCount;
static volatile LONG uwpAudioPeakMilli;
static unsigned uwpAudioProbeFrames;

// Keep the engine's normal mixer callback, but measure what actually reaches
// the device callback. This distinguishes silent game assets from an inactive
// WASAPI device or a muted Windows app session.
static void uwpAudioDataCallback(ma_device* device, void* output, const void* input, ma_uint32 frameCount) {
    (void)input;
    ma_engine_data_callback_internal(device, output, input, frameCount);
    InterlockedIncrement(&uwpAudioCallbackCount);

    if (output == NULL) return;
    ma_uint32 channels = device->playback.channels;
    const float* samples = (const float*)output;
    float peak = 0.0f;
    for (ma_uint32 i = 0; i < frameCount * channels; ++i) {
        float value = fabsf(samples[i]);
        if (isfinite(value) && value > peak) peak = value;
    }
    if (peak > 32.0f) peak = 32.0f;
    LONG peakMilli = (LONG)(peak * 1000.0f);
    LONG previous = InterlockedCompareExchange(&uwpAudioPeakMilli, 0, 0);
    while (peakMilli > previous) {
        LONG observed = InterlockedCompareExchange(&uwpAudioPeakMilli, peakMilli, previous);
        if (observed == previous) break;
        previous = observed;
    }
}

static void maUwpLogCallback(void* userData, ma_uint32 level, const char* message) {
    (void)userData;
    if (level <= MA_LOG_LEVEL_WARNING) {
        logWarn("Audio: miniaudio: %s", message != NULL ? message : "(empty message)\n");
    }
}
#endif

// ===[ Helpers ]===

static SoundInstance* findFreeSlot(MaAudioSystem* ma) {
    // First pass: find an inactive slot
    repeat(MAX_SOUND_INSTANCES, i) {
        if (!ma->instances[i].active) {
            return &ma->instances[i];
        }
    }

    // Second pass: evict the lowest-priority ended sound
    SoundInstance* best = nullptr;
    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (ma_sound_at_end(&inst->maSound)) {
            if (best == nullptr || best->priority > inst->priority) {
                best = inst;
            }
        }
    }

    if (best != nullptr) {
        ma_sound_uninit(&best->maSound);
        if (best->ownsDecoder) {
            ma_decoder_uninit(&best->decoder);
        }
        best->active = false;
    }

    return best;
}

static bool isValidSoundInstanceId(int32_t instanceId) {
    return AUDIO_STREAM_INDEX_BASE > instanceId && instanceId >= SOUND_INSTANCE_ID_BASE;
}

static SoundInstance* findInstanceById(MaAudioSystem* ma, int32_t instanceId) {
    for (int32_t i = 0; i < MAX_SOUND_INSTANCES; i++) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active && inst->instanceId == instanceId)
            return inst;
    }
    return nullptr;
}

static bool maApplyLoopPoints(SoundInstance* inst, float startSeconds, float endSeconds);

// Helper: resolve external audio file path from Sound entry
static char* resolveExternalPath(MaAudioSystem* ma, Sound* sound) {
    const char* file = sound->file;
    if (file == nullptr || file[0] == '\0') return nullptr;

    // If the filename has no extension, append ".ogg"
    bool hasExtension = (strchr(file, '.') != nullptr);

    char filename[512];
    if (hasExtension) {
        snprintf(filename, sizeof(filename), "%s", file);
    } else {
        snprintf(filename, sizeof(filename), "%s.ogg", file);
    }

    return ma->fileSystem->vtable->resolvePath(ma->fileSystem, filename);
}

// ===[ Vtable Implementations ]===

static void maInit(AudioSystem* audio, DataWin* dataWin, FileSystem* fileSystem) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;
    arrput(ma->base.audioGroups, dataWin);
    ma->fileSystem = fileSystem;

#ifdef BUTTERSCOTCH_UWP
    ma_result logResult = ma_log_init(NULL, &ma->diagnosticLog);
    if (logResult != MA_SUCCESS) {
        logError("Audio: Failed to initialize miniaudio diagnostics (error %d)\n", logResult);
        return;
    }
    ma->diagnosticLogInitialized = true;
    ma_log_register_callback(&ma->diagnosticLog,
                             ma_log_callback_init(maUwpLogCallback, NULL));

    ma_context_config contextConfig = ma_context_config_init();
    contextConfig.pLog = &ma->diagnosticLog;
    ma_result contextResult = ma_context_init(NULL, 0, &contextConfig, &ma->context);
    if (contextResult != MA_SUCCESS) {
        logError("Audio: Failed to initialize miniaudio context (error %d)\n", contextResult);
        return;
    }
    ma->contextInitialized = true;
#endif

    ma_device_config deviceConfig = ma_device_config_init(ma_device_type_playback);
    deviceConfig.playback.format   = ma_format_f32;
    deviceConfig.playback.channels = 2;
    deviceConfig.periods           = 3;
    deviceConfig.periodSizeInMilliseconds = 10;
    deviceConfig.dataCallback =
#ifdef BUTTERSCOTCH_UWP
        uwpAudioDataCallback;
#else
        ma_engine_data_callback_internal;
#endif
    deviceConfig.pUserData    = &ma->engine;
#ifdef BUTTERSCOTCH_UWP
    ma_result deviceResult = ma_device_init(&ma->context, &deviceConfig, &ma->device);
#else
    ma_result deviceResult = ma_device_init(NULL, &deviceConfig, &ma->device);
#endif
    if (deviceResult != MA_SUCCESS) {
        logError("Audio: Failed to initialize playback device (error %d)\n", deviceResult);
        return;
    }
    ma->deviceInitialized = true;
    ma_engine_config config = ma_engine_config_init();
    config.pDevice = &ma->device;
    
    ma_result result = ma_engine_init(&config, &ma->engine);
    if (result != MA_SUCCESS) {
        logError("Audio: Failed to initialize miniaudio engine (error %d)\n", result);
        ma_device_uninit(&ma->device);
        ma->deviceInitialized = false;
        return;
    }
    ma->engineInitialized = true;

    memset(ma->instances, 0, sizeof(ma->instances));
    ma->nextInstanceCounter = 0;

    repeat(MAX_LISTENERS, i) {
        ma_sound_group_init(&ma->engine, 0, NULL, &ma->listenerGroups[i]);
        ma_sound_group_set_spatialization_enabled(&ma->listenerGroups[i], MA_FALSE);
        ma_sound_group_set_volume(&ma->listenerGroups[i], 1.0f);
        ma->listenerGains[i] = 1.0f;
    }

#ifdef BUTTERSCOTCH_UWP
    logInfo("Audio: miniaudio engine initialized (%u Hz, %u channels), state=%d backend=%s device='%s'\n",
            (unsigned)ma_engine_get_sample_rate(&ma->engine),
            (unsigned)ma_engine_get_channels(&ma->engine),
            (int)ma_device_get_state(&ma->device),
            ma->device.pContext != NULL ? ma_get_backend_name(ma->device.pContext->backend) : "unknown",
            ma->device.playback.name);
#else
    logInfo("Audio: miniaudio engine initialized\n");
#endif
}

static void maDestroy(AudioSystem* audio) {
    Fmod_audioDestroy(audio);
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    free(audio->groupGains);

    if (ma->engineInitialized) {
        repeat(MAX_LISTENERS, i) {
            ma_sound_group_uninit(&ma->listenerGroups[i]);
        }
    }

    // Uninit all active sound instances
    if (ma->engineInitialized) {
        repeat(MAX_SOUND_INSTANCES, i) {
            if (ma->instances[i].active) {
                ma_sound_uninit(&ma->instances[i].maSound);
                if (ma->instances[i].ownsDecoder) {
                    ma_decoder_uninit(&ma->instances[i].decoder);
                }
                ma->instances[i].active = false;
            }
        }
    }

    // Free stream entries
    repeat(MAX_AUDIO_STREAMS, i) {
        if (ma->streams[i].active) {
            free(ma->streams[i].filePath);
        }
    }

    // Free loaded audio groups. The main data.win is owned by the caller, so skip index 0.
    if (arrlen(ma->base.audioGroups) > 1) {
        for (int32_t i = 1; i < (int32_t) arrlen(ma->base.audioGroups); i++) {
            DataWin_free(ma->base.audioGroups[i]);
        }
    }
    arrfree(ma->base.audioGroups);
    free(ma->soundLoopPoints);

    if (ma->deviceInitialized) ma_device_uninit(&ma->device);
    if (ma->engineInitialized) ma_engine_uninit(&ma->engine);
#ifdef BUTTERSCOTCH_UWP
    if (ma->contextInitialized) ma_context_uninit(&ma->context);
    if (ma->diagnosticLogInitialized) ma_log_uninit(&ma->diagnosticLog);
#endif
    free(ma);
}

static void maUpdate(AudioSystem* audio, float deltaTime) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;
    if (!ma->engineInitialized) return;
#ifdef BUTTERSCOTCH_UWP
    if (uwpAudioProbeFrames < 600 && ++uwpAudioProbeFrames % 120 == 0) {
        LONG callbacks = InterlockedExchange(&uwpAudioCallbackCount, 0);
        LONG peakMilli = InterlockedExchange(&uwpAudioPeakMilli, 0);
        logInfo("Audio: UWP output probe state=%d callbacks/2s=%ld peak=%.3f\n",
                (int)ma_device_get_state(&ma->device), callbacks, (double)peakMilli / 1000.0);
    }
#endif
    bool groupChanged = AudioSystem_updateGroupGains(audio, deltaTime);

    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (!inst->active) continue;

        // Handle gain fading (for cases where we do manual fading)
        bool soundFading = inst->fadeTimeRemaining > 0.0f;
        if (soundFading) {
            inst->fadeTimeRemaining -= deltaTime;
            if (0.0f >= inst->fadeTimeRemaining) {
                inst->fadeTimeRemaining = 0.0f;
                inst->currentGain = inst->targetGain;
            } else {
                float t = 1.0f - (inst->fadeTimeRemaining / inst->fadeTotalTime);
                inst->currentGain = inst->startGain + (inst->targetGain - inst->startGain) * t;
            }
        }
        if (soundFading || groupChanged)
            ma_sound_set_volume(&inst->maSound, inst->currentGain * AudioSystem_soundGroupGain(audio, inst->soundIndex));

        // Clean up ended non-looping sounds (ma_sound_at_end avoids reaping still-loading async sounds)
        if (ma_sound_at_end(&inst->maSound) && !ma_sound_is_looping(&inst->maSound)) {
            ma_sound_uninit(&inst->maSound);
            if (inst->ownsDecoder) {
                ma_decoder_uninit(&inst->decoder);
            }
            inst->active = false;
        }
    }
}

static int32_t maPlaySound(AudioSystem* audio, int32_t soundIndex, int32_t priority, bool loop) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;
    if (!ma->engineInitialized) return -1;

    // Check if this is a stream index (created by audio_create_stream)
    bool isStream = (soundIndex >= AUDIO_STREAM_INDEX_BASE);
    Sound* sound = nullptr;
    char* streamPath = nullptr;
    float streamPitch = 1.0f;
    float streamGain = 1.0f;

    if (isStream) {
        int32_t streamSlot = soundIndex - AUDIO_STREAM_INDEX_BASE;
        if (0 > streamSlot || streamSlot >= MAX_AUDIO_STREAMS || !ma->streams[streamSlot].active) {
            logWarn("Audio: Invalid stream index %d\n", soundIndex);
            return -1;
        }
        AudioStreamEntry* stream = &ma->streams[streamSlot];
        streamPath = stream->filePath;
        streamPitch = stream->initialPitch;
        streamGain = stream->initialGain;
    } else {
        DataWin* dw = ma->base.audioGroups[0]; // Audio Group 0 should always be data.win
        if (0 > soundIndex || (uint32_t) soundIndex >= dw->sond.count) {
            logWarn("Audio: Invalid sound index %d\n", soundIndex);
            return -1;
        }
        sound = &dw->sond.sounds[soundIndex];
    }

    SoundInstance* slot = findFreeSlot(ma);
    if (slot == nullptr) {
        logWarn("Audio: No free sound slots for sound %d\n", soundIndex);
        return -1;
    }

    ma_result result;

    if (isStream) {
        // Stream audio: load from file path stored in stream entry
        result = ma_sound_init_from_file(&ma->engine, streamPath, BS_SOUND_FLAG_STREAM, &ma->listenerGroups[0], nullptr, &slot->maSound);
        if (result != MA_SUCCESS) {
            logWarn("Audio: Failed to load stream file '%s' (error %d)\n", streamPath, result);
            return -1;
        }
        slot->ownsDecoder = false;
    } else {
        bool isRegular = (sound->flags & AUDIO_ENTRY_FLAG_REGULAR) == AUDIO_ENTRY_FLAG_REGULAR;
        bool isEmbedded = (sound->flags & AUDIO_ENTRY_FLAG_IS_EMBEDDED) != 0;
        bool isCompressed = (sound->flags & AUDIO_ENTRY_FLAG_IS_COMPRESSED) != 0;
        bool inAudo = !isRegular || isEmbedded || isCompressed;

        if (inAudo) {
            // Embedded audio: decode from AUDO chunk memory
            if (0 > sound->audioFile || (uint32_t) sound->audioFile >= ma->base.audioGroups[sound->audioGroup]->audo.count) {
                logWarn("Audio: Invalid audio file index %d for sound '%s'\n", sound->audioFile, sound->name);
                return -1;
            }

            DataWin* audioGroup = ma->base.audioGroups[sound->audioGroup];
            DataWin_loadAudoIfNeeded(audioGroup, (uint32_t)sound->audioFile);
            AudioEntry* entry = &audioGroup->audo.entries[sound->audioFile];

            ma_decoder_config decoderConfig = ma_decoder_config_init_default();
            result = ma_decoder_init_memory(entry->data, entry->dataSize, &decoderConfig, &slot->decoder);
            if (result != MA_SUCCESS) {
                logWarn("Audio: Failed to init decoder for '%s' (error %d)\n", sound->name, result);
                return -1;
            }
            slot->ownsDecoder = true;

            result = ma_sound_init_from_data_source(&ma->engine, &slot->decoder, 0, &ma->listenerGroups[0], &slot->maSound);
            if (result != MA_SUCCESS) {
                logWarn("Audio: Failed to init sound from decoder for '%s' (error %d)\n", sound->name, result);
                ma_decoder_uninit(&slot->decoder);
                return -1;
            }
        } else {
            // External audio: load from file
            char* path = resolveExternalPath(ma, sound);
            if (path == nullptr) {
                logWarn("Audio: Could not resolve path for sound '%s'\n", sound->name);
                return -1;
            }

            result = ma_sound_init_from_file(&ma->engine, path, BS_SOUND_FLAG_ASYNC, &ma->listenerGroups[0], nullptr, &slot->maSound);
            if (result != MA_SUCCESS) {
                logWarn("Audio: Failed to load file for '%s' at '%s' (error %d)\n", sound->name, path, result);
                free(path);
                return -1;
            }
            free(path);
            slot->ownsDecoder = false;
        }
    }

    // Apply properties
    ma_sound_set_spatialization_enabled(&slot->maSound, MA_FALSE);
    float volume = isStream ? streamGain : sound->volume;
    float pitch = isStream ? streamPitch : sound->pitch;
    ma_sound_set_volume(&slot->maSound, volume * AudioSystem_soundGroupGain(audio, soundIndex));
    if (pitch != 1.0f) {
        ma_sound_set_pitch(&slot->maSound, pitch);
    }
    ma_sound_set_looping(&slot->maSound, loop);

    // Set up instance tracking
    slot->active = true;
    slot->soundIndex = soundIndex;
    slot->instanceId = SOUND_INSTANCE_ID_BASE + ma->nextInstanceCounter++;
    slot->currentGain = volume;
    slot->targetGain = volume;
    slot->fadeTimeRemaining = 0.0f;
    slot->fadeTotalTime = 0.0f;
    slot->startGain = volume;
    slot->priority = priority;
    slot->loopStart = 0.0f;
    slot->loopEnd = 0.0f;
    if (!isStream && (uint32_t)soundIndex < ma->soundLoopPointCount) {
        slot->loopStart = ma->soundLoopPoints[soundIndex].start;
        slot->loopEnd = ma->soundLoopPoints[soundIndex].end;
    }
    maApplyLoopPoints(slot, slot->loopStart, slot->loopEnd);

    // Track unique IDs for disambiguation
    ma->nextInstanceCounter++;

    ma_result startResult = ma_sound_start(&slot->maSound);
#ifdef BUTTERSCOTCH_UWP
    if (startResult != MA_SUCCESS) {
        logWarn("Audio: Failed to start sound %d '%s' (error %d)\n",
                soundIndex, sound != nullptr ? sound->name : "<stream>", startResult);
    } else {
        static unsigned loggedPlays = 0;
        if (loggedPlays++ < 12) {
            logInfo("Audio: started %d '%s' gain=%.2f loop=%d\n",
                    soundIndex, sound != nullptr ? sound->name : "<stream>", volume, loop ? 1 : 0);
        }
    }
#endif

    return slot->instanceId;
}

static int32_t maPlayEncoded(AudioSystem* audio, const uint8_t* data, size_t bytes, bool loop) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;
    if (!ma->engineInitialized) return -1;
    if (!data || !bytes || !ma_engine_get_sample_rate(&ma->engine)) return -1;
    SoundInstance* slot = findFreeSlot(ma);
    ma_decoder_config config = ma_decoder_config_init_default();
    if (!slot || ma_decoder_init_memory(data, bytes, &config, &slot->decoder) != MA_SUCCESS) return -1;
    if (ma_sound_init_from_data_source(&ma->engine, &slot->decoder, 0, &ma->listenerGroups[0], &slot->maSound) != MA_SUCCESS) {
        ma_decoder_uninit(&slot->decoder);
        return -1;
    }
    slot->ownsDecoder = true;
    slot->active = true;
    slot->soundIndex = -1;
    slot->instanceId = SOUND_INSTANCE_ID_BASE + ma->nextInstanceCounter++;
    slot->currentGain = slot->targetGain = slot->startGain = 1;
    slot->fadeTimeRemaining = slot->fadeTotalTime = 0;
    slot->priority = 0;
    ma_sound_set_spatialization_enabled(&slot->maSound, MA_FALSE);
    ma_sound_set_looping(&slot->maSound, loop);
    if (ma_sound_start(&slot->maSound) != MA_SUCCESS) {
        ma_sound_uninit(&slot->maSound);
        ma_decoder_uninit(&slot->decoder);
        slot->active = false;
        return -1;
    }
    return slot->instanceId;
}

static void maSetSoundSpatial(AudioSystem* audio, int32_t instanceId, float x, float y, float z, float vx, float vy, float vz, float ref, float max, float factor) {
    SoundInstance* inst = findInstanceById((MaAudioSystem*)audio, instanceId);
    if (inst == nullptr) return;
    ma_sound_set_position(&inst->maSound, x, y, z);
    ma_sound_set_velocity(&inst->maSound, vx, vy, vz);
    ma_sound_set_attenuation_model(&inst->maSound, ma_attenuation_model_inverse);
    ma_sound_set_min_distance(&inst->maSound, ref > 0 ? ref : 0.0001f);
    ma_sound_set_max_distance(&inst->maSound, max > 0 ? max : 0.0001f);
    ma_sound_set_rolloff(&inst->maSound, factor);
    ma_sound_set_spatialization_enabled(&inst->maSound, MA_TRUE);
}

static void maSetListenerPosition(AudioSystem* audio, float x, float y, float z) {
    ma_engine_listener_set_position(&((MaAudioSystem*)audio)->engine, 0, x, y, z);
}

static void maStopSound(AudioSystem* audio, int32_t soundOrInstance) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    if (isValidSoundInstanceId(soundOrInstance)) {
        // Stop specific instance
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            ma_sound_stop(&inst->maSound);
            ma_sound_uninit(&inst->maSound);
            if (inst->ownsDecoder) {
                ma_decoder_uninit(&inst->decoder);
            }
            inst->active = false;
        }
    } else {
        // Stop all instances of this sound resource
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                ma_sound_stop(&inst->maSound);
                ma_sound_uninit(&inst->maSound);
                if (inst->ownsDecoder) {
                    ma_decoder_uninit(&inst->decoder);
                }
                inst->active = false;
            }
        }
    }
}

static void maStopAll(AudioSystem* audio) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        // encoded voices have separate control ownership.
        if (inst->active && inst->soundIndex >= 0) {
            ma_sound_stop(&inst->maSound);
            ma_sound_uninit(&inst->maSound);
            if (inst->ownsDecoder) {
                ma_decoder_uninit(&inst->decoder);
            }
            inst->active = false;
        }
    }
}

static bool maIsPlaying(AudioSystem* audio, int32_t soundOrInstance) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    if (isValidSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        return inst != nullptr && ma_sound_is_playing(&inst->maSound);
    } else {
        // Check if any instance of this sound resource is playing
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance && ma_sound_is_playing(&inst->maSound)) {
                return true;
            }
        }
        return false;
    }
}

static void maPauseSound(AudioSystem* audio, int32_t soundOrInstance) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    if (isValidSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            ma_sound_stop(&inst->maSound);
        }
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                ma_sound_stop(&inst->maSound);
            }
        }
    }
}

static void maResumeSound(AudioSystem* audio, int32_t soundOrInstance) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    if (isValidSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            ma_sound_start(&inst->maSound);
        }
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                ma_sound_start(&inst->maSound);
            }
        }
    }
}

static void maPauseAll(AudioSystem* audio) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active && inst->soundIndex >= 0 && ma_sound_is_playing(&inst->maSound)) {
            ma_sound_stop(&inst->maSound);
        }
    }
}

static void maResumeAll(AudioSystem* audio) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active && inst->soundIndex >= 0) {
            ma_sound_start(&inst->maSound);
        }
    }
}

static void maSuspend(AudioSystem* audio) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;
    ma_device_stop(ma_engine_get_device(&ma->engine));
}

static void maResume(AudioSystem* audio) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;
    ma_device_start(ma_engine_get_device(&ma->engine));
}

static void maSetSoundGain(AudioSystem* audio, int32_t soundOrInstance, float gain, uint32_t timeMs) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    if (soundOrInstance >= AUDIO_STREAM_INDEX_BASE) {
        int32_t streamSlot = soundOrInstance - AUDIO_STREAM_INDEX_BASE;

        AudioStreamEntry* stream = &ma->streams[streamSlot];

        if (stream != nullptr) {
            stream->initialGain = gain;
        }

        // We want it to "fallthrough" to the check below so that any playing instances are updated
    }

    if (isValidSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            if (timeMs == 0) {
                inst->currentGain = gain;
                inst->targetGain = gain;
                inst->fadeTimeRemaining = 0.0f;
                ma_sound_set_volume(&inst->maSound, gain * AudioSystem_soundGroupGain(audio, inst->soundIndex));
            } else {
                inst->startGain = inst->currentGain;
                inst->targetGain = gain;
                inst->fadeTotalTime = (float) timeMs / 1000.0f;
                inst->fadeTimeRemaining = inst->fadeTotalTime;
            }
        }
    } else {
        // Before GameMaker 2024.11+, you could NOT change the audio of a streamed OGG file because it went through a path that did NOT support
        // setting the gain of the audio
        //
        // Here's a fun fact for you: https://x.com/MrPowerGamerBR/status/2066291262970356037
        //
        // Thanks YoYo!!!
        if (AUDIO_STREAM_INDEX_BASE > soundOrInstance || DataWin_isVersionAtLeast(audio->dw, 2024, 11, 0, 0)) {
            repeat(MAX_SOUND_INSTANCES, i) {
                SoundInstance* inst = &ma->instances[i];
                if (inst->active && inst->soundIndex == soundOrInstance) {
                    if (timeMs == 0) {
                        inst->currentGain = gain;
                        inst->targetGain = gain;
                        inst->fadeTimeRemaining = 0.0f;
                        ma_sound_set_volume(&inst->maSound, gain * AudioSystem_soundGroupGain(audio, inst->soundIndex));
                    } else {
                        inst->startGain = inst->currentGain;
                        inst->targetGain = gain;
                        inst->fadeTotalTime = (float) timeMs / 1000.0f;
                        inst->fadeTimeRemaining = inst->fadeTotalTime;
                    }
                }
            }
        }
    }
}

static float maGetSoundGain(AudioSystem* audio, int32_t soundOrInstance) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    if (soundOrInstance >= AUDIO_STREAM_INDEX_BASE) {
        int32_t streamSlot = soundOrInstance - AUDIO_STREAM_INDEX_BASE;

        AudioStreamEntry* stream = &ma->streams[streamSlot];

        if (stream != nullptr) {
            return stream->initialGain;
        }

        // We want it to "fallthrough" to the check below so that any playing instances are retrieved
    }

    if (isValidSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) return inst->currentGain;
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                return inst->currentGain;
            }
        }
    }
    return 0.0f;
}

static void maSetSoundPitch(AudioSystem* audio, int32_t soundOrInstance, float pitch) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    if (soundOrInstance >= AUDIO_STREAM_INDEX_BASE) {
        int32_t streamSlot = soundOrInstance - AUDIO_STREAM_INDEX_BASE;

        AudioStreamEntry* stream = &ma->streams[streamSlot];

        if (stream != nullptr) {
            stream->initialPitch = pitch;
        }

        // We want it to "fallthrough" to the check below so that any playing instances are updated
    }

    if (isValidSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            ma_sound_set_pitch(&inst->maSound, pitch);
        }
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                ma_sound_set_pitch(&inst->maSound, pitch);
            }
        }
    }
}

static float maGetSoundPitch(AudioSystem* audio, int32_t soundOrInstance) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    if (soundOrInstance >= AUDIO_STREAM_INDEX_BASE) {
        int32_t streamSlot = soundOrInstance - AUDIO_STREAM_INDEX_BASE;

        AudioStreamEntry* stream = &ma->streams[streamSlot];

        if (stream != nullptr) {
            return stream->initialPitch;
        }

        // We want it to "fallthrough" to the check below so that any playing instances are retrieved
    }

    if (isValidSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) return ma_sound_get_pitch(&inst->maSound);
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                return ma_sound_get_pitch(&inst->maSound);
            }
        }
    }
    return 1.0f;
}

static float maGetStreamLength(MaAudioSystem* ma, int32_t streamIndex);

static float maSoundTrackPosition(MaAudioSystem* ma, SoundInstance* inst) {
    if (ma_sound_is_looping(&inst->maSound)) {
        ma_uint64 cursorFrames;
        ma_uint64 lengthFrames;
        ma_uint32 sampleRate;
        if (ma_sound_get_cursor_in_pcm_frames(&inst->maSound, &cursorFrames) == MA_SUCCESS &&
            ma_sound_get_data_format(&inst->maSound, nullptr, nullptr, &sampleRate, nullptr, 0) == MA_SUCCESS &&
            sampleRate > 0) {
            if (ma_sound_get_length_in_pcm_frames(&inst->maSound, &lengthFrames) == MA_SUCCESS && lengthFrames > 0)
                return (float) (cursorFrames % lengthFrames) / (float) sampleRate;
            if (inst->soundIndex >= AUDIO_STREAM_INDEX_BASE) {
                ma_uint64 totalFrames = (ma_uint64) (maGetStreamLength(ma, inst->soundIndex) * sampleRate);
                if (totalFrames > 0)
                    return (float) (cursorFrames % totalFrames) / (float) sampleRate;
            }
        }
    }

    float cursor;
    if (ma_sound_get_cursor_in_seconds(&inst->maSound, &cursor) == MA_SUCCESS) return cursor;
    return 0.0f;
}

static float maGetTrackPosition(AudioSystem* audio, int32_t soundOrInstance) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    if (isValidSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) return maSoundTrackPosition(ma, inst);
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance)
                return maSoundTrackPosition(ma, inst);
        }
    }
    return 0.0f;
}

static void maSeekInstance(SoundInstance* inst, float positionSeconds) {
    ma_uint32 sampleRate;
    if (ma_sound_get_data_format(&inst->maSound, nullptr, nullptr, &sampleRate, nullptr, 0) != MA_SUCCESS || sampleRate == 0) return;
    double frame = (double) positionSeconds * sampleRate;
    if (frame < (double) UINT64_MAX) ma_sound_seek_to_pcm_frame(&inst->maSound, (ma_uint64) frame);
}

static void maSetTrackPosition(AudioSystem* audio, int32_t soundOrInstance, float positionSeconds) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;
    if (!isfinite(positionSeconds) || positionSeconds < 0) return;

    if (isValidSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst != nullptr) {
            maSeekInstance(inst, positionSeconds);
        }
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                maSeekInstance(inst, positionSeconds);
            }
        }
    }
}

static bool maApplyLoopPoints(SoundInstance* inst, float startSeconds, float endSeconds) {
    if (inst == nullptr || !isfinite(startSeconds) || !isfinite(endSeconds) ||
        startSeconds < 0.0f || endSeconds < 0.0f ||
        (endSeconds > 0.0f && endSeconds <= startSeconds)) return false;

    ma_uint32 sampleRate = 0;
    if (ma_sound_get_data_format(&inst->maSound, nullptr, nullptr, &sampleRate, nullptr, 0) != MA_SUCCESS || sampleRate == 0)
        return false;
    double startFrame = (double)startSeconds * sampleRate;
    double endFrame = (double)endSeconds * sampleRate;
    if (startFrame >= (double)UINT64_MAX || endFrame >= (double)UINT64_MAX) return false;
    ma_uint64 begin = (ma_uint64)startFrame;
    ma_uint64 end = endSeconds == 0.0f ? ~(ma_uint64)0 : (ma_uint64)endFrame;
    ma_data_source* source = ma_sound_get_data_source(&inst->maSound);
    return source != nullptr && ma_data_source_set_loop_point_in_pcm_frames(source, begin, end) == MA_SUCCESS;
}

static void maSetLoopPoint(AudioSystem* audio, int32_t soundOrInstance, float seconds, bool isStart) {
    MaAudioSystem* ma = (MaAudioSystem*)audio;
    if (ma == nullptr || !isfinite(seconds) || seconds < 0.0f) return;

    if (isValidSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst == nullptr) return;
        float start = isStart ? seconds : inst->loopStart;
        float end = isStart ? inst->loopEnd : seconds;
        if (end > 0.0f && end <= start) return;
        inst->loopStart = start;
        inst->loopEnd = end;
        maApplyLoopPoints(inst, start, end);
        return;
    }

    if (soundOrInstance < 0 || (uint32_t)soundOrInstance >= ma->soundLoopPointCount) return;
    MaSoundLoopPoints* points = &ma->soundLoopPoints[soundOrInstance];
    float start = isStart ? seconds : points->start;
    float end = isStart ? points->end : seconds;
    if (end > 0.0f && end <= start) return;
    points->start = start;
    points->end = end;
    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active && inst->soundIndex == soundOrInstance) {
            inst->loopStart = start;
            inst->loopEnd = end;
            maApplyLoopPoints(inst, start, end);
        }
    }
}

static void maSetLoopStart(AudioSystem* audio, int32_t soundOrInstance, float seconds) {
    maSetLoopPoint(audio, soundOrInstance, seconds, true);
}

static void maSetLoopEnd(AudioSystem* audio, int32_t soundOrInstance, float seconds) {
    maSetLoopPoint(audio, soundOrInstance, seconds, false);
}

static float maGetLoopPoint(MaAudioSystem* ma, int32_t soundOrInstance, bool isStart) {
    if (ma == nullptr) return 0.0f;
    if (isValidSoundInstanceId(soundOrInstance)) {
        SoundInstance* inst = findInstanceById(ma, soundOrInstance);
        if (inst == nullptr) return 0.0f;
        return isStart ? inst->loopStart : inst->loopEnd;
    }
    if (soundOrInstance < 0 || (uint32_t)soundOrInstance >= ma->soundLoopPointCount) return 0.0f;
    return isStart ? ma->soundLoopPoints[soundOrInstance].start : ma->soundLoopPoints[soundOrInstance].end;
}

static float maGetLoopStart(AudioSystem* audio, int32_t soundOrInstance) {
    return maGetLoopPoint((MaAudioSystem*)audio, soundOrInstance, true);
}

static float maGetLoopEnd(AudioSystem* audio, int32_t soundOrInstance) {
    return maGetLoopPoint((MaAudioSystem*)audio, soundOrInstance, false);
}

static float maGetStreamLength(MaAudioSystem* ma, int32_t streamIndex) {
    int32_t slotIndex = streamIndex - AUDIO_STREAM_INDEX_BASE;
    if (slotIndex < 0 || slotIndex >= MAX_AUDIO_STREAMS || !ma->streams[slotIndex].active)
        return 0.0f;

    AudioStreamEntry* stream = &ma->streams[slotIndex];
    if (stream->lengthSeconds >= 0.0f) return stream->lengthSeconds;

    stream->lengthSeconds = 0.0f;
    ma_decoder decoder;
    ma_decoder_config config = ma_decoder_config_init_default();
    if (ma_decoder_init_file(stream->filePath, &config, &decoder) == MA_SUCCESS) {
        ma_uint64 frames = 0;
        if (ma_decoder_get_length_in_pcm_frames(&decoder, &frames) == MA_SUCCESS && decoder.outputSampleRate > 0)
            stream->lengthSeconds = (float) frames / (float) decoder.outputSampleRate;
        ma_decoder_uninit(&decoder);
    }
    return stream->lengthSeconds;
}

static float maGetSoundLength(AudioSystem* audio, int32_t soundOrInstance) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    if (soundOrInstance >= AUDIO_STREAM_INDEX_BASE)
        return maGetStreamLength(ma, soundOrInstance);

    SoundInstance* match = nullptr;
    if (isValidSoundInstanceId(soundOrInstance)) {
        match = findInstanceById(ma, soundOrInstance);
    } else {
        repeat(MAX_SOUND_INSTANCES, i) {
            SoundInstance* inst = &ma->instances[i];
            if (inst->active && inst->soundIndex == soundOrInstance) {
                match = inst;
                break;
            }
        }
    }
    if (match != nullptr) {
        if (match->soundIndex >= AUDIO_STREAM_INDEX_BASE)
            return maGetStreamLength(ma, match->soundIndex);
        float seconds = 0.0f;
        if (ma_sound_get_length_in_seconds(&match->maSound, &seconds) != MA_SUCCESS) return 0.0f;
        return seconds;
    }

    // No active instance: GMS audio_sound_length(soundIndex) must still return the asset's duration.
    if (soundOrInstance >= SOUND_INSTANCE_ID_BASE)
        return 0.0f;

    DataWin* dw = ma->base.audioGroups[0];
    if (dw == nullptr || 0 > soundOrInstance || (uint32_t) soundOrInstance >= dw->sond.count)
        return 0.0f;

    Sound* sound = &dw->sond.sounds[soundOrInstance];

    bool isRegular = (sound->flags & AUDIO_ENTRY_FLAG_REGULAR) == AUDIO_ENTRY_FLAG_REGULAR;
    bool isEmbedded = (sound->flags & AUDIO_ENTRY_FLAG_IS_EMBEDDED) != 0;
    bool isCompressed = (sound->flags & AUDIO_ENTRY_FLAG_IS_COMPRESSED) != 0;
    bool inAudo = !isRegular || isEmbedded || isCompressed;
    ma_decoder decoder;
    ma_result decResult;
    if (inAudo) {
        if (0 > sound->audioFile || (uint32_t) sound->audioFile >= ma->base.audioGroups[sound->audioGroup]->audo.count) return 0.0f;
        DataWin* audioGroup = ma->base.audioGroups[sound->audioGroup];
        DataWin_loadAudoIfNeeded(audioGroup, (uint32_t)sound->audioFile);
        AudioEntry* entry = &audioGroup->audo.entries[sound->audioFile];
        ma_decoder_config decoderConfig = ma_decoder_config_init_default();
        decResult = ma_decoder_init_memory(entry->data, entry->dataSize, &decoderConfig, &decoder);
    } else {
        char* path = resolveExternalPath(ma, sound);
        if (path == nullptr) return 0.0f;
        ma_decoder_config decoderConfig = ma_decoder_config_init_default();
        decResult = ma_decoder_init_file(path, &decoderConfig, &decoder);
        free(path);
    }
    if (decResult != MA_SUCCESS) return 0.0f;

    ma_uint64 frames = 0;
    float seconds = 0.0f;
    if (ma_decoder_get_length_in_pcm_frames(&decoder, &frames) == MA_SUCCESS) {
        ma_uint32 sampleRate = decoder.outputSampleRate;
        if (sampleRate > 0) seconds = (float) frames / (float) sampleRate;
    }
    ma_decoder_uninit(&decoder);
    return seconds;
}

static void maSetMasterGain(AudioSystem* audio, float gain) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;
    ma_engine_set_volume(&ma->engine, gain);
}

static void maSetMasterGainForListener(AudioSystem* audio, float gain, int32_t id) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;
    if (id < 0 || id >= MAX_LISTENERS) return;
    ma->listenerGains[id] = gain;
    ma_sound_group_set_volume(&ma->listenerGroups[id], gain);
}

static void maSetChannelCount(MAYBE_UNUSED AudioSystem* audio, MAYBE_UNUSED int32_t count) {
    // miniaudio handles channel management internally, this is a no-op
}

static void maSetGroupGain(AudioSystem* audio, int32_t groupIndex, float gain, uint32_t timeMs) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;
    AudioSystem_setGroupGain(audio, groupIndex, gain, timeMs);
    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active && AudioSystem_soundGroup(audio, inst->soundIndex) == groupIndex)
            ma_sound_set_volume(&inst->maSound, inst->currentGain * AudioSystem_soundGroupGain(audio, inst->soundIndex));
    }
}

static void maGroupLoad(AudioSystem* audio, int32_t groupIndex) {
    if (groupIndex > 0 && audio->dw->agrp.count > (uint32_t) groupIndex) {
        AudioGroup* audioGroupEntry = &audio->dw->agrp.audioGroups[groupIndex];

        char* buf;
        if (audioGroupEntry->path == nullptr) {
            int sz = snprintf(nullptr, 0, "audiogroup%d.dat", groupIndex);
            buf = (char *)safeMalloc(sz + 1);
            snprintf(buf, sz + 1, "audiogroup%d.dat", groupIndex);
        } else {
            size_t length = strlen(audioGroupEntry->path);
            buf = (char *)safeMalloc(length + 1);
            memcpy(buf, audioGroupEntry->path, length);
            buf[length] = '\0';
        }

        // The original runner does not care if the file doesn't exist (this may happen if someone uses "audio_group_load" on a non-existent group)
        FileSystem* fileSystem = ((MaAudioSystem*)audio)->fileSystem;
        if (!fileSystem->vtable->fileExists(fileSystem, buf)) {
            logWarn("Audio: Wanted to load Audio Group %d, but Audio Group %d does not exist in the file system!\n", groupIndex, groupIndex);
            free(buf);
            DataWin* dw = (DataWin *)safeCalloc(1, sizeof(DataWin));
            arrput(audio->audioGroups, dw);
            return;
        }

        DataWinParserOptions options = {0};
        options.parseAudo = true;
        options.lazyLoadAudio = audio->dw->lazyLoadAudio;
        if (audio->dw->mappedFile)
            options.loadType = DATAWINLOADTYPE_MAP_FILE;
        DataWin *audioGroup = DataWin_parse(((MaAudioSystem*)audio)->fileSystem->vtable->resolvePath(((MaAudioSystem*)audio)->fileSystem, buf), options);
        arrput(audio->audioGroups, audioGroup);
        free(buf);
    } else {
        logWarn("Audio: Wanted to load Audio Group %d, but Audio Group %d does not exist in the AGPR!\n", groupIndex, groupIndex);
    }
}

static bool maGroupIsLoaded(MAYBE_UNUSED AudioSystem* audio, MAYBE_UNUSED int32_t groupIndex) {
    return (arrlen(audio->audioGroups) > groupIndex);
}

// ===[ Audio Streams ]===

static int32_t maCreateStream(AudioSystem* audio, const char* filename) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    // Find a free stream slot
    int32_t freeSlot = -1;
    repeat(MAX_AUDIO_STREAMS, i) {
        if (!ma->streams[i].active) {
            freeSlot = (int32_t) i;
            break;
        }
    }

    if (0 > freeSlot) {
        logWarn("Audio: No free stream slots for '%s'\n", filename);
        return -1;
    }

    char* resolved = ma->fileSystem->vtable->resolvePath(ma->fileSystem, filename);
    if (resolved == nullptr) {
        logWarn("Audio: Could not resolve path for stream '%s'\n", filename);
        return -1;
    }

    ma->streams[freeSlot].active = true;
    ma->streams[freeSlot].filePath = resolved;
    ma->streams[freeSlot].initialGain = 1.0f;
    ma->streams[freeSlot].initialPitch = 1.0f;
    ma->streams[freeSlot].lengthSeconds = -1.0f;

    int32_t streamIndex = AUDIO_STREAM_INDEX_BASE + freeSlot;
    logInfo("Audio: Created stream %d for '%s' -> '%s'\n", streamIndex, filename, resolved);
    return streamIndex;
}

static bool maDestroyStream(AudioSystem* audio, int32_t streamIndex) {
    MaAudioSystem* ma = (MaAudioSystem*) audio;

    int32_t slotIndex = streamIndex - AUDIO_STREAM_INDEX_BASE;
    if (0 > slotIndex || slotIndex >= MAX_AUDIO_STREAMS) {
        logWarn("Audio: Invalid stream index %d for destroy\n", streamIndex);
        return false;
    }

    AudioStreamEntry* entry = &ma->streams[slotIndex];
    if (!entry->active) return false;

    // Stop all sound instances that were playing this stream
    repeat(MAX_SOUND_INSTANCES, i) {
        SoundInstance* inst = &ma->instances[i];
        if (inst->active && inst->soundIndex == streamIndex) {
            ma_sound_stop(&inst->maSound);
            ma_sound_uninit(&inst->maSound);
            if (inst->ownsDecoder) {
                ma_decoder_uninit(&inst->decoder);
            }
            inst->active = false;
        }
    }

    free(entry->filePath);
    entry->filePath = nullptr;
    entry->active = false;
    logInfo("Audio: Destroyed stream %d\n", streamIndex);
    return true;
}

// ===[ Vtable ]===

static AudioSystemVtable maAudioSystemVtable;

// ===[ Lifecycle ]===

MaAudioSystem* MaAudioSystem_create(DataWin* dataWin) {
    MaAudioSystem* ma = (MaAudioSystem *)safeCalloc(1, sizeof(MaAudioSystem));
    ma->base.dw = dataWin;
    if (dataWin != nullptr && dataWin->sond.count > 0) {
        ma->soundLoopPoints = (MaSoundLoopPoints*)safeCalloc(dataWin->sond.count, sizeof(MaSoundLoopPoints));
        ma->soundLoopPointCount = dataWin->sond.count;
    }
    maAudioSystemVtable.init = maInit;
    maAudioSystemVtable.destroy = maDestroy;
    maAudioSystemVtable.update = maUpdate;
    maAudioSystemVtable.playSound = maPlaySound;
    maAudioSystemVtable.setSoundSpatial = maSetSoundSpatial;
    maAudioSystemVtable.setListenerPosition = maSetListenerPosition;
    maAudioSystemVtable.stopSound = maStopSound;
    maAudioSystemVtable.stopAll = maStopAll;
    maAudioSystemVtable.isPlaying = maIsPlaying;
    maAudioSystemVtable.pauseSound = maPauseSound;
    maAudioSystemVtable.resumeSound = maResumeSound;
    maAudioSystemVtable.pauseAll = maPauseAll;
    maAudioSystemVtable.resumeAll = maResumeAll;
    maAudioSystemVtable.suspend = maSuspend;
    maAudioSystemVtable.resume = maResume;
    maAudioSystemVtable.setSoundGain = maSetSoundGain;
    maAudioSystemVtable.getSoundGain = maGetSoundGain;
    maAudioSystemVtable.setSoundPitch = maSetSoundPitch;
    maAudioSystemVtable.getSoundPitch = maGetSoundPitch;
    maAudioSystemVtable.getTrackPosition = maGetTrackPosition;
    maAudioSystemVtable.setTrackPosition = maSetTrackPosition;
    maAudioSystemVtable.setLoopStart = maSetLoopStart;
    maAudioSystemVtable.setLoopEnd = maSetLoopEnd;
    maAudioSystemVtable.getLoopStart = maGetLoopStart;
    maAudioSystemVtable.getLoopEnd = maGetLoopEnd;
    maAudioSystemVtable.getSoundLength = maGetSoundLength;
    maAudioSystemVtable.setMasterGain = maSetMasterGain;
    maAudioSystemVtable.setMasterGainForListener = maSetMasterGainForListener;
    maAudioSystemVtable.setChannelCount = maSetChannelCount;
    maAudioSystemVtable.setGroupGain = maSetGroupGain;
    maAudioSystemVtable.groupLoad = maGroupLoad;
    maAudioSystemVtable.groupIsLoaded = maGroupIsLoaded;
    maAudioSystemVtable.createStream = maCreateStream;
    maAudioSystemVtable.destroyStream = maDestroyStream;
    maAudioSystemVtable.playEncoded = maPlayEncoded;
    ma->base.vtable = &maAudioSystemVtable;
    return ma;
}
