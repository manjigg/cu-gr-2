#include "Profile.h"
#include "CrossDieDAGAugmentation.h"
namespace native3d {
void augmentCrossDieDAG(CrossDieDAG& base,CrossDieDAG extension,size_t terminalCount) {
    Measured profile(Timing::JdagAugment);
    const int offset=base.nodes.size();
    for(auto& node:extension.nodes) {
        for(auto& stream:node.streams) for(auto& arc:stream) arc.source+=offset;
        base.nodes.push_back(std::move(node));
    }
    for(int root:extension.roots) base.roots.push_back(root+offset);
    base.portalVisited+=extension.portalVisited;base.portalIncluded+=extension.portalIncluded;
    base.portalTruncations+=extension.portalTruncations;
    base.blocked.insert(extension.blocked.begin(),extension.blocked.end());
    base.expansion=extension.expansion;base.validate(terminalCount);
}
}
