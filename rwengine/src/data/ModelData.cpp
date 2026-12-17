#include "data/ModelData.hpp"

#include "data/CollisionModel.hpp"
#include "data/PathData.hpp"

SimpleModelInfo::SimpleModelInfo() : BaseModelInfo(kType) {
}

SimpleModelInfo::SimpleModelInfo(ModelDataType type) : BaseModelInfo(type) {
}

SimpleModelInfo::~SimpleModelInfo() = default;

void SimpleModelInfo::setupBigBuilding(const RelatedModels& models) {
    if (loddistances_[0] > 300.f && atomics_[2] == nullptr) {
        isbigbuilding_ = true;
        findRelatedModel(models);
        if (related_) {
            loddistances_[2] = related_->getLargestLodDistance();
        } else {
            loddistances_[2] = 100.f;
        }
    }
}

void SimpleModelInfo::findRelatedModel(const RelatedModels& models) {
    if (auto model = models.find(*this)) {
        related_ = static_cast<SimpleModelInfo*>(model);
    }
}

RelatedModels::RelatedModels(const ModelInfoTable& models) {
    for (const auto& [id, model] : models) {
        if (model->name.size() <= 3) continue;
        auto& two = models_[std::string_view(model->name).substr(3)];
        if (!two[0]) {
            two[0] = model.get();
        } else if (!two[1]) {
            two[1] = model.get();
        }
    }
}

BaseModelInfo* RelatedModels::find(const BaseModelInfo& of) const {
    if (of.name.size() <= 3) return nullptr;
    const auto it = models_.find(std::string_view(of.name).substr(3));
    if (it == models_.end()) return nullptr;
    return it->second[it->second[0] == &of ? 1 : 0];
}

BaseModelInfo::BaseModelInfo(ModelDataType type) : type_(type) {
}

void BaseModelInfo::setCollisionModel(std::unique_ptr<CollisionModel> &col) {
    collision = std::move(col);
}

BaseModelInfo::~BaseModelInfo() = default;
