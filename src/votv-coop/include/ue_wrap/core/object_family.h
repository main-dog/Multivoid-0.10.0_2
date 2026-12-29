#pragma once
#include <vector>
#include "ue_wrap/core/object_index.h"
#include "ue_wrap/core/reflection.h"

namespace ue_wrap::object_index {
// Explicit family walk for single-base consumers. Class tables remain disjoint, so even a
// grandchild is enumerated exactly once. Multi-row consumers keep the exact-class API.
class ClassFamily {
public:
    size_t Visit(void* base, InstanceFn visit, void* ctx) {
        if (!base || !visit) return 0;
        const auto version = ClassSetVersion();
        if (base_ != base || version_ != version) {
            base_ = base;
            version_ = version;
            classes_.clear();
            classes_.push_back(base);
            ForEachClass([](void* data, void* cls, void*) {
                auto& family = *static_cast<ClassFamily*>(data);
                if (cls != family.base_ && reflection::IsDescendantOfAny(cls, &family.base_, 1))
                    family.classes_.push_back(cls);
            }, this);
        }
        size_t total = 0;
        for (void* cls : classes_) total += ForEachInstance(cls, visit, ctx);
        return total;
    }
private:
    void* base_ = nullptr;
    uint64_t version_ = 0;
    std::vector<void*> classes_;
};

inline size_t ForEachInstanceIncludingDerived(void* base, InstanceFn visit, void* ctx) {
    return ClassFamily{}.Visit(base, visit, ctx);
}
} // namespace ue_wrap::object_index
