#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "Eap2Config.h"
#include "FilterItemHelper.h"
#include "NotesManager.h"
#include "ObjectRename.h"
#include "PluginManager.h"
#include "StringUtils.h"
#include "ToolCommon.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

constexpr auto TOOL_NAME_MEDIA = L"Notes Send (Media)";

FILTER_ITEM_TRACK notes_send_id(L"ID", 1.0, 1.0, NotesManager::MAX_ID, 1.0);
FILTER_ITEM_TRACK notes_send_offset(L"Offset", 0.0, 0.0, 600.0, 0.001, nullptr, 1.0);
FILTER_ITEM_TRACK notes_send_duration(L"Duration", 0.0, 0.0, 600.0, 0.001, L"オブジェクト長", 1.0);

constexpr int32_t kFirstNote = 12;
constexpr int32_t kLastNote = 127;
constexpr size_t kNoteCount = kLastNote - kFirstNote + 1;

struct NoteNameBuf {
    wchar_t chars[5] = {};
};

constexpr std::array<NoteNameBuf, kNoteCount> BuildNoteNames() {
    constexpr const wchar_t* kPitchNames[12] = { L"C", L"C#", L"D", L"D#", L"E", L"F", L"F#", L"G", L"G#", L"A", L"A#", L"B" };
    std::array<NoteNameBuf, kNoteCount> names{};
    for (size_t i = 0; i < kNoteCount; ++i) {
        const int32_t note = kFirstNote + static_cast<int32_t>(i);
        size_t n = 0;
        for (const wchar_t* p = kPitchNames[note % 12]; *p; ++p) names[i].chars[n++] = *p;
        names[i].chars[n] = static_cast<wchar_t>(L'0' + (note / 12 - 1));
    }
    return names;
}

constexpr std::array<NoteNameBuf, kNoteCount> kNoteNames = BuildNoteNames();

std::array<FILTER_ITEM_SELECT::ITEM, kNoteCount + 1> BuildNotesList() {
    std::array<FILTER_ITEM_SELECT::ITEM, kNoteCount + 1> list{};
    for (size_t i = 0; i < kNoteCount; ++i) list[i] = { kNoteNames[i].chars, kFirstNote + static_cast<int32_t>(i) };
    list[kNoteCount] = { nullptr };
    return list;
}

std::array<FILTER_ITEM_SELECT::ITEM, kNoteCount + 1> notes_list = BuildNotesList();
FILTER_ITEM_SELECT notes_send_note(L"Note", 60, notes_list.data());

struct NotesSendData {
    char uuid[object_rename::kUuidSize] = { 0 };
    int32_t last_note = -1;
    int32_t last_id = -1;
};

FILTER_ITEM_DATA<NotesSendData> notes_send_data(L"NOTES_SEND_DATA");

std::vector<void*> filter_items_notes_send = FilterItemHelper::ItemList()
                                                 .Add(
                                                     notes_send_id,
                                                     notes_send_offset,
                                                     notes_send_duration,
                                                     notes_send_note,
                                                     notes_send_data)
                                                 .Build();

std::wstring GetNoteName(int32_t note) {
    static constexpr const wchar_t* noteNames[] = { L"C", L"C#", L"D", L"D#", L"E", L"F", L"F#", L"G", L"G#", L"A", L"A#", L"B" };
    const int32_t octave = (note / 12) - 1;
    int32_t noteIdx = note % 12;
    if (noteIdx < 0) noteIdx += 12;
    return std::format(L"{}{:d}", noteNames[noteIdx], octave);
}

std::wstring GetNotesSendParamsString(int32_t note, int32_t id) {
    return std::format(L" [{}] [ID:{:d}]", GetNoteName(note), id);
}

bool func_proc_audio_notes_send(FILTER_PROC_AUDIO* audio) {
    const int32_t id_idx = static_cast<int32_t>(notes_send_id.value) - 1;
    const int32_t note_num = static_cast<uint8_t>(notes_send_note.value);
    const int32_t display_id = id_idx + 1;
    std::string instance_id;
    if (notes_send_data.value->uuid[0] != '\0') {
        instance_id = notes_send_data.value->uuid;
    } else {
        instance_id = StringUtils::GenerateUUID();
        strcpy_s(notes_send_data.value->uuid, sizeof(notes_send_data.value->uuid), instance_id.c_str());
    }
    if (!instance_id.empty()) {
        const int64_t effect_id = audio->object->effect_id;
        bool is_copy = false;
        PluginManager::GetInstance().RegisterOrUpdateInstance(instance_id, effect_id, is_copy);
        if (is_copy) {
            strcpy_s(notes_send_data.value->uuid, sizeof(notes_send_data.value->uuid), instance_id.c_str());
            notes_send_data.value->last_note = notes_send_data.default_value.last_note;
            notes_send_data.value->last_id = notes_send_data.default_value.last_id;
        }
    }
    if (notes_send_data.value->last_note != note_num || notes_send_data.value->last_id != display_id) {
        const int32_t old_note = (notes_send_data.value->last_note == -1) ? note_num : notes_send_data.value->last_note;
        const int32_t old_id = (notes_send_data.value->last_id == -1) ? display_id : notes_send_data.value->last_id;
        g_main_thread_tasks.push_back([instance_id, note_num, display_id, old_note, old_id] {
            if (g_edit_handle) {
                object_rename::Param rp;
                rp.id = instance_id;
                rp.defaultName = gen_tool_name(TOOL_NAME_MEDIA);
                rp.newName = rp.defaultName + GetNotesSendParamsString(note_num, display_id);
                rp.oldNameCandidate = rp.defaultName + GetNotesSendParamsString(old_note, old_id);
                rp.toolName = gen_tool_name(TOOL_NAME_MEDIA);
                rp.dataItemName = notes_send_data.name;
                if (g_edit_handle->get_edit_state() == g_edit_handle->EDIT_STATE_EDIT)
                    g_edit_handle->call_edit_section_param(&rp, object_rename::Callback);
            }
        });

        notes_send_data.value->last_note = note_num;
        notes_send_data.value->last_id = display_id;
    }

    const double time = audio->object->time;
    const double offset = notes_send_offset.value;
    const double duration = notes_send_duration.value;
    const bool past_end = duration > 0.0 && time > duration + offset;
    const bool before_start = offset > 0.0 && time < offset;
    if (past_end || before_start) return true;

    if (id_idx < 0 || id_idx >= NotesManager::MAX_ID) return true;
    NotesManager::PublishNote(id_idx, audio->object->effect_id, static_cast<uint8_t>(note_num));
    return true;
}

} // namespace

FILTER_PLUGIN_TABLE filter_plugin_table_notes_send_media = tool::MakeAudioFilterTable<TYPE_AUDIO_MEDIA>(TOOL_NAME_MEDIA, filter_items_notes_send, func_proc_audio_notes_send);
