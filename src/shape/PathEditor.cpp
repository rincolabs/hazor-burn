#include "PathEditor.hpp"

#include "engine/ShapeVectorRenderer.hpp"

#include <QLineF>
#include <algorithm>
#include <cmath>
#include <set>

namespace pathedit {
namespace {

QPointF mix(const QPointF& a, const QPointF& b, double t)
{
    return a * (1.0 - t) + b * t;
}

bool hasAnchor(PathCommandType type)
{
    return type != PathCommandType::ClosePath;
}

int previousAnchor(const VectorPath& path, int commandIndex)
{
    for (int i = commandIndex - 1; i >= 0; --i) {
        if (path.commands[i].type == PathCommandType::MoveTo)
            return i;
        if (hasAnchor(path.commands[i].type))
            return i;
    }
    return -1;
}

int nextSegment(const VectorPath& path, int commandIndex)
{
    const int next = commandIndex + 1;
    if (next >= static_cast<int>(path.commands.size()))
        return -1;
    const auto type = path.commands[next].type;
    return type == PathCommandType::MoveTo ? -1 : next;
}

void ensureNodeTypes(VectorPath& path)
{
    path.nodeTypes.resize(path.commands.size(), PathNodeType::Corner);
}

QPointF segmentStart(const VectorPath& path, int segmentCommandIndex)
{
    const int previous = previousAnchor(path, segmentCommandIndex);
    return previous >= 0 ? commandEndpoint(path.commands[previous]) : QPointF();
}

void convertSegmentToCubic(VectorPath& path, int commandIndex)
{
    if (commandIndex < 0 || commandIndex >= static_cast<int>(path.commands.size()))
        return;
    auto& command = path.commands[commandIndex];
    const QPointF start = segmentStart(path, commandIndex);
    if (command.type == PathCommandType::CubicTo)
        return;
    if (command.type == PathCommandType::LineTo) {
        const QPointF end = command.p1;
        command.type = PathCommandType::CubicTo;
        command.p1 = mix(start, end, 1.0 / 3.0);
        command.p2 = mix(start, end, 2.0 / 3.0);
        command.p3 = end;
    } else if (command.type == PathCommandType::QuadTo) {
        const QPointF control = command.p1;
        const QPointF end = command.p2;
        command.type = PathCommandType::CubicTo;
        command.p1 = start + (control - start) * (2.0 / 3.0);
        command.p2 = end + (control - end) * (2.0 / 3.0);
        command.p3 = end;
    }
}

void moveEndpoint(PathCommand& command, const QPointF& delta)
{
    switch (command.type) {
    case PathCommandType::MoveTo:
    case PathCommandType::LineTo:
        command.p1 += delta;
        break;
    case PathCommandType::QuadTo:
        command.p1 += delta;
        command.p2 += delta;
        break;
    case PathCommandType::CubicTo:
        command.p2 += delta;
        command.p3 += delta;
        break;
    case PathCommandType::ClosePath:
        break;
    }
}

void alignOppositeHandle(VectorPath& path, int commandIndex,
                         HandleSide movedSide, const QPointF& movedPosition)
{
    const auto allNodes = nodes(path);
    const auto it = std::find_if(allNodes.begin(), allNodes.end(), [commandIndex](const Node& node) {
        return node.commandIndex == commandIndex;
    });
    if (it == allNodes.end() || it->type == PathNodeType::Corner)
        return;

    const HandleSide opposite = movedSide == HandleSide::Incoming
        ? HandleSide::Outgoing : HandleSide::Incoming;
    const bool hasOpposite = opposite == HandleSide::Incoming
        ? it->hasIncoming : it->hasOutgoing;
    if (!hasOpposite)
        return;

    const QPointF oldOpposite = opposite == HandleSide::Incoming
        ? it->incoming : it->outgoing;
    const QPointF direction = it->anchor - movedPosition;
    const double directionLength = std::hypot(direction.x(), direction.y());
    if (directionLength < 1e-9)
        return;
    double oppositeLength = QLineF(it->anchor, oldOpposite).length();
    if (it->type == PathNodeType::Symmetric)
        oppositeLength = directionLength;
    const QPointF aligned = it->anchor + direction * (oppositeLength / directionLength);

    if (opposite == HandleSide::Incoming) {
        convertSegmentToCubic(path, commandIndex);
        if (path.commands[commandIndex].type == PathCommandType::CubicTo)
            path.commands[commandIndex].p2 = aligned;
    } else {
        const int next = nextSegment(path, commandIndex);
        convertSegmentToCubic(path, next);
        if (next >= 0 && path.commands[next].type == PathCommandType::CubicTo)
            path.commands[next].p1 = aligned;
    }
}

void updateClosedFlag(VectorPath& path)
{
    path.closed = std::any_of(path.commands.begin(), path.commands.end(), [](const PathCommand& command) {
        return command.type == PathCommandType::ClosePath;
    });
}

} // namespace

QPointF commandEndpoint(const PathCommand& command)
{
    switch (command.type) {
    case PathCommandType::MoveTo:
    case PathCommandType::LineTo:
        return command.p1;
    case PathCommandType::QuadTo:
        return command.p2;
    case PathCommandType::CubicTo:
        return command.p3;
    case PathCommandType::ClosePath:
        return {};
    }
    return {};
}

std::vector<Node> nodes(const VectorPath& path)
{
    const int count = static_cast<int>(path.commands.size());

    // Where each command's subpath ends, and whether that subpath closes,
    // resolved ONCE per subpath. Walking forward to the next MoveTo per NODE
    // instead makes this quadratic, and this runs on every frame of the node
    // overlay and on every mouse move that hit-tests a node or a handle — a
    // path dense enough to matter (a traced bitmap, an imported contour) is
    // exactly the one that then stutters while being edited.
    std::vector<int> subpathEnd(static_cast<std::size_t>(std::max(count, 0)), -1);
    std::vector<int> subpathLastClose(static_cast<std::size_t>(std::max(count, 0)), -1);
    for (int begin = 0; begin < count;) {
        int end = begin;
        int lastClose = -1;
        while (end + 1 < count && path.commands[end + 1].type != PathCommandType::MoveTo) {
            ++end;
            if (path.commands[end].type == PathCommandType::ClosePath)
                lastClose = end;
        }
        for (int i = begin; i <= end; ++i) {
            subpathEnd[static_cast<std::size_t>(i)] = end;
            // The node's own answer is "is there a ClosePath AFTER me", which
            // the index of the last one gives without rescanning.
            subpathLastClose[static_cast<std::size_t>(i)] = lastClose;
        }
        begin = end + 1;
    }

    std::vector<Node> result;
    result.reserve(static_cast<std::size_t>(std::max(count, 0)));
    int subpathStart = -1;
    for (int i = 0; i < count; ++i) {
        if (path.commands[i].type == PathCommandType::MoveTo) {
            subpathStart = i;
        }
        if (!hasAnchor(path.commands[i].type))
            continue;

        Node node;
        node.commandIndex = i;
        node.subpathStart = subpathStart;
        node.anchor = commandEndpoint(path.commands[i]);
        node.type = i < static_cast<int>(path.nodeTypes.size())
            ? path.nodeTypes[i] : PathNodeType::Corner;

        if (path.commands[i].type == PathCommandType::CubicTo) {
            node.incoming = path.commands[i].p2;
            node.hasIncoming = true;
        } else if (path.commands[i].type == PathCommandType::QuadTo) {
            node.incoming = node.anchor + (path.commands[i].p1 - node.anchor) * (2.0 / 3.0);
            node.hasIncoming = true;
        }

        const int next = nextSegment(path, i);
        if (next >= 0 && path.commands[next].type == PathCommandType::CubicTo) {
            node.outgoing = path.commands[next].p1;
            node.hasOutgoing = true;
        } else if (next >= 0 && path.commands[next].type == PathCommandType::QuadTo) {
            node.outgoing = node.anchor + (path.commands[next].p1 - node.anchor) * (2.0 / 3.0);
            node.hasOutgoing = true;
        }

        const int end = subpathEnd[static_cast<std::size_t>(i)];
        const bool closed = subpathLastClose[static_cast<std::size_t>(i)] > i;
        node.subpathEnd = end;
        node.closed = closed;
        node.endpoint = !closed && (i == subpathStart
            || i == end
            || (end >= 0 && path.commands[end].type == PathCommandType::ClosePath && i == end - 1));
        result.push_back(node);
    }
    return result;
}

QRectF bounds(const VectorPath& path)
{
    return ShapeVectorRenderer::buildPath(path).boundingRect();
}

void normalize(VectorPath& path)
{
    ensureNodeTypes(path);
    updateClosedFlag(path);
    path.localBounds = bounds(path);
}

bool moveNodes(VectorPath& path, const std::vector<int>& commandIndices,
               const QPointF& delta)
{
    if (commandIndices.empty() || (std::abs(delta.x()) < 1e-12 && std::abs(delta.y()) < 1e-12))
        return false;
    ensureNodeTypes(path);
    const std::set<int> selected(commandIndices.begin(), commandIndices.end());
    for (int index : selected) {
        if (index < 0 || index >= static_cast<int>(path.commands.size())
            || !hasAnchor(path.commands[index].type))
            continue;
        if (path.commands[index].type == PathCommandType::QuadTo)
            convertSegmentToCubic(path, index);
        const int next = nextSegment(path, index);
        if (next >= 0 && path.commands[next].type == PathCommandType::QuadTo)
            convertSegmentToCubic(path, next);
        moveEndpoint(path.commands[index], delta);
        if (next >= 0 && path.commands[next].type == PathCommandType::CubicTo)
            path.commands[next].p1 += delta;
    }
    normalize(path);
    return true;
}

bool setHandle(VectorPath& path, int commandIndex, HandleSide side,
               const QPointF& position)
{
    ensureNodeTypes(path);
    if (commandIndex < 0 || commandIndex >= static_cast<int>(path.commands.size()))
        return false;
    if (side == HandleSide::Incoming) {
        convertSegmentToCubic(path, commandIndex);
        if (path.commands[commandIndex].type != PathCommandType::CubicTo)
            return false;
        path.commands[commandIndex].p2 = position;
    } else {
        const int next = nextSegment(path, commandIndex);
        convertSegmentToCubic(path, next);
        if (next < 0 || path.commands[next].type != PathCommandType::CubicTo)
            return false;
        path.commands[next].p1 = position;
    }
    alignOppositeHandle(path, commandIndex, side, position);
    normalize(path);
    return true;
}

bool setNodeType(VectorPath& path, const std::vector<int>& commandIndices,
                 PathNodeType type)
{
    if (commandIndices.empty())
        return false;
    ensureNodeTypes(path);
    bool changed = false;
    for (int index : commandIndices) {
        if (index < 0 || index >= static_cast<int>(path.commands.size())
            || !hasAnchor(path.commands[index].type))
            continue;
        path.nodeTypes[index] = type;
        changed = true;
        if (type == PathNodeType::Corner)
            continue;

        // No nodes() lookup here: every command with an anchor has a node, and
        // `index` was just checked for one. Building the whole list again per
        // selected index made "smooth every node of this path" quadratic in
        // the node count on top of the list's own cost.
        const int next = nextSegment(path, index);
        if (previousAnchor(path, index) >= 0)
            convertSegmentToCubic(path, index);
        if (next >= 0)
            convertSegmentToCubic(path, next);

        const QPointF anchor = commandEndpoint(path.commands[index]);
        QPointF incoming = path.commands[index].type == PathCommandType::CubicTo
            ? path.commands[index].p2 : anchor;
        QPointF outgoing = next >= 0 && path.commands[next].type == PathCommandType::CubicTo
            ? path.commands[next].p1 : anchor;

        if (type == PathNodeType::AutoSmooth) {
            const int previous = previousAnchor(path, index);
            const int after = next >= 0 ? next : -1;
            if (previous >= 0 && after >= 0) {
                const QPointF beforeAnchor = commandEndpoint(path.commands[previous]);
                const QPointF afterAnchor = commandEndpoint(path.commands[after]);
                const QPointF tangent = (afterAnchor - beforeAnchor) / 6.0;
                incoming = anchor - tangent;
                outgoing = anchor + tangent;
            }
        } else {
            QPointF direction = outgoing - incoming;
            double length = std::hypot(direction.x(), direction.y());
            if (length < 1e-9) {
                const int previous = previousAnchor(path, index);
                if (previous >= 0 && next >= 0)
                    direction = commandEndpoint(path.commands[next])
                        - commandEndpoint(path.commands[previous]);
                length = std::hypot(direction.x(), direction.y());
            }
            if (length > 1e-9) {
                direction /= length;
                const double inLength = std::max(1e-6, QLineF(anchor, incoming).length());
                const double outLength = std::max(1e-6, QLineF(anchor, outgoing).length());
                const double symmetricLength = (inLength + outLength) * 0.5;
                incoming = anchor - direction * (type == PathNodeType::Symmetric ? symmetricLength : inLength);
                outgoing = anchor + direction * (type == PathNodeType::Symmetric ? symmetricLength : outLength);
            }
        }
        if (path.commands[index].type == PathCommandType::CubicTo)
            path.commands[index].p2 = incoming;
        if (next >= 0 && path.commands[next].type == PathCommandType::CubicTo)
            path.commands[next].p1 = outgoing;
    }
    if (changed)
        normalize(path);
    return changed;
}

bool insertNode(VectorPath& path, int segmentCommandIndex, double t)
{
    if (segmentCommandIndex <= 0
        || segmentCommandIndex >= static_cast<int>(path.commands.size()))
        return false;
    t = std::clamp(t, 0.001, 0.999);
    ensureNodeTypes(path);
    auto& segment = path.commands[segmentCommandIndex];
    const QPointF start = segmentStart(path, segmentCommandIndex);
    PathCommand first;
    PathNodeType insertedType = PathNodeType::Corner;

    if (segment.type == PathCommandType::LineTo) {
        first.type = PathCommandType::LineTo;
        first.p1 = mix(start, segment.p1, t);
    } else if (segment.type == PathCommandType::QuadTo) {
        const QPointF q0 = mix(start, segment.p1, t);
        const QPointF q1 = mix(segment.p1, segment.p2, t);
        const QPointF split = mix(q0, q1, t);
        first.type = PathCommandType::QuadTo;
        first.p1 = q0;
        first.p2 = split;
        segment.p1 = q1;
        insertedType = PathNodeType::Smooth;
    } else if (segment.type == PathCommandType::CubicTo) {
        const QPointF q0 = mix(start, segment.p1, t);
        const QPointF q1 = mix(segment.p1, segment.p2, t);
        const QPointF q2 = mix(segment.p2, segment.p3, t);
        const QPointF r0 = mix(q0, q1, t);
        const QPointF r1 = mix(q1, q2, t);
        const QPointF split = mix(r0, r1, t);
        first.type = PathCommandType::CubicTo;
        first.p1 = q0;
        first.p2 = r0;
        first.p3 = split;
        segment.p1 = r1;
        segment.p2 = q2;
        insertedType = PathNodeType::Smooth;
    } else if (segment.type == PathCommandType::ClosePath) {
        int subpathStart = segmentCommandIndex - 1;
        while (subpathStart > 0
               && path.commands[subpathStart].type != PathCommandType::MoveTo)
            --subpathStart;
        first.type = PathCommandType::LineTo;
        first.p1 = mix(start, commandEndpoint(path.commands[subpathStart]), t);
    } else {
        return false;
    }

    path.commands.insert(path.commands.begin() + segmentCommandIndex, first);
    path.nodeTypes.insert(path.nodeTypes.begin() + segmentCommandIndex, insertedType);
    normalize(path);
    return true;
}

bool removeNodes(VectorPath& path, const std::vector<int>& commandIndices)
{
    if (commandIndices.empty())
        return false;
    ensureNodeTypes(path);
    std::vector<int> sorted = commandIndices;
    std::sort(sorted.begin(), sorted.end(), std::greater<int>());
    sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
    bool changed = false;
    for (int index : sorted) {
        if (index < 0 || index >= static_cast<int>(path.commands.size())
            || !hasAnchor(path.commands[index].type))
            continue;
        const auto allNodes = nodes(path);
        const auto it = std::find_if(allNodes.begin(), allNodes.end(), [index](const Node& node) {
            return node.commandIndex == index;
        });
        if (it == allNodes.end())
            continue;
        int count = 0;
        for (const Node& node : allNodes) {
            if (node.subpathStart == it->subpathStart)
                ++count;
        }
        if (count <= 2)
            continue;

        if (path.commands[index].type == PathCommandType::MoveTo) {
            const int next = index + 1;
            if (next < static_cast<int>(path.commands.size())
                && hasAnchor(path.commands[next].type)) {
                const QPointF nextAnchor = commandEndpoint(path.commands[next]);
                path.commands[next] = PathCommand{PathCommandType::MoveTo, nextAnchor, {}, {}};
            }
        }
        path.commands.erase(path.commands.begin() + index);
        path.nodeTypes.erase(path.nodeTypes.begin() + index);
        changed = true;
    }
    if (changed)
        normalize(path);
    return changed;
}

bool setSegmentCurved(VectorPath& path, int segmentCommandIndex, bool curved)
{
    if (segmentCommandIndex <= 0
        || segmentCommandIndex >= static_cast<int>(path.commands.size()))
        return false;
    auto& command = path.commands[segmentCommandIndex];
    if (curved) {
        if (command.type == PathCommandType::LineTo) {
            convertSegmentToCubic(path, segmentCommandIndex);
            normalize(path);
            return true;
        }
        return command.type == PathCommandType::QuadTo
            || command.type == PathCommandType::CubicTo;
    }
    if (command.type != PathCommandType::QuadTo
        && command.type != PathCommandType::CubicTo)
        return false;
    const QPointF end = commandEndpoint(command);
    command = PathCommand{PathCommandType::LineTo, end, {}, {}};
    normalize(path);
    return true;
}

bool splitAtNode(VectorPath& path, int commandIndex)
{
    if (commandIndex <= 0 || commandIndex >= static_cast<int>(path.commands.size()))
        return false;
    ensureNodeTypes(path);
    const auto allNodes = nodes(path);
    const auto it = std::find_if(allNodes.begin(), allNodes.end(), [commandIndex](const Node& node) {
        return node.commandIndex == commandIndex;
    });
    if (it == allNodes.end() || it->endpoint)
        return false;

    if (it->closed && it->subpathEnd >= 0
        && it->subpathEnd < static_cast<int>(path.commands.size())
        && path.commands[it->subpathEnd].type == PathCommandType::ClosePath) {
        // Breaking a closed path at a node rotates the command stream so the
        // chosen anchor becomes both open endpoints. The implicit closing line
        // is made explicit; every curved command is copied verbatim, so the
        // visible geometry is unchanged.
        std::vector<PathCommand> opened;
        std::vector<PathNodeType> openedTypes;
        opened.push_back(PathCommand{PathCommandType::MoveTo, it->anchor, {}, {}});
        openedTypes.push_back(path.nodeTypes[commandIndex]);
        for (int i = commandIndex + 1; i < it->subpathEnd; ++i) {
            opened.push_back(path.commands[i]);
            openedTypes.push_back(path.nodeTypes[i]);
        }
        const QPointF originalStart = commandEndpoint(path.commands[it->subpathStart]);
        opened.push_back(PathCommand{PathCommandType::LineTo, originalStart, {}, {}});
        openedTypes.push_back(path.nodeTypes[it->subpathStart]);
        for (int i = it->subpathStart + 1; i <= commandIndex; ++i) {
            opened.push_back(path.commands[i]);
            openedTypes.push_back(path.nodeTypes[i]);
        }

        path.commands.erase(path.commands.begin() + it->subpathStart,
                            path.commands.begin() + it->subpathEnd + 1);
        path.nodeTypes.erase(path.nodeTypes.begin() + it->subpathStart,
                             path.nodeTypes.begin() + it->subpathEnd + 1);
        path.commands.insert(path.commands.begin() + it->subpathStart,
                             opened.begin(), opened.end());
        path.nodeTypes.insert(path.nodeTypes.begin() + it->subpathStart,
                              openedTypes.begin(), openedTypes.end());
        normalize(path);
        return true;
    }

    PathCommand move;
    move.type = PathCommandType::MoveTo;
    move.p1 = it->anchor;
    path.commands.insert(path.commands.begin() + commandIndex + 1, move);
    path.nodeTypes.insert(path.nodeTypes.begin() + commandIndex + 1,
                          path.nodeTypes[commandIndex]);
    normalize(path);
    return true;
}

bool joinEndpoints(VectorPath& path, int firstCommandIndex, int secondCommandIndex)
{
    if (firstCommandIndex == secondCommandIndex)
        return false;
    ensureNodeTypes(path);
    const auto allNodes = nodes(path);
    auto findNode = [&allNodes](int index) {
        return std::find_if(allNodes.begin(), allNodes.end(), [index](const Node& node) {
            return node.commandIndex == index;
        });
    };
    auto first = findNode(firstCommandIndex);
    auto second = findNode(secondCommandIndex);
    if (first == allNodes.end() || second == allNodes.end()
        || !first->endpoint || !second->endpoint)
        return false;

    if (first->subpathStart == second->subpathStart) {
        const int end = std::max(first->subpathEnd, second->subpathEnd);
        if (end < static_cast<int>(path.commands.size())
            && path.commands[end].type != PathCommandType::ClosePath) {
            path.commands.insert(path.commands.begin() + end + 1,
                                 PathCommand{PathCommandType::ClosePath, {}, {}, {}});
            path.nodeTypes.insert(path.nodeTypes.begin() + end + 1, PathNodeType::Corner);
            normalize(path);
            return true;
        }
        return false;
    }

    if (first->commandIndex > second->commandIndex)
        std::swap(first, second);
    if (first->subpathEnd + 1 != second->subpathStart
        || path.commands[second->subpathStart].type != PathCommandType::MoveTo)
        return false;
    const QPointF anchor = commandEndpoint(path.commands[second->subpathStart]);
    path.commands[second->subpathStart] = PathCommand{PathCommandType::LineTo, anchor, {}, {}};
    normalize(path);
    return true;
}

bool toggleClosed(VectorPath& path)
{
    ensureNodeTypes(path);
    auto close = std::find_if(path.commands.rbegin(), path.commands.rend(), [](const PathCommand& command) {
        return command.type == PathCommandType::ClosePath;
    });
    if (close != path.commands.rend()) {
        const int index = static_cast<int>(std::distance(close, path.commands.rend())) - 1;
        path.commands.erase(path.commands.begin() + index);
        path.nodeTypes.erase(path.nodeTypes.begin() + index);
    } else if (path.commands.size() >= 2) {
        path.commands.push_back(PathCommand{PathCommandType::ClosePath, {}, {}, {}});
        path.nodeTypes.push_back(PathNodeType::Corner);
    } else {
        return false;
    }
    normalize(path);
    return true;
}

bool reverse(VectorPath& path)
{
    ensureNodeTypes(path);
    std::vector<PathCommand> reversed;
    std::vector<PathNodeType> reversedTypes;
    bool changed = false;
    int start = 0;
    while (start < static_cast<int>(path.commands.size())) {
        if (path.commands[start].type != PathCommandType::MoveTo) {
            ++start;
            continue;
        }
        int end = start + 1;
        while (end < static_cast<int>(path.commands.size())
               && path.commands[end].type != PathCommandType::MoveTo)
            ++end;
        const bool closed = end > start + 1
            && path.commands[end - 1].type == PathCommandType::ClosePath;
        const int lastAnchor = closed ? end - 2 : end - 1;
        if (lastAnchor <= start) {
            reversed.push_back(path.commands[start]);
            reversedTypes.push_back(path.nodeTypes[start]);
            start = end;
            continue;
        }

        reversed.push_back(PathCommand{PathCommandType::MoveTo,
                                       commandEndpoint(path.commands[lastAnchor]), {}, {}});
        reversedTypes.push_back(path.nodeTypes[lastAnchor]);
        for (int i = lastAnchor; i > start; --i) {
            const PathCommand& original = path.commands[i];
            const QPointF destination = commandEndpoint(path.commands[i - 1]);
            PathCommand command;
            if (original.type == PathCommandType::CubicTo) {
                command.type = PathCommandType::CubicTo;
                command.p1 = original.p2;
                command.p2 = original.p1;
                command.p3 = destination;
            } else if (original.type == PathCommandType::QuadTo) {
                command.type = PathCommandType::QuadTo;
                command.p1 = original.p1;
                command.p2 = destination;
            } else {
                command.type = PathCommandType::LineTo;
                command.p1 = destination;
            }
            reversed.push_back(command);
            reversedTypes.push_back(path.nodeTypes[i - 1]);
        }
        if (closed) {
            reversed.push_back(PathCommand{PathCommandType::ClosePath, {}, {}, {}});
            reversedTypes.push_back(PathNodeType::Corner);
        }
        changed = true;
        start = end;
    }
    if (!changed)
        return false;
    path.commands = std::move(reversed);
    path.nodeTypes = std::move(reversedTypes);
    normalize(path);
    return true;
}

} // namespace pathedit
