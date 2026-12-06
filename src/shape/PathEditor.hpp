#pragma once

#include "core/ShapeTypes.hpp"

#include <vector>

namespace pathedit {

enum class HandleSide { Incoming, Outgoing };

struct Node {
    int commandIndex = -1;
    int subpathStart = -1;
    int subpathEnd = -1;
    QPointF anchor;
    QPointF incoming;
    QPointF outgoing;
    bool hasIncoming = false;
    bool hasOutgoing = false;
    bool closed = false;
    bool endpoint = false;
    PathNodeType type = PathNodeType::Corner;
};

std::vector<Node> nodes(const VectorPath& path);
QPointF commandEndpoint(const PathCommand& command);
void normalize(VectorPath& path);
bool moveNodes(VectorPath& path, const std::vector<int>& commandIndices,
               const QPointF& delta);
bool setHandle(VectorPath& path, int commandIndex, HandleSide side,
               const QPointF& position);
bool setNodeType(VectorPath& path, const std::vector<int>& commandIndices,
                 PathNodeType type);
bool insertNode(VectorPath& path, int segmentCommandIndex, double t = 0.5);
bool removeNodes(VectorPath& path, const std::vector<int>& commandIndices);
bool setSegmentCurved(VectorPath& path, int segmentCommandIndex, bool curved);
bool splitAtNode(VectorPath& path, int commandIndex);
bool joinEndpoints(VectorPath& path, int firstCommandIndex, int secondCommandIndex);
bool toggleClosed(VectorPath& path);
bool reverse(VectorPath& path);
QRectF bounds(const VectorPath& path);

} // namespace pathedit
