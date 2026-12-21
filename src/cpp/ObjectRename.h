#pragma once
#include "Eap2Common.h"
#include "Eap2Config.h"
#include "StringUtils.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <iterator>
#include <string>
#include <string_view>

namespace object_rename {

inline constexpr size_t kUuidSize = 40;

struct Param {
    std::wstring newName;
    std::wstring oldNameCandidate;
    std::wstring defaultName;
    std::string id;
    std::wstring toolName;
    LPCWSTR dataItemName;
};

inline void Callback(void* param, EDIT_SECTION* edit) {
    if (settings.general.auto_rename_disable) return;
    Param* p = reinterpret_cast<Param*>(param);
    OBJECT_HANDLE obj = nullptr;
    const int32_t max_layer = edit->info->layer_max;
    for (int32_t layer = 0; layer <= max_layer && !obj; ++layer) {
        OBJECT_HANDLE obj_temp = edit->find_object(layer, 0);
        while (obj_temp && !obj) {
            const int32_t effect_count = edit->count_object_effect(obj_temp, p->toolName.c_str());
            for (int32_t i = 0; i < effect_count; ++i) {
                std::wstring indexed_filter_name = p->toolName;
                if (i > 0) indexed_filter_name += std::format(L":{:d}", i);
                LPCSTR hex_encoded_id_str = edit->get_object_item_value(obj_temp, indexed_filter_name.c_str(), p->dataItemName);
                if (!hex_encoded_id_str || hex_encoded_id_str[0] == '\0') continue;

                std::string raw_data = StringUtils::HexToString(hex_encoded_id_str);
                if (raw_data.size() < kUuidSize) raw_data.resize(kUuidSize, '\0');

                char uuid[kUuidSize];
                std::memcpy(uuid, raw_data.data(), kUuidSize);
                const auto uuid_end = std::find(std::begin(uuid), std::end(uuid), '\0');
                if (p->id == std::string_view(uuid, static_cast<size_t>(uuid_end - std::begin(uuid)))) {
                    obj = obj_temp;
                    break;
                }
            }
            if (obj) break;
            const int32_t end_frame = edit->get_object_layer_frame(obj_temp).end;
            obj_temp = edit->find_object(layer, end_frame + 1);
        }
    }
    if (!obj) return;

    LPCWSTR currentNamePtr = edit->get_object_name(obj);
    const std::wstring currentName = currentNamePtr ? currentNamePtr : L"";
    const bool doRename = currentName.empty() || currentName == p->defaultName || (!p->oldNameCandidate.empty() && currentName == p->oldNameCandidate);
    if (doRename) edit->set_object_name(obj, p->newName.c_str());
}

} // namespace object_rename
