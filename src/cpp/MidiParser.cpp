#include "MidiParser.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <optional>

namespace {

constexpr uint16_t kDefaultTpqn = 480;
constexpr uint32_t kDefaultMpqn = 500000;
constexpr double kDefaultBpm = 120.0;

class ByteReader {
  public:
    explicit ByteReader(std::span<const uint8_t> data) : data_(data) {}

    [[nodiscard]] bool eof() const { return pos_ >= data_.size(); }

    [[nodiscard]] std::optional<uint8_t> u8() {
        if (eof()) return std::nullopt;
        return data_[pos_++];
    }

    [[nodiscard]] std::optional<uint16_t> be16() {
        const auto s = take(2);
        if (s.size() != 2) return std::nullopt;
        return static_cast<uint16_t>((s[0] << 8) | s[1]);
    }

    [[nodiscard]] std::optional<uint32_t> be32() {
        const auto s = take(4);
        if (s.size() != 4) return std::nullopt;
        return (static_cast<uint32_t>(s[0]) << 24) | (static_cast<uint32_t>(s[1]) << 16) | (static_cast<uint32_t>(s[2]) << 8) | s[3];
    }

    [[nodiscard]] std::optional<uint32_t> varint() {
        uint32_t value = 0;
        for (int32_t i = 0; i < 4; ++i) {
            const auto b = u8();
            if (!b) return std::nullopt;
            value = (value << 7) | (*b & 0x7F);
            if (!(*b & 0x80)) break;
        }
        return value;
    }

    [[nodiscard]] std::span<const uint8_t> take(size_t n) {
        if (n > data_.size() - pos_) return {};
        const auto s = data_.subspan(pos_, n);
        pos_ += n;
        return s;
    }

    [[nodiscard]] bool skip(size_t n) {
        if (n > data_.size() - pos_) return false;
        pos_ += n;
        return true;
    }

    [[nodiscard]] size_t remaining() const { return data_.size() - pos_; }

  private:
    std::span<const uint8_t> data_;
    size_t pos_ = 0;
};

[[nodiscard]] constexpr bool HasOneDataByte(uint8_t status) {
    const uint8_t type = status & 0xF0;
    return type == 0xC0 || type == 0xD0;
}

} // namespace

void MidiParser::Clear() {
    m_events.clear();
    m_tempoEvents.clear();
    m_timeSigEvents.clear();
    m_tempoMap.clear();
    m_tpqn = kDefaultTpqn;
}

bool MidiParser::Load(const std::filesystem::path& path) {
    Clear();
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;

    const std::streamoff size = f.tellg();
    if (size <= 0) return false;
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char*>(bytes.data()), size)) return false;

    return LoadFromMemory(bytes);
}

bool MidiParser::LoadFromMemory(std::span<const uint8_t> bytes) {
    Clear();
    ByteReader r(bytes);

    const auto fail = [this] {
        Clear();
        return false;
    };

    const auto magic = r.take(4);
    if (magic.size() != 4 || std::memcmp(magic.data(), "MThd", 4) != 0) return fail();
    const auto headerLength = r.be32();
    if (!headerLength || *headerLength < 6) return fail();
    const auto format = r.be16();
    (void)format;
    const auto numTracks = r.be16();
    const auto division = r.be16();
    if (!format || !numTracks || !division) return fail();
    if (*division == 0 || (*division & 0x8000)) return fail();
    m_tpqn = *division;
    if (!r.skip(*headerLength - 6)) return fail();

    for (uint16_t t = 0; t < *numTracks; ++t) {
        for (;;) {
            const auto type = r.take(4);
            const auto len = r.be32();
            if (type.size() != 4 || !len) return fail();

            if (std::memcmp(type.data(), "MTrk", 4) == 0) {
                const auto track = r.take(std::min<size_t>(*len, r.remaining()));
                ParseTrack(track);
                break;
            }
            if (!r.skip(*len)) return fail();
        }
    }

    std::ranges::stable_sort(m_events, {}, &RawMidiEvent::absoluteTick);
    std::ranges::stable_sort(m_tempoEvents, {}, &TempoEvent::absoluteTick);
    std::ranges::stable_sort(m_timeSigEvents, {}, &TimeSignatureEvent::absoluteTick);
    BuildTempoMap();
    return true;
}

