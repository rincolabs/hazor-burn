#include "OperationStore.hpp"

std::unordered_map<ObjectId, std::vector<OperationId>>
buildObjectToOperationsIndex(const std::vector<Operation>& operations)
{
    std::unordered_map<ObjectId, std::vector<OperationId>> index;
    for (const auto& op : operations) {
        for (const auto& ref : op.objects)
            index[ref.id].push_back(op.id);
    }
    return index;
}

std::vector<OperationId> operationsReferencing(
    const std::vector<Operation>& operations, ObjectId object)
{
    std::vector<OperationId> result;
    for (const auto& op : operations) {
        for (const auto& ref : op.objects) {
            if (ref.id == object) {
                result.push_back(op.id);
                break;
            }
        }
    }
    return result;
}
