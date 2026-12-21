#pragma once

// clang-format off
#include <windows.h>
#include <cstddef>
#include <cstdint>
// clang-format on
#include "filter2.h"

#include <concepts>
#include <format>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace FilterItemHelper {

struct HideCond {
    LPCWSTR name;
    FILTER_ITEM_HIDE_RULE::OPERATOR op;
    int32_t value;
};

[[nodiscard]] constexpr FILTER_ITEM_HIDE_RULE MakeHideRule(LPCWSTR target, const HideCond& c) {
    return FILTER_ITEM_HIDE_RULE(target, c.name, c.op, c.value);
}

template <class T>
struct WithHide : T {
    FILTER_ITEM_HIDE_RULE hide;

    template <class... Args>
        requires std::constructible_from<T, Args...>
    explicit WithHide(const HideCond& cond, Args&&... args)
        : T(std::forward<Args>(args)...),
          hide(MakeHideRule(this->name, cond)) {}
};

class ItemList {
  public:
    template <class... Ts>
    ItemList& Add(Ts&&... items) {
        static_assert(((std::is_lvalue_reference_v<Ts> || std::is_pointer_v<std::remove_reference_t<Ts>>) && ...), "ItemList::Add: pass an lvalue item or a pointer to one (temporaries are not allowed)");

        items_.reserve(items_.size() + sizeof...(Ts) * 2);
        (AddOne(items), ...);
        return *this;
    }

    [[nodiscard]] std::vector<void*> Build() const {
        std::vector<void*> r;
        r.reserve(items_.size() + 1);
        r.assign(items_.begin(), items_.end());
        r.push_back(nullptr);
        return r;
    }

  private:
    template <class T>
    void AddOne(T& item) {
        if constexpr (std::is_pointer_v<T>) {
            if (item) AddOne(*item);
        } else {
            items_.push_back(&item);
        }
    }

    template <class T>
    void AddOne(WithHide<T>& item) {
        items_.push_back(static_cast<T*>(&item));
        items_.push_back(&item.hide);
    }

    std::vector<void*> items_;
};

struct NumberedName {
    std::wstring s;

    explicit NumberedName(std::wformat_string<int32_t> fmt, int32_t n)
        : s(std::vformat(fmt.get(), std::make_wformat_args(n))) {}

    [[nodiscard]] const wchar_t* c_str() const noexcept { return s.c_str(); }
};

} // namespace FilterItemHelper
