#pragma once
#include "CrossDieDAG.h"
namespace native3d {
bool publishJdagRoute(RoutingGraph&,int,const PreparedRoute& old,const Route& candidate,
                      PreparedRoute& published,double overflowWeight,bool force=false);
int routeF2fJDAG(RoutingGraph&,const std::vector<int>& stages,Json report,const std::string& output);
}
