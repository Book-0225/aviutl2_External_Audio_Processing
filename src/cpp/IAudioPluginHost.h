#pragma once
#include <filesystem>
#include <string>
#include <vector>

class IAudioPluginHost {
  public:
    struct MidiEvent {
        int32_t deltaFrames;
        uint8_t status;
        uint8_t data1;
        uint8_t data2;
    };

    virtual ~IAudioPluginHost() = default;

    struct SubPluginInfo {
        std::string id;
        std::string name;
        std::string category;
    };

    virtual std::vector<SubPluginInfo> EnumerateSubPlugins(const std::filesystem::path& path) = 0;
    virtual bool LoadPlugin(const std::filesystem::path& path, double sampleRate, int32_t blockSize, const std::string& subPluginId = "") = 0;
    virtual std::string GetLoadedSubPluginId() const = 0;

    virtual void ProcessAudio(
        const float* inL, const float* inR,
        float* outL, float* outR,
        int32_t numSamples,
        int32_t numChannels,
        int64_t currentSampleIndex,
        double bpm,
        int32_t timeSigNum,
        int32_t timeSigDenom,
        const std::vector<MidiEvent>& midiEvents) = 0;
    virtual void Reset(int64_t currentSampleIndex, double bpm, int32_t timeSigNum, int32_t timeSigDenom) = 0;

    virtual void ShowGui() = 0;
    virtual void HideGui() = 0;

    virtual std::string GetState() = 0;
    virtual bool SetState(const std::string& state_b64) = 0;

    virtual void Cleanup() = 0;
    virtual bool IsGuiVisible() const = 0;
    virtual std::filesystem::path GetPluginPath() const = 0;

    virtual void SetParameter(uint32_t paramId, float value) = 0;
    virtual int32_t GetLastTouchedParamID() = 0;

    virtual void SetSampleRate(double sampleRate) = 0;
    virtual double GetSampleRate() const = 0;

    virtual int32_t GetLatencySamples() = 0;

    struct ParameterInfo {
        char name[128];
        char unit[32];
        uint32_t step;
    };

    virtual int32_t GetParameterCount() = 0;
    virtual bool GetParameterInfo(int32_t index, ParameterInfo& info) = 0;
    virtual uint32_t GetParameterID(int32_t index) = 0;
};