bool MidiParser::ParseTrack(std::span<const uint8_t> track) {
    ByteReader r(track);
    uint32_t currentTick = 0;
    uint8_t runningStatus = 0;

    const auto emitChannelEvent = [&](uint8_t status, uint8_t data1) {
        uint8_t data2 = 0;
        if (!HasOneDataByte(status)) {
            const auto d2 = r.u8();
            if (!d2) return false;
            data2 = *d2;
        }
        m_events.push_back({ currentTick, status, data1, data2 });
        return true;
    };

    while (!r.eof()) {
        const auto delta = r.varint();
        if (!delta) return false;
        currentTick += *delta;

        const auto st = r.u8();
        if (!st) return false;
        const uint8_t status = *st;

        if (status < 0x80) {
            if (runningStatus == 0) return false;
            if (!emitChannelEvent(runningStatus, status)) return false;
        } else if (status == 0xFF) {
            const auto type = r.u8();
            const auto metaLen = r.varint();
            if (!type || !metaLen) return false;
            const auto body = r.take(*metaLen);
            if (body.size() != *metaLen) return false;

            if (*type == 0x2F) {
                return true;
            } else if (*type == 0x51 && *metaLen == 3) {
                const uint32_t mpqn = (static_cast<uint32_t>(body[0]) << 16) | (static_cast<uint32_t>(body[1]) << 8) | body[2];
                if (mpqn > 0)
                    m_tempoEvents.push_back({ currentTick, mpqn, 60000000.0 / static_cast<double>(mpqn) });
            } else if (*type == 0x58 && *metaLen >= 4) {
                if (body[1] <= 7)
                    m_timeSigEvents.push_back({ currentTick, body[0], static_cast<uint8_t>(1u << body[1]) });
            }
        } else if (status == 0xF0 || status == 0xF7) {
            const auto len = r.varint();
            if (!len || !r.skip(*len)) return false;
            runningStatus = 0;
        } else if (status >= 0xF1) {
            return false;
        } else {
            runningStatus = status;
            const auto d1 = r.u8();
            if (!d1 || !emitChannelEvent(status, *d1)) return false;
        }
    }
    return true;
}

void MidiParser::BuildTempoMap() {
    m_tempoMap.clear();
    uint32_t currentMpqn = kDefaultMpqn;
    if (!m_tempoEvents.empty() && m_tempoEvents[0].absoluteTick == 0) currentMpqn = m_tempoEvents[0].mpqn;
    double currentTime = 0.0;
    uint32_t lastTick = 0;
    m_tempoMap.push_back({ 0.0, 0, currentMpqn });
    for (const auto& te : m_tempoEvents) {
        if (te.absoluteTick <= lastTick) {
            currentMpqn = te.mpqn;
            m_tempoMap.back().mpqn = currentMpqn;
            continue;
        }
        const uint32_t deltaTick = te.absoluteTick - lastTick;
        currentTime += static_cast<double>(deltaTick) * currentMpqn / (1000000.0 * m_tpqn);
        lastTick = te.absoluteTick;
        currentMpqn = te.mpqn;
        m_tempoMap.push_back({ currentTime, lastTick, currentMpqn });
    }
}

int64_t MidiParser::GetTickAtTime(double time) const {
    if (m_tempoMap.empty()) return static_cast<int64_t>(time * kDefaultBpm * m_tpqn / 60.0);
    auto it = std::ranges::upper_bound(m_tempoMap, time, {}, &TempoMapEntry::time);
    if (it == m_tempoMap.begin()) return 0;
    --it;
    const double ticks = (time - it->time) * 1000000.0 * m_tpqn / it->mpqn;
    return it->tick + std::llround(ticks);
}

double MidiParser::GetTimeAtTick(double tick) const {
    const double safeTpqn = (m_tpqn > 0) ? static_cast<double>(m_tpqn) : static_cast<double>(kDefaultTpqn);
    if (m_tempoMap.empty()) return tick * 60.0 / (kDefaultBpm * safeTpqn);

    auto it = std::ranges::upper_bound(m_tempoMap, tick, {}, [](const TempoMapEntry& e) { return static_cast<double>(e.tick); });
    if (it != m_tempoMap.begin()) --it;
    const double safeMpqn = (it->mpqn > 0) ? static_cast<double>(it->mpqn) : static_cast<double>(kDefaultMpqn);
    return it->time + (tick - it->tick) * safeMpqn / (1000000.0 * safeTpqn);
}

double MidiParser::GetBpmAtTime(double time) const {
    if (m_tempoMap.empty()) return kDefaultBpm;
    auto it = std::ranges::upper_bound(m_tempoMap, time, {}, &TempoMapEntry::time);
    if (it == m_tempoMap.begin()) return 60000000.0 / m_tempoMap[0].mpqn;
    --it;
    return (it->mpqn > 0) ? (60000000.0 / static_cast<double>(it->mpqn)) : kDefaultBpm;
}

TimeSignatureEvent MidiParser::GetTimeSignatureAt(uint32_t tick) const {
    if (m_timeSigEvents.empty()) return { 0, 4, 4 };
    const auto it = std::ranges::upper_bound(m_timeSigEvents, tick, {}, &TimeSignatureEvent::absoluteTick);
    return it == m_timeSigEvents.begin() ? m_timeSigEvents.front() : *(it - 1);
}

double MidiParser::GetDurationSeconds() const {
    if (m_events.empty()) return 0.0;
    return GetTimeAtTick(static_cast<double>(m_events.back().absoluteTick));
}
