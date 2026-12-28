// SPDX-License-Identifier: GPL-3.0-or-later
// What the core expects and the Payload SDK does not give. Included ahead of every C++ source
// (inject.cmake).
// - PAGE_SIZE and its like are macros in the SDK's headers and constants in the core.
// - std::atomic_ref is missing from the C++ library: here are the operations the core uses, on the
//   compiler's own atomics.
#pragma once
#ifdef __cplusplus
#include <sys/param.h>
#undef PAGE_SHIFT
#undef PAGE_SIZE
#undef PAGE_MASK
#include <atomic>
#include <version>
#ifndef __cpp_lib_atomic_ref
#include <memory>
#include <type_traits>
namespace std {
template <typename T>
class atomic_ref {
    static_assert(is_trivially_copyable_v<T>);
    T* target;
    static constexpr int Order(memory_order order) noexcept { return static_cast<int>(order); }
    static constexpr int FailureOrder(memory_order order) noexcept {
        return order == memory_order_acq_rel   ? __ATOMIC_ACQUIRE
               : order == memory_order_release ? __ATOMIC_RELAXED
                                               : static_cast<int>(order);
    }

public:
    using value_type = T;
    static constexpr size_t required_alignment = sizeof(T) > alignof(T) ? sizeof(T) : alignof(T);
    static constexpr bool is_always_lock_free = __atomic_always_lock_free(sizeof(T), nullptr);

    explicit atomic_ref(T& object) noexcept : target{addressof(object)} {}
    atomic_ref(const atomic_ref&) noexcept = default;
    atomic_ref& operator=(const atomic_ref&) = delete;

    T load(memory_order order = memory_order_seq_cst) const noexcept {
        remove_cv_t<T> value;
        __atomic_load(target, &value, Order(order));
        return value;
    }
    void store(T value, memory_order order = memory_order_seq_cst) const noexcept {
        __atomic_store(target, &value, Order(order));
    }
    T exchange(T value, memory_order order = memory_order_seq_cst) const noexcept {
        remove_cv_t<T> previous;
        __atomic_exchange(target, &value, &previous, Order(order));
        return previous;
    }
    bool compare_exchange_strong(T& expected, T desired,
                                 memory_order order = memory_order_seq_cst) const noexcept {
        return __atomic_compare_exchange(target, &expected, &desired, false, Order(order),
                                         FailureOrder(order));
    }
    bool compare_exchange_weak(T& expected, T desired,
                               memory_order order = memory_order_seq_cst) const noexcept {
        return __atomic_compare_exchange(target, &expected, &desired, true, Order(order),
                                         FailureOrder(order));
    }
    T fetch_add(T value, memory_order order = memory_order_seq_cst) const noexcept
        requires is_integral_v<T>
    {
        return __atomic_fetch_add(target, value, Order(order));
    }
    T fetch_or(T value, memory_order order = memory_order_seq_cst) const noexcept
        requires is_integral_v<T>
    {
        return __atomic_fetch_or(target, value, Order(order));
    }
    T fetch_and(T value, memory_order order = memory_order_seq_cst) const noexcept
        requires is_integral_v<T>
    {
        return __atomic_fetch_and(target, value, Order(order));
    }
    operator T() const noexcept { return load(); }
};
template <typename T>
atomic_ref(T&) -> atomic_ref<T>;
} // namespace std
#endif
#endif
